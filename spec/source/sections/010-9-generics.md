---
id: spec.9_generics
order: 010
---

<!-- xr-spec:cn -->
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
```xray @id=generics-basic @check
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
```xray @id=generics-constraints @check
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
```xray @id=generics-copyable @run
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
```xray @id=generics-copyable-missing @error=E0358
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
```xray @id=generics-integer @run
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
```xray @id=generics-class @run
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
```xray @id=generics-hashable-contract @check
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
```xray @id=generics-where-clause @run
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
```xray @id=generics-inference @check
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
```xray @id=generics-explicit-instantiation @check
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
```xray @id=generics-nominal-interface @check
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
```xray @id=generics-type-identity @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 9. Generics

> Implementation reference: `src/hir/xhir_tree_infer_solve.inc.c` (inference of type arguments), `src/xir/xxir_generic.c` and `src/xir/xxir_specialize.c` (specialization, see §17.11).

### 9.1 Type Parameter Syntax `<T>`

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
```xray @id=generics-basic @check
// Generic function
fn identity<T>(x: move T) -> T {
    return x
}

var a = identity<i64>(42)
var b = identity("hello")               // T inferred as string

// Generic class
class Box<T> {
    value: T
    init(v: move T) { this.value = move v }
    get() -> T where T: Copyable { return copy this.value }
}

var b1 = Box<i64>(42)
var b2 = Box<string>("hi")

// Multi-parameter generic
class Pair<K, V> {
    key: K
    value: V
    init(k: move K, v: move V) {
        this.key = move k; this.value = move v
    }
}

// Generic interface
interface Ranked<T> {
    rank(item: T) -> i64
}

// Generic type alias: transparent syntax substitution, not a new type
type PairAlias<T> = (T, T)
```
<!-- /xr-source -->

Generic `type` aliases use `AliasTypeParams`: only a name list is allowed, with
no constraints. At each use site, the type arguments are substituted directly
into the alias RHS, so `PairAlias<i64>` is equivalent to `{ first: i64, second:
i64 }`. This happens at compile time and creates no runtime metadata,
monomorphization instance, or AOT branch; cyclic aliases are rejected.

### 9.2 Type Constraints: `<T: Constraint>` and Intersection Constraints `&`

Methods may declare their own type parameters, such as `map<U>(value: U)` inside `struct Box<T>`. Enclosing and method parameters have distinct declaration identities; method parameters cannot duplicate or shadow enclosing type parameters. In `Box<i64>.make<string>(value)`, the first argument group belongs to the type and the second to the static method. An instance call `box.map<string>(value)` obtains enclosing arguments from the receiver type. Explicit method function values use the same grouping: `Box<i64>.make<string>` and `box.map<string>`. Explicit lists must be complete; partial explicit lists are not filled automatically and one group cannot substitute for another. Wholly omitted call lists infer through original signatures and type evidence under §9.3. Contextual inference of method function values remains part of the later complete target.

Ordinary generic method signatures, bodies, defaults and nested closures are checked against both declared constraint scopes at definition time, even when unused; future arguments grant no additional capabilities. Defaults and captures inherit their original type-parameter identities and authority. Specialization substitutes only Checked parameters and rechecks before Lowered; ordinary instances exist before Program sealing. An instance method value evaluates and saves its receiver once, while a static value has no receiver. Both retain the full indirect-call signature and ordinary value ownership, effect, suspension and failure-cleanup rules.

Anonymous object shapes are not generic constraints. Declare a named interface for member capabilities and require the argument type to implement it explicitly. Existing built-in predicates and other constraint rules remain.

Xray's constraint syntax uses a colon `:` uniformly, with multiple constraints joined by `&` (read as "must satisfy simultaneously"). It **does not use** Java/TS `extends` / `implements` as constraint keywords.

<!-- xr-source:example generics-constraints -->
```xray @id=generics-constraints @check
// Single constraint
fn first<T: Comparable>(a: move T, b: T) -> T {
    return a
}

// Multiple constraints (intersection) — T must satisfy Comparable, Hashable, and Stringable
fn passThrough<T: Comparable & Hashable & Stringable>(x: move T) -> T {
    return x
}

// Multiple type parameters, each independently constrained
fn pickValue<K: Hashable, V>(k: K, v: move V) -> V {
    return v
}
```
<!-- /xr-source -->

**Comparison constraints.** `Equal` and `Comparable` are built-in predicates. Types cannot declare them with `implements`. `<T: Equal>` and `where T: Equal` express the same requirement and combine with all other constraints. The compiler checks each generic body at its definition. Even an unused function must prove the requirements of each comparison.

- `T: Equal` permits `==`, `!=` and `expectEqual` on two values of `T`. Numbers, `string`, `bool`, `rune`, enums without payloads and types providing `==` satisfy it. `Array<T>` and `T?` satisfy it when `T` does. `x == null` tests only the outer presence tag (see §2). `Equal` alone grants neither ordering nor hashing.
- `T: Comparable` requires `<` and implies `Equal`. Numbers, strings and user types providing `<` satisfy it. `bool` and `rune` have an order only for sorting and derived field comparison. Arrays and nullable values do not support `<`.
- A tuple satisfies `Equal` when every member does. The same rule applies to `Comparable`. This rule does not give `Map`, `Set` or union types value equality. For user types the requirements depend on the chosen operator and actual type arguments (§5.9).

**Closed Atomic type predicates (frozen 2026-10-05; implementation pending)**: canonical prelude `AtomicValue` is exactly `{i64, f64, bool}`, `AtomicNumber` exactly `{i64, f64}`, and `AtomicBoolean` exactly `{bool}`. Number/Boolean entail Value, and Value entails Sendable. They grant no extra interface, member, reflection or construction permission, or implicit Equal proof. Users cannot implement these canonical predicates or declare a type with one of these names.

Type uses, construction and common methods of `Atomic<T: AtomicValue>` require a Value proof at definition time. Method `where T: AtomicNumber` governs add/sub/fetchAdd/fetchSub; `where T: AtomicBoolean` governs toggle without restricting the other methods. Reuse existing `<T: C>`, `&`, and method-where syntax rather than introducing union constraints. Unused definitions with unconstrained `T` reject too. Instantiation and description queries cannot supply missing proofs. Specialize Checked content and reverify it; ordinary instances exist before Program sealing.

**Second values: `Copyable`**: `Copyable` is a built-in predicate, not an interface that users can implement. A plain `T` does not promise that there can be two of its value: a body may move, hand over or drop a `T`, and keeping a second one takes `T: Copyable` and the word `copy`. The declaration alone decides, not the types that a program puts there, so a program that only uses `i64` is refused with `E0358` too. Every concrete type is `Copyable`, except the types declared `move struct` or `move enum` and the types that contain them (§5.4.3); copying a class value gives a reference to the same object (§2.14.1).

<!-- xr-source:example generics-copyable -->
```xray @id=generics-copyable @run
struct Slot<T> {
    value: T
    // only moves, so no constraint
    ref replace(next: move T) -> T { return exchange(ref this.value, move next) }
    // this method takes a second value and asks for it here
    peek() -> T where T: Copyable { return copy this.value }
}

// Array<T> in the signature promises that T is copyable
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

- **A type written in the signature is a promise.** When a parameter or the result of a function, a method or an interface method names `Array<T>`, `Set<T>`, `Map<K, V>`, a channel endpoint or `Task<T, E>`, or its error type names `T`, then that `T` is `Copyable` and need not say so. The same holds for `Queue<T>` when the parameter of that type is declared `Copyable`.
- **A type written in the body is not.** When the signature does not mention it, `Array<T>` in a body is refused with `E0358`.
- **A type says it in its declaration.** Type parameters of classes, structs, enums and interfaces take nothing from fields or methods. When one method alone needs it, that method says `where T: Copyable`.
- `Class`, `Error`, `Integer` and the three Atomic predicates entail `Copyable`.

A `T` that a name, a field or an element already holds stays there when it is put somewhere else, so the program says what happens to it: `move x` gives the whole variable away, `copy x` keeps both, and `exchange(ref place, next)` leaves another value there. Without a word this is `E0397`, or `E0383` when the value is only borrowed (§2.14.3). A function that returns its own local, or a part of one, needs no word, because that place ends with the function.

<!-- xr-source:example generics-copyable-missing -->
```xray @id=generics-copyable-missing @error=E0358
fn twice<T>(x: T) -> (T, T) {
    return (copy x, copy x)     // error: nothing says that T is Copyable
}

print(twice(1))
```
<!-- /xr-source -->

**Integers: `Integer`**: `Integer` is a built-in predicate, exactly the eight fixed-width integers `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32` and `u64`; users cannot implement it. Values of a `T: Integer` take `+` `-` `*` `/` `%`, `&` `|` `^` `<<` `>>` and the comparisons among each other. They can be negated, converted from and to every numeric type with `as`, and written into a string interpolation. `Integer` entails `Equal`, `Hashable`, `Sendable` and `Copyable`, and like any other integer such a value needs no `copy` when it is put somewhere else.

- An operator takes two values of the same `T`. A `T` with an `i64`, or two different type parameters, is `E0324`; write `as` to mix them.
- A literal has to fit every type that `T` can be, so it is a number from `0` to `127`, and anything else is `E0352`; write `200 as T` for another one.
- `~` and methods of `T` itself are not available, because the definition does not know how wide `T` is.

<!-- xr-source:example generics-integer -->
```xray @id=generics-integer @run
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

**Classes: `Class`**: `Class` is a built-in predicate, exactly the class types; users cannot implement it. Interfaces, structs, enums, nullable types and all other types do not satisfy it. It entails `Copyable`, because a copy is a copy of the reference, and it does not entail `Sendable`. Like any other object, a value of a `T: Class` needs no `copy` when it is put somewhere else. `Weak<T>` (§16.3.2) asks for it.

<!-- xr-source:example generics-class -->
```xray @id=generics-class @run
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

**Built-in constraint interfaces**:

| Interface | Meaning |
|---|---|
| `Hashable` | Implies `Equal` and requires `hash() -> i64`. See below for the requirements on `Map` keys and `Set` elements. |
| `Stringable` | callable via `.toString()`; almost every built-in type implements it by default |
| `Iterable<T>` | usable through the iterator protocol in `for-in`; Array, Slice, Map (including `JSON.Object`), Set, string, Range, the `Iterator<T>` a generator returns, and types with a custom `iterator()` satisfy this constraint. `JSON.Value` is not directly iterable. `Receiver<T>` is receivable with `for-in` but drives a dedicated receive loop instead of the iterator protocol, so it does not satisfy it. Unit-only `for (value in E)` and concrete `E.variants` are compile-time finite-domain forms; they do not make an enum satisfy `Iterable<T>` and cannot stand in for a generic `Iterable<T>` constraint |

The sole method of `Hashable` is the synchronous `hash() -> i64`. A user type declaring `implements Hashable` must supply a public, nonsuspending instance method `hash` and a valid `==`. It may write `operator ==` or use `@derive(Eq)`. Both parameters of a written comparison use the declaring type's own name. Using `Self` produces `E0365` because Xray has no such type. This example checks the static contract only.

<!-- xr-source:example generics-hashable-contract -->
```xray @id=generics-hashable-contract @check
class Token implements Hashable {
    value: i64

    init(value: i64) { this.value = value }

    // Both parameters use the declaring type Token.
    operator ==(a: Token, b: Token) -> bool { return a.value == b.value }

    hash() -> i64 { return this.value }
}

var counts: Map<Token, i64> = {}
counts.set(Token(7), 99)
```
<!-- /xr-source -->

A lone `hashCode()`, `hash()` or `==` cannot satisfy this contract. A generic key or element must satisfy `Hashable`, as in `fn f<K: Hashable>(m: Map<K, i64>)`. Inside a function with `T: Hashable`, you can call `value.hash()` or store `value.hash` as a method value. Both derived (§5.9) and handwritten methods can satisfy the constraint. Floating-point fields follow the key relation below. All NaNs of a given type hash alike, as do the two signed zeros. Key operations on user types in `Map` and `Set` remain unimplemented.

#### `where` clauses

Constraints may also be written after the signature. `where` and `<T: C>` use the same constraint mechanism; requirements **intersect** on a shared parameter rather than overriding each other. Additional method requirements belong to the method declaration and do not modify the enclosing nominal type's parameter contract.

<!-- xr-source:grammar 010-9-generics-grammar-02 -->
```ebnf
WhereClause ::= 'where' WhereItem (',' WhereItem)*
WhereItem   ::= Identifier ':' ConstraintList
```
<!-- /xr-source -->

<!-- xr-source:example generics-where-clause -->
```xray @id=generics-where-clause @run
// A long constraint list after the signature keeps the parameters on one line
fn maxOf<T>(a: move T, b: move T) -> T where T: Comparable {
    if (a > b) { return a }
    return b
}

// Inline and where intersect on T: it must satisfy Comparable and Stringable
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

An ordinary instance or static method's `where` clause may constrain its own type parameters and those of its enclosing nominal type, even when the method introduces no `<...>` parameters. Its effective requirements conjoin the enclosing declaration's requirements, its own inline requirements and its `where` requirements. They apply only to that method, without strengthening type construction, storage or other methods. The body, defaults and nested closures are checked in this definition context. Direct calls and method values require proof in the caller's context; concrete instantiation cannot supply a missing generic proof. Names remain unique: a failed condition does not select another overload or grant visibility, receiver authority or effect promises.

A comparison operator's `where` clause may constrain the enclosing type parameters (§5.9). Other declarations' `where` clauses constrain only their own type parameters. Unknown subjects and parameter shadowing are errors. Repeating the same admitted marker is equivalent to one requirement and remains charged to checking budgets; repetition or specialization cannot admit an unknown marker. New XIR supports conjunctions of Sendable/Error markers and named interface applications for ordinary nominal value types' read/static conditional methods. Applications retain their complete ordered arguments, and proof uses the full enclosing and method parameter environment. Ordinary read interface requirements, explicit struct/enum implementations, and constrained generic member calls now use static witnesses. For a requirement without own parameters, the implementation cannot add method parameters and its conditions must follow from nominal premises. For a requirement with Q own parameters, the implementation must have the same own arity, rebased by ordinal; its conditions follow from nominal and original requirement-method premises, while its body checks against its own declaration. Explicit generic interface calls and inline constraints have Windows scope qualification, while full safety remains unqualified. Own where parsing and value-shape inference have Windows scope qualification. Late result completion and explicit interface method values form the next qualification family; full bidirectional inference and contextual function-value inference remain OPEN. Existing ordinary generic methods do not replace interface-method validation. Conditional constructors, accessors, overrides, interface member conditions, and remaining witness declaration families still require separate implementation and reject until admitted; they remain part of the language target.

#### The key relation

Hash containers store and retrieve by a **key equivalence relation**, which is a different relation from the `==` operator:

- Key equivalence must be **reflexive, symmetric, and transitive**. Reflexivity is a container invariant: a stored key must find itself, or insert stops replacing, lookup stops hitting, and delete stops reclaiming.
- `a == b` implies `a` and `b` are key-equivalent (the converse does not hold).
- Key equivalence implies `hash(a) == hash(b)`.

Built-in `f64` compares with IEEE `==`, which is not reflexive on NaN, so its key relation adds: **all NaNs are one key**, and `-0.0` is the same key as `+0.0`. `nan == nan` therefore stays `false`, while `m[nan] = v` followed by `m[nan]` always finds the value.

Key lookup, subscript reads and writes, and deletion in `Map` use key equivalence, as do insertion, lookup and deletion in `Set`. `Array.contains`, `Array.indexOf` and `Map.containsValue` also search for the same value without requiring `Hashable` on that value. For both `f32` and `f64`, all NaNs of the same type count as one value, and the two signed zeros count as one value.

Arrays compare lengths and then corresponding elements. Nullable values compare presence first, with two absent values matching. Tuples and derived types apply this test recursively to members, comparing enum payloads within the same variant. A hand-written `operator ==` serves both comparison and lookup and must be reflexive, symmetric and transitive. Deriving comparisons for types with floating-point fields avoids using IEEE equality directly for lookup.

**Current limitations**:
- **Higher-kinded types** (`F<_>` as a parameter) are not supported — see §9.6.1; this is an explicit non-goal, not a deferral.
- Default type parameters (`<T = i64>`) are not supported.
- `where` accepts exactly the expressiveness of an inline constraint (`T: A & B`); constraints on associated or nested types (`where T.Item: Hashable`) are not supported, because associated types do not exist.
- Duplicate names in one type-parameter list (`<T, T>`) are rejected.
- Interface implementation still requires **explicit `implements`** at the class declaration site (not at the constraint site; see §5.4).

### 9.3 Type Inference and Explicit Instantiation

#### Type inference

<!-- xr-source:example generics-inference -->
```xray @id=generics-inference @check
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

var n = identity(42)            // T inferred as i64
var box = Box("hello")          // T inferred as string
var pair = Pair("key", 100)     // K=string, V=i64
```
<!-- /xr-source -->

The inference algorithm is **bidirectional**:
- From arguments (call-site argument types → type parameters).
- From the return type (contextual expected type → type parameters).

Inference collects type evidence from original signatures, actual values, determined earlier-argument context and expected results; constraints or concrete implements cannot invent an argument. Enclosing nominal or original interface arguments are fixed before solving the callee own suffix, and caller symbols retain their authentic declaration identities. Each argument checks and emits once in language evaluation order, without speculative replay. Complete explicit and inferred tuples use the same constraint proof, access, conversion, Checked identity and provenance verification. Value shapes and earlier complete context are admitted. The next increment completes unresolved own result dependencies from a real non-Unit expected result after explicit arguments have been checked. Already determined results retain their bindings and use original result conversions: identity with a typed i8 argument keeps T=i8 under an i64 result expectation, then widens. Defaults run only after the complete tuple and original proof and cannot invent phantom arguments. First lambdas, empty arrays and bare literals depending on unresolved context still require the later type plan; the complete bidirectional objective is unchanged.

#### Explicit instantiation

When inference fails or precision is needed:

<!-- xr-source:example generics-explicit-instantiation -->
```xray @id=generics-explicit-instantiation @check
fn identity<T>(x: move T) -> T { return x }

var empty = Array<i64>()              // no element to infer from
var m = Map<string, i64>()
var result = identity<f64>(0)            // the type argument supplies a unique context; 0 is directly typed as f64
```
<!-- /xr-source -->

### 9.4 Specialization and Monomorphization

**Implementation strategy**: build-time monomorphization. **The source generic declaration identity and ordered concrete type-argument tuple jointly form the instance identity**, and the same rule applies to generic functions and to generic classes / structs alike; same-named generics in different modules remain distinct even for the same arguments. Every cross-module specialization—whether reached by direct selective import, a selective re-export alias, or a namespace through that re-export—binds to the exact instance owned by the defining module, never by falling back to a local alias, facade spelling, or bare function name. A facade's public export map contains only its declared source names; compiler-only specialization bindings remain private and never publish mangled names through the facade.

- **Instance identity**: `identity<string>` and `identity<MyClass>` are two instances, and so are `Box<string>` and `Box<MyClass>` — even though both use the PTR runtime representation. Generic bodies are checked at definition time against constraints; member identities cannot be rediscovered against a concrete argument. Equal ABI representation does not imply equal declarations, witnesses or ownership semantics.
- **Nominal type-argument identity**: declaration-backed class / struct / interface / enum arguments are identified by their exact declarations, not by source spelling. A caller's `LocalCounter` and a same-named private type in the defining module must produce different specializations; explicit and inferred uses of the same caller type must merge into one specialization.
- **Definition and call contexts**: the generic declaration body is always analyzed in its defining module's lexical context, while concrete type arguments resolved at a call site retain their exact semantic identities from the calling module. The compiler stores that binding outside syntax type references; if the declaration identity is missing or cannot be proven complete, the build is rejected rather than falling back to a bare type name.
- **Code sharing is an AOT decision, not a frontend one**: size-driven merging happens after resolution, in the backend plan (`generic-body-plan` / `generic-code-size-plan` evidence rows decide `share_canonical_body` against a size threshold), and it carries evidence. The frontend keeps identity exact; the backend owns size.
- Name mangling: `identity<i64>` → `identity$i64`, `Pair<string, i64>` → `Pair$str_i64`. The mangled name *is* the instance identity, so it must never drop a type argument.
- Strict compile-time type checking ensures safety; cold-path type-name metadata may retain concrete type-parameter display information when the names/debug profile enables it.

> Ordinary specialization operates on Checked XIR and is reverified; see §17.11.

#### Monomorphization budgets

A specialized body may instantiate further generics (`Router<i64>` building `RouteMatch<i64>` building `Map<string, i64>`), so expansion repeats until no new instance appears. Two limits guard two different risks, and they are not interchangeable:

| Limit | Value | Guards against | On breach |
|---|:---:|---|---|
| Nesting depth | 128 | **Expansion without end**. Every turn of a polymorphic recursion (`fn f<T>() { f<Box<T>>() }`) needs a larger type, and so does a `class N<T>` with a field of type `N<Array<T>>` | `E0389` |
| Number of instances | 16384 | **Compile-time memory**. Each instance clones a whole declaration. The value sits far above any realistic program | `E0388` |

**Exceeding a limit is always a compile error, never a silent downgrade.** Leaving a call generic would reintroduce boxing, a de-optimization that the source does not show.

**Status**: expansion without end is reported as `E0389`. The compiler finds the cycle itself instead of counting to 128, and the diagnostic names the functions or types that form it, for example `first` -> `second` -> `first`. The two values are **unimplemented**: a finite nesting that is deeper and a larger number of instances are accepted at present, until the program has more types than the compiler can keep apart, which is an error as well.

**Performance impact**:
- Monomorphization lets AOT generate unboxed fast paths for I64 / F64 / BOOL value representations.
- Per-type specialization grows code and metadata size roughly with "type combinations x declaration size"; this buys exact layout, faithful debug type names, and per-type specialization. Size is recovered by the AOT sharing plan above, against its threshold.
- Built-in specialized containers (`Array<i64>`, `Array<u8>`) further avoid boxing overhead.
- Cross-module generics are expanded during build-time whole-program / LTO analysis. Libraries that expose generic definitions must ship analyzable IR/AST form rather than only opaque precompiled artifacts.

**Errors of callbacks in higher-order functions**: a generic higher-order function takes the error type of its callback as a type parameter `E: Error` and passes it on with `throws(E)` (§8.1). For a callback that does not throw, `E` is `Never`, so the call does not throw either. A function whose callback must not throw gives the parameter a function type without `throws`, and the compiler refuses a throwing argument at the call.

**Feature status** (using the §0.4.3 status markers):

| Feature | Status | Notes |
|---|---|---|
| `where` clauses | **Stable** | see §9.2 |
| Declaration-site variance (`out T` / `in T`) | **Unimplemented** | has a prerequisite, see §9.6 |
| Default type parameters (`<T = i64>`) | **Unimplemented** | the syntax is currently an error, not silently ignored |
| Higher-kinded types (HKT) | **Explicitly not provided** | conflicts with whole-program monomorphization, see §9.6.1 |

### 9.5 Nominal Types and Explicit Interfaces

Matching fields or methods grant neither type compatibility nor interface conformance. A named interface requires explicit `implements`; generic member capabilities follow declared constraints. Object shapes and `T: { field: Type }` are removed, so anonymous field sets grant no member access.

<!-- xr-source:example generics-nominal-interface -->
```xray @id=generics-nominal-interface @check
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

Field-subset checks for struct spread construct an explicitly named target; they establish neither width subtyping nor implicit interface conformance.

### 9.6 Variance

**Status: Unimplemented** (declaration-site variance annotations `out T` / `in T`). The current behavior is a complete and sound baseline, not a placeholder:

- Container types: **invariant** (`Array<Dog>` is not a subtype of `Array<Animal>`).
- Function types: parameters contravariant, return values covariant (the standard rule).

Declaration-site variance remains an independent unimplemented capability. Removing structural objects changes neither container invariance nor existing function-type rules; matching field sets grant no new subtype relation.

### 9.6.1 Higher-Kinded Types (HKT)

**Status: explicitly not provided** — a non-goal, not a deferral. Xray has no type-constructor parameters (the functor abstraction other languages spell `F<_>`).

**Why this is permanent**: HKT is fundamentally at odds with whole-program monomorphization. Abstracting over a type constructor means the instance set is no longer finitely enumerable at compile time, leaving only dictionary passing or type erasure — and both reintroduce exactly the indirection that Xray's AOT line (unboxed representations, exact layout) exists to remove. It is also inconsistent with the lightweight-scripting-language positioning.

Where similar abstraction is wanted, use an interface with concrete type parameters (signatures like `interface Mappable { map(f: fn(T) -> U) -> Self<U> }` are likewise not provided), or instantiate concretely at the call site.

### 9.7 Generics and Type Identity

Because of monomorphization, every concrete instantiation has its own class/function definition. Runtime checks use nominal identity, and debug output goes through `typeName`'s cold-path name table:

<!-- xr-source:example generics-type-identity -->
```xray @id=generics-type-identity @run
class Container<T: Copyable> {
    items: Array<T> = []
}
var c = Container<i64>()
print(typeName(c))             // "Container<i64>" when type names are enabled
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

Structured field/method metadata is not provided automatically by the default runtime; use explicit derive or compile-time generation for inspect/serialization use cases.

### 9.8 Explicit Generic Function Values

`identity<string>` and `module.identity<string>` form ordinary function values
without calling the target. The opening angle must be adjacent to the name.
After the complete type list, an expression delimiter (comma, semicolon, closing
parenthesis/bracket/brace, colon or end of input), member dot or new line admits a
reference. A following opening parenthesis retains direct generic-call syntax.
`(identity<string>)(value)` constructs a value and invokes it indirectly. Otherwise
parsing restores comparison interpretation, including `a<b>c` and `a < b`.

References require the exact explicit type-argument count and declaration
constraints proved in the enclosing definition, with unchanged visibility and
import permissions. Ordinary variables and type constructors cannot be specialized
as functions. There is no inference or runtime generic dictionary. Reference-only
instances join the same Checked instance closure before Program sealing; references
inside generic bodies can use enclosing parameters without deferring definition
checking until concrete instantiation.
<!-- /xr-spec:en -->
