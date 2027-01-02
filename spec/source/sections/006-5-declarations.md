---
id: spec.5_declarations
order: 006
---

<!-- xr-spec:cn -->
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
```xray @id=decl-var @check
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
```xray @id=decl-const @check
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
```xray @id=decl-capability @run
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
```xray @id=decl-destructuring @check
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
```xray @id=decl-ref-name @run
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
```xray @id=decl-ref-name-conflict @error=E0382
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
```xray @id=decl-fn-basic @check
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
```xray @id=decl-fn-default @run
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
- 借用检查考虑实际求值的默认表达式。读取模块的 `const` 结构体时，如果沿字段逐层只能读到数字、布尔值、字符或字符串，就不会访问其他借用所指的可变存储。含有数组或对象引用的字段仍需检查。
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
```xray @id=decl-named-arguments @check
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
```xray @id=decl-fn-multi-return @check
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
```xray @id=decl-fn-param-modes @check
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
```xray @id=decl-fn-hand-over @error=E0397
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
```xray @id=decl-fn-hand-over-words @run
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
```xray @id=decl-fn-rest @check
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
```xray @id=decl-script-move @run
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
```xray @id=decl-script-capture @error=E0363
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
```xray @id=decl-never-allocates-chain @error=E0339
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
```xray @id=decl-unsafe-fn @run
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
```xray @id=decl-thread-functions @run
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
```xray @id=decl-thread-refused @error=E0338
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
```xray @id=decl-class-basic @check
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
```xray @id=decl-class-inheritance @check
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
```xray @id=decl-iterator-protocol @fragment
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
```xray @id=decl-struct-point @check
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
```xray @id=decl-move-struct @run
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
```xray @id=decl-interface-shape @check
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
```xray @id=decl-enum-simple @run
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
```xray @id=decl-enum-payload @check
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
```xray @id=decl-enum-match @check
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
```xray @id=decl-enum-properties @run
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
```xray @id=decl-enum-iteration @pending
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
```xray @id=decl-enum-equality @run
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
```xray @id=decl-nominal-type-aliases @check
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
```xray @id=decl-arithmetic @run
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
```xray @id=decl-comparison @run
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
```xray @id=decl-derived-order @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 5. Declarations

> Declaration-syntax anchors: `src/frontend/parser/xparse_decl.c` and `src/frontend/parser/xast_nodes_decl.h`. The frontend checks this chapter's language contracts uniformly. See §17 for current new XIR declaration-family qualification.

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

#### 5.1.1 `var` — mutable binding

<!-- xr-source:example decl-var -->
```xray @id=decl-var @check
var x = 1                         // type inferred as i64
var name: string = "Alice"        // explicit type
var count: i64                    // no initializer: starts with the default value 0
var left, right, top: i64         // three variables, each starts with 0
var maybeName: string?            // defaults to null
var title: string                 // defaults to the empty string
var names: Array<string>          // defaults to an empty array
```
<!-- /xr-source -->

- Reassignable.
- Must have an initializer **or** a type annotation; otherwise a compile error.
- `var a, b, c: T` declares several variables of one type and equals a `var` for each name: each starts with the default value of `T`, and they are independent. This form takes no initializer; `var a, b: i64 = 0` and `var a = 1, b = 2` are compile errors. To give values, write a `var` for each name or `var (a, b) = (1, 2)`.
- The initializer may be omitted only when the type has a default value. Numeric types default to `0` / `0.0`, `bool` to `false`, `rune` to U+0000, `()` to unit, `T?` to `null`, `string` to `""`, and `Array` / `Map` / `Set` to an empty container. Each element of a tuple or a fixed array `[T; N]` takes the default value of its own type. In a struct that declares no `init`, each field takes the default written at its declaration, or else the default value of its type. If any part has no default value, the whole type has none.
- Every execution of the declaration creates a new empty container, and variables never share their contents.
- Enums, class instances, interfaces, unions, functions / closures, `Sender`, `Receiver`, `Task` and structs that declare an `init` have no default value. They need an initializer; omitting it is compile error `E0352`.
- Class fields are stricter. A class without a constructor can be created as `C()` only when each field has a default written at its declaration, or is a number, a `bool`, a `rune`, or a struct whose own fields all meet the same condition. Other fields, including `string`, containers, tuples and optional types, must be given a value at the declaration or in `init`.

#### 5.1.2 `const` — immutable binding

Every `const` creates a read-only binding. For a simple name declaration `const x = E`, the following table lists the initializer forms guaranteed to produce a compile-time value. Parentheses preserve the classification of their contents.

| Initializer form | Compile-time guarantee |
|---|---|
| Integer, floating-point, Boolean, rune, or non-interpolated UTF-8 string literal | The literal supplies the value. Ordinary and raw strings follow the same rule. A contextually typed `null`, the Unit literal `()`, and payload-free enum variants also have fixed values. |
| A visible, readable name with an established constant value | The name supplies that value, as in `const BASE = ROOT` following `const ROOT = "路"`. Module qualification and selective imports follow normal visibility rules. |
| Unary `-` or `~` and binary `+ - * / % & \| ^ << >>` on integer constants | Evaluation uses ordinary integer width and signedness rules during compilation. For example, `const PAGE = 8 * 1024`. An evaluation error such as division by zero is a compile error even when the binding never appears in a tuple index. |
| Unary floating-point `-`, or binary `+ - * /` with a floating-point result, on numeric constants | Ordinary numeric rules select conversions and the result width. Each operation rounds to its own `f32` or `f64` precision, including ordinary signed-zero, infinity and NaN behavior. An implicit numeric widening required by the declaration also occurs during compilation. |
| `+` between two string constants | Concatenation joins the UTF-8 bytes during compilation, including embedded NUL bytes. Chaining is allowed, as in `const PATH = BASE + "/api"`. Executing the initializer performs no string concatenation. |
| An interpolated string whose fragments are all constants and use built-in text conversion | Formatting and concatenation during compilation produce the same UTF-8 bytes as ordinary interpolation. Given `const version = 1 + 1`, the declaration `const path = "api/v${version}"` produces `"api/v2"`. Executing this initializer performs no formatting or concatenation. |
| `comptime expr` or `comptime { ... }` | Evaluation follows the closure, effect, and resource rules in §3. Success produces a constant, including admitted aggregate values. Failure is a compile error. |

Other initializer forms guarantee only read-only binding permissions. These include reading a parameter or a `var`, ordinary calls, explicit casts, comparisons, conditional expressions, ordinary aggregate construction and field reads. A runtime operand in arithmetic, or any interpolation fragment that needs a runtime value or a user-defined `Stringable.toString()` call, gives the whole initializer ordinary evaluation semantics. Interpolation preserves left-to-right evaluation. Classification follows the complete initializer, its operand types and the bindings of its names. An ordinary `const x = f()` uses ordinary call evaluation. Write `const x = comptime f()` to require compile-time execution of the function. Optimization can simplify an ordinary expression without changing its constant eligibility.

Implicit constant operations use values established when the declaration is checked. When a generic value depends on instance type arguments, place the operations or template inside a single `comptime` expression or block to require the whole computation during compilation of each instance (§3).

These guarantees concern computation of the initializer. A string used at runtime still follows the loading and lifetime rules for string literals. In `var x = comptime f()` the right-hand side is evaluated at compile time, and subsequent reads of the mutable name observe its current value. Destructuring and immutable instance fields retain the read-only permissions specified for those forms.

<!-- xr-source:example decl-const -->
```xray @id=decl-const @check
const PI = 3.14159
const MAX_LEN: i64 = 1024
```
<!-- /xr-source -->

- An initializer is **required** and reassignment is forbidden (compile error `E0353`). The type may be inferred or annotated.
- Each declaration binds one name or destructuring pattern. Use separate declarations for independent names, or destructure related values with `const (a, b) = pair`.
- `const` fixes the binding and its value-semantic components: Array elements, appends, and value-type fields cannot be mutated through it. Ordinary `const snapshot = source` is legal and preserves a logical copy; it does not require explicit `move` / `copy` or a unique source backing store.
- Value semantics stop at class and synchronized identity boundaries. `const xs = [Counter()]` does not freeze Counter; ordinary class methods may still mutate the referenced object. Replacing an array element through a writable copy does not change the elements of `xs`.
- Audited synchronization handles such as `Sender`, `Receiver`, `Atomic`, and `Mutex` may use `const` to fix the binding. Their audited APIs can still change protected internal state. `const` alone proves neither Sendable nor concurrency safety.
- Saving a copyable read-only value into `var` produces a writable logical copy. It does not acquire a writable borrow of the original place or remove the referenced class object's own permission restrictions.

<!-- xr-source:example decl-capability -->
```xray @id=decl-capability @run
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

`const` modifies only bindings or fields. The general `const T` type form is removed: its old spelling in parameters, return types, aliases, field types, function types, tuples, unions, and generic arguments is a syntax error, with no type identity, implicit conversion, or compatibility alias. Read-only permissions follow value components and stop at class or synchronization identity boundaries. Ordinary value copying requires neither explicit `copy value` nor `move value`; see §2.14.5 for these prefix expressions.

These are language contracts. See §17 for current new XIR implementation qualification of complete declaration families; these examples do not claim implementation completion. Cross-execution sharing additionally requires the type and boundary contracts in §10.

#### 5.1.3 Destructuring bindings

<!-- xr-source:example decl-destructuring -->
```xray @id=decl-destructuring @check
// array destructuring
var [a, b, c] = [1, 2, 3]
var [first, , third] = [10, 20, 30]         // skip elements

// tuple destructuring (multi-return)
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }
var (q, r) = divmod(17, 5)

// the annotation follows the pattern and is the type of the whole value
var (level, tags): (u8, Array<string>) = (1, [])
```
<!-- /xr-source -->

Constraints:
- The number of destructured bindings must match (except with rest patterns).
- Destructuring requires an initializer. The type of the whole value may follow the pattern, and the initializer is checked against it as in `var x: T = …`.

The new XIR admits flat Tuple `var` / `const` destructuring with identifier or `_` leaves, exact ordered arity, Unit and comma-marked singletons, for locals, module bindings and closure capture. Evaluate the RHS once and take out every field before starting the first binding, then start the bindings one by one in pattern order. No user code runs between two of them, so a program cannot observe a partly started destructuring. `_` creates no name and ordinary generics retain definition-time constraints and permissions. Nested patterns, rest, array destructuring, spread and match remain separate legal but unimplemented obligations and reject at the current entry; this flat subset does not complete all destructuring. The type follows the whole pattern and is not written on single names. See §17.35 for exact preparation, failure and initialization rules.

#### 5.1.4 `ref`: naming a place

`const b = ref place` and `var b = ref place` create a name that owns no value: it is another name for that place. Ordinary `const b = a` and `var b = a` still give the name a value of its own.

<!-- xr-source:example decl-ref-name -->
```xray @id=decl-ref-name @run
struct Row {
    cells: Array<i64>
    label: string
}

fn work() {
    var rows = [Row{cells: [1, 2], label: "a"}, Row{cells: [3], label: "b"}]
    const first = ref rows[0].cells     // reads it, copies nothing
    print(len(first), first[1])
    var cells = ref rows[1].cells       // may change it: this is the array in `rows`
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

- **Place.** `place` is a variable, or what a variable, a parameter or `this` leads to through fields, indexes and `!`. A temporary such as a call result has no place; store it in a variable first (`E0356`). The place is found once, at the declaration: an index out of range, a missing key and a `null` in front of `!` stop the program there, and a later change of the index variable does not affect the name.
- **Permission.** A `const` name can only read, and a `var` name can write. `var` needs a place that can be written; ordinary parameters, `const` variables and their parts allow `const` only (`E0353`). Assigning to a writable name writes the place, as with a `ref` parameter.
- **One place.** `b = ref other` is an error (`E0207`), and a destructuring declaration cannot use `ref`. The type of the name is the type of the place.
- **Lifetime.** From the declaration to the last use, not to the end of the block. Meanwhile a `const` name lets others read the place but not change it, and one place can have several; a `var` name is exclusive, and nothing else can read or change the place. Conflicts report `E0382` under the rules of views and `ref` parameters (§2.4.2, §2.14.4), which include class fields and module variables that called code may access. The name can be lent again: with `const c = ref b`, `var c = ref b` or `f(ref b)`, the outer name is usable again after the last use of the inner one.
- **No ownership.** The name cannot be moved (`E0397`), and neither can the owner while the name is in use (`E0382`). For a value of its own, write `const own = copy b`.
- **Not kept.** A closure cannot use such a name yet, and a function cannot use one of the top level (`E0363`); pass it as an argument. A variable that a closure uses can be lent too, but no closure that uses it may run while the name is in use (`E0382`).
- **Suspension.** A name for a place in a variable of the current function can stay in use across `await` and other suspension points. A name for a class field, a module variable or a variable that a closure uses too cannot.

<!-- xr-source:example decl-ref-name-conflict -->
```xray @id=decl-ref-name-conflict @error=E0382
fn work() {
    var data = [1, 2]
    const view = ref data
    data.push(3)            // error: view is used again below
    print(view[0])
}

work()
```
<!-- /xr-source -->

`const hit = ref map.get(key)` borrows the value found in `map`, or is `null` when there is none; `map` cannot change until the last use of `hit`. It only reads and inserts no key. To change an entry that is there, write `var item = ref map[key]`.

### 5.2 `fn` function declaration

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

#### 5.2.1 Basic form

<!-- xr-source:example decl-fn-basic -->
```xray @id=decl-fn-basic @check
fn add(a: i64, b: i64) -> i64 {
    return a + b
}

fn greet(name: string) -> () {         // explicit Unit
    print("Hi ${name}")
}

fn echo(x: i64) {                       // omitted return type = ()
    print(x)
}
```
<!-- /xr-source -->

**Key points**:
- Parameters **must** carry type annotations (consistent with arrow functions). Each parameter has its own type, and `fn f(a, b: T)` is a compile error: a name without a type does not take the type of the next name.
- An omitted return type means `()` (Unit); explicit annotation is recommended for readability.
- The function body must be a block.

#### 5.2.1.1 Error Signatures

A named function without `throws` guarantees no business error. Write `throws(E)` after the parameters and before the result; a Unit-returning function can use `fn run() throws(E)`. Legal error types are defined in §2.2.2. A clause without a type is an error (`E0210`); `throws(Error)` permits every error, and `throws(Never)` is equivalent to omission. A union of error enums permits multiple error types.

<!-- xr-source:example 006-5-declarations-example-006 -->
```xray @fragment
fn add(a: i64, b: i64) -> i64 { /* body omitted */ }
fn parse(s: string) throws(ParseErr) -> i64 { /* body omitted */ }
fn load(path: string) throws(IoErr | ParseErr) -> Config { /* body omitted */ }
fn runAll() throws(Error) { /* body omitted */ }
```
<!-- /xr-source -->

These examples show signatures with bodies omitted as comments; ordinary definitions require bodies. The compiler checks each body locally using callee signatures: uncaught errors must be a subset of the declared error type. An excess error is diagnosed with a suggestion to add or widen `throws(...)`. A call propagates business errors by default and can be handled in a `try { } catch` region (§8). Callers rely on signatures, without whole-program error inference.

Top-level statements of the entry file and module-state initializers implicitly allow arbitrary errors (§5.2.8), but propagation sites still require marking. `fn main()` is an ordinary named function and gets no such permission. Expected closure types and local closure inference follow §2.8.1; that inference rule does not apply to ordinary named functions omitting `throws`.

Throwing public standard-library APIs must declare typed `throws(E)`, which may include error-constrained generic parameters; non-throwing APIs need no extra clause. Other code may write `throws(Error)` at a boundary that does not limit its errors. Freestanding and `@strict(alloc)` scopes prohibit the erased error type `throws(Error)`; constrained generic error clauses remain legal. Panic is not part of `throws`.

#### 5.2.2 Default Values and Named Arguments

<!-- xr-source:example decl-fn-default -->
```xray @id=decl-fn-default @run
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

- Default values are evaluated at the **call site**: when a trailing argument is omitted, the compiler completes the call with the default expression, evaluating it once per omitting call in argument order.
- Borrow checking covers each default expression that runs. Reading a module `const` record whose fields consist entirely of numbers, booleans, runes, strings or nested records of those values cannot reach mutable storage through another borrow. Fields holding arrays or object references still require access checks.
- Passing an explicit `null` passes `null`; it does **not** trigger the default (defaults are used only when the argument is omitted).
- Parameters with default values must appear consecutively at the tail of the parameter list.
- Default arguments apply only to **direct calls of a named function/method/constructor**. A call through a function value (a function-typed variable) carries no default expressions and must pass every argument.
- An override cannot write a default again (`E0374`). A default belongs to the class that declares the method first, and a call through any derived class takes it from there; the module that omits the argument imports that class.
- Default expressions are checked against the parameter type in the declaring module, type-parameter and member-authority scope, including unused declarations; they cannot reference caller locals. Parameters of this invocation (including preceding parameters) and `this` are not in default-expression scope. Ordinary generics use only their definition constraints, without gaining capabilities from a concrete instance.
- Evaluate the receiver or callee first, explicit arguments left to right next, and omitted trailing defaults once each in declaration order last. An explicit argument suppresses its default. Defaults permit ordinary admitted function effects; suspension, failure and owned-result cleanup follow ordinary call rules. Failure preserves earlier side effects and does not enter a callee body that has not started.
- A function's `throws(E)` bounds only its body, excluding parameter defaults evaluated by the caller. A call includes the declared callee errors and errors escaping the defaults actually evaluated for that call; explicit arguments incur no errors from skipped defaults. Apply actual generic substitution before checking this rule; do not unconditionally add every default's errors to the function signature.
- Default expressions are checked at their declaration. For `fn f(x: i64 = read()) {}`, a call to `f()` incurs the default expression’s business errors, while `f(1)` skips evaluation of the default expression. The caller checks escaping errors according to §8.
- Defaults may use private names accessible to their declaration; exported callers gain no direct access to those names. Check defaults at their declaration and execute through the same Checked specialization and revalidation pipeline, without caller-side rebinding or runtime AST expansion that bypasses authority. Constructor argument defaults run before field defaults and the constructor body and cannot observe partially constructed `this`.

- Ordinary generic calls complete type-argument inference and all constraint proofs from explicit arguments and existing result context before evaluating omitted defaults. An omitted default contributes no additional caller-side inference evidence; its definition still checks against the formal generic type and original constraints.
- Default computation does not inherit the body promises of the called function or constructor. Expecting a synchronous function value constrains that value only, not the expression that computes it. A constructor whose body never suspends does not forbid suspension in defaults evaluated beforehand by the caller; complete evaluation must still satisfy the actual caller's promises.

##### Named Argument Binding

Positional arguments must precede named arguments. Each formal is bound at most once. Unknown names, duplicates, naming a parameter already supplied positionally, and positional arguments after named arguments report E0327. Rest arguments remain positional. Direct named-function, method and constructor calls use the called declaration's parameter names. Function values, including const aliases of named functions, accept no labels.

<!-- xr-source:example decl-named-arguments -->
```xray @id=decl-named-arguments @check
fn request(url: string, method: string = "GET", followRedirects: bool = true) -> string {
    return "${method} ${url} ${followRedirects}"
}
request("https://a")
request(url: "https://a", followRedirects: false)
```
<!-- /xr-source -->

Evaluate the receiver/callee first, explicit arguments in written order, then omitted defaults in declaration order. Reorder already evaluated values into formal slots, never expressions. Expected types and generic evidence use the bound formal positions; defaults provide no extra caller inference evidence. Place `ref` or `move` after the label and before the value. Parameter names are exported API and retain their names across modules. See §3.11.

#### 5.2.3 Multiple return values

<!-- xr-source:example decl-fn-multi-return -->
```xray @id=decl-fn-multi-return @check
fn divmod(a: i64, b: i64) -> (i64, i64) {
    return (a / b, a % b)
}

var (q, r) = divmod(17, 5)
var result = divmod(10, 3)        // result has type (i64, i64)
```
<!-- /xr-source -->

**Constraints**:
- The return type wraps the tuple in parentheses: `(i64, bool)`.
- A single return value omits the parentheses: `: i64`.
- `return (a, b)` requires the parentheses; bare comma `return a, b` is a compile error (`E0801`).

#### 5.2.4 Parameter modes

Ordinary parameters default to READ. Writable borrowing uses `name: ref T`; acquiring ownership of a value uses `name: move T`, for copyable values as well as noncopyable resources. A parameter mode is a declaration contract, independent of whether the concrete ABI passes a value, pointer, or handle.

<!-- xr-source:example decl-fn-param-modes -->
```xray @id=decl-fn-param-modes @check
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

| Parameter mode | Semantics |
|--|--|
| none (READ) | The parameter binding cannot be rebound and its value-semantic components are read-only; a value without a container that takes no more than 128 bytes can be saved or returned directly, and any other needs `copy` (§2.14.3) |
| `ref` | Exclusive writable place borrow; mutations write back to the caller, and the call site must write `ref place` |
| `move` | The callee acquires ownership and final destruction responsibility; the parameter binding may be rebound and its value-semantic components mutated. A container that exists already is handed to it with `move` or `copy`, see below |

**Handing a container to a `move` parameter takes a word.** When the argument has a place already (a variable, a parameter, a field, an element, the result of `map.get(key)`, or a conditional expression with one of these in a branch) and the value has an Array / Map / Set / `JSON.Value` in it (decided as in §2.14.3), write one of these:

| Form | Meaning |
|--|--|
| `move x` | Gives away a local variable or a `move` parameter of this function; `x` cannot be used again until it is assigned. Write `(move x)!` when `x` may be null |
| `copy x` | Hands over another value, and `x` stays usable. It also works for fields, elements, module variables and variables of the function around a closure |
| `exchange(ref x, next)` | Takes the value out of the place and leaves `next` there (§13) |

None of them is `E0397`; when `x` is only borrowed (§2.14.3) it is `E0383`, and `copy` is the way. A value of more than 128 bytes takes `move` or `copy` too when it has no container, and none of them is `E0330`. A literal and the result of a constructor or a call have no place yet and are passed as they are. Functions, methods (including `push`, `set` and the sends of a channel), constructors, interface methods, function values and `go` all follow this rule.

<!-- xr-source:example decl-fn-hand-over -->
```xray @id=decl-fn-hand-over @error=E0397
fn total(rows: move Array<i64>) -> i64 {
    var sum = 0
    for (row in rows) { sum += row }
    return sum
}

fn main() {
    const rows = [1, 2]
    print(total(rows))          // error: write move rows or copy rows
    print(rows)
}

main()
```
<!-- /xr-source -->

<!-- xr-source:example decl-fn-hand-over-words -->
```xray @id=decl-fn-hand-over-words @run
class Batch {
    rows: Array<string> = []
}

fn send(rows: move Array<string>) -> i64 {
    rows.push("end")
    return len(rows)
}

fn main() {
    const rows = ["a"]
    print(send(copy rows), rows)                // rows stays usable
    print(send(move rows))                      // rows is given away, not copied

    const batch = Batch()
    batch.rows.push("b")
    print(send(exchange(ref batch.rows, [])))   // takes the field's value and leaves an empty array
    print(len(batch.rows), send(["c"]))         // a literal is passed as it is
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

A READ Array parameter cannot be indexed for writing, passed as a receiver to `push`, or rebound. `var own = copy xs` gives a copy that can be mutated without changing the original argument. Saving a copyable value does not permit a borrow to escape; views and noncopyable resources cannot thereby become ordinary owned copies. A READ class parameter also cannot be rebound, but may invoke methods that mutate the same object. READ does not mean that the entire reachable graph is immutable.

A `ref` argument must be an exactly typed writable place, not a `const`, READ parameter, or temporary. `ref` types are invariant. §3.0 E2 evaluates the receiver and every argument before exclusive access begins. That access covers checks, necessary COW detachment, mutation, and writeback. Borrowing the receiver early must not reject `a.push(a[0])`. Assignment still follows E5: location subexpressions, index, right-hand side, then storage.

Copyable types, including Array, may also declare `move` parameters. Initialization, use after explicit movement, consumption of noncopyable resources and active borrows require checking; see §2.14.5. Parameter modes participate in function type identity; READ/ref/move do not implicitly interchange. See §17 for current implementation qualification of consumption, resource declarations and complete `ref` / view calls; these language contracts do not imply implementation completion.

A consuming parameter acquires local owning responsibility at function entry. An implicit last-use move and explicit `move` have the same observable result. Release order is specified in §16.8, with complete implementation qualification in §17.

Ordinary outputs use return values, tuples, or structs. Business errors follow §8's typed `throw` / `catch` channel; no global `Result<T,E>` is introduced. C ABI output locations use `MutPtr<T>` rather than an output parameter mode in ordinary Xray functions.

#### 5.2.5 Rest parameters

<!-- xr-source:example decl-fn-rest -->
```xray @id=decl-fn-rest @check
fn sum(...nums: i64) -> i64 {
    var total = 0
    for (n in nums) { total += n }
    return total
}

sum(1, 2, 3)        // total = 6
```
<!-- /xr-source -->

- An ordinary named function or a method may declare one final READ rest parameter, `...name: T`, without a default, `ref` or `move`. Instance and static methods of a class, struct or enum follow the same rules. Anonymous functions, constructors, operators and interface members cannot have one. Nested named functions retain authentic capture and owner rules.
- An overriding method has a rest parameter exactly when the method it overrides has one. A method with a rest parameter does not satisfy an interface requirement written with `Array<T>`.
- The body receives a read-only `Array<T>` binding. Elements meet existing Array storage and copying requirements; rest does not ask them to be Sendable. Ordinary value copying, COW, identity and failed cleanup apply.
- Fixed parameters retain ordinary argument and default rules. Legal trailing defaults precede rest; a dynamic Array cannot supply fixed parameters.
- Function values retain their rest shape, `fn(...T) -> R` or `fn(P, ...T) -> R`. These are distinct from ordinary `fn(Array<T>) -> R` and fixed-arity functions, without implicit adapters. Existing result, error and execution-promise matching still applies. Calling a function value does not acquire declaration defaults.
- Calls may use static Tuple spreads and at most one final Array spread of the same element type (§3.9), after ordinary rest arguments. The tail becomes one owned Array. Evaluate explicit arguments once from left to right, then omitted fixed-prefix defaults.

#### 5.2.6 Function hoisting

<!-- xr-source:example 006-5-declarations-example-012 -->
```xray @check
main()                       // OK: the function declaration is hoisted

fn main() { print("hi") }
```
<!-- /xr-source -->

- Top-level `fn` declarations are hoisted to the top of the current scope.
- `var f = (x: i64) -> x` (an arrow function bound to a variable) is **not** hoisted.

#### 5.2.7 Tail calls

The compiler does not rewrite a tail call into a loop. A call written after `return` is an ordinary call, in self recursion and in mutual recursion alike: every call that has not returned yet takes stack, and the capacity of the stack limits the depth. When the stack runs out, the program prints a `stack overflow` diagnostic and ends with a failure status (§16.4).

`xray run` and a native program reach different depths. The C compiler produces the final code of a native program. It may or may not remove a tail call, and programs must not rely on either. Where the depth grows with the data, write a loop.

A statement that explicitly gives up the current call frame, `become`, is planned and not available yet.

<!-- xr-source:example 006-5-declarations-example-013 -->
```xray @check
fn factorial(n: i64, acc: i64 = 1) -> i64 {
    if (n <= 1) { return acc }
    return factorial(n - 1, acc * n)     // an ordinary call: each level takes stack
}
```
<!-- /xr-source -->

#### 5.2.8 Program entry point

xray has **no fixed `main` entry function**. A program runs the top level of its **entry file** in order: `fn` declarations are hoisted and registered; expressions and statements run immediately.

<!-- xr-source:example 006-5-declarations-example-014 -->
```xray @run
// hello.xr (entry file)
print("loading")          // top-level statement, runs immediately
fn greet() { print("hi") }
greet()                   // must be called explicitly
```
```output
loading
hi
```
<!-- /xr-source -->

- The entry file is the file given directly to `xray run`, `xray build`, and similar commands, also in a project of several files. The `main` field under `[project]` (or `[package]` for a package manifest) of `xray.toml` can name the entry file, for example `main = "src/main.xr"`; no command takes the entry file from it yet.
- **Only the entry file may contain executable top-level statements.** The top level of an imported module may contain only declarations (`import`, `export`, functions, type and interface declarations, `extern "C"` blocks) and module-state declarations with their initializers (`const`, `var`, and their initializer expressions). A standalone expression statement or control-flow statement in an imported module is a compile error. Module state is initialized in the topological order of §11.6.
- Top-level statements of the entry file and module-state initializers implicitly allow arbitrary errors; propagation sites still require marking. An uncaught error prints `[Uncaught Error] <value>` and exits with code 1 (§8).
- A top-level binding of the entry file belongs to the task that runs the top-level statements, and has a value once its own statement has run. It follows the rules of a local variable: it can be handed over with `move`, and what it still holds is released when the top-level statements end, in reverse order of declaration. Tasks that still run, Iterators, and stored function values each keep the bindings that they use, which are released when the last of them is gone. One that no function uses may also hold a view. An exported binding stays until the program ends and cannot be moved (`E0397`).
- The compiler follows by name which functions use the bindings of the entry file. A use through another named function, a function value, a closure, or a default argument counts as well, and storing a function in a tuple or an Array uses it. Neither inlining nor dead-code elimination changes the result. These checks rest on it:
  - **A value before its use.** A top-level statement that uses a binding without a value yet, itself or through a function that it uses, is refused with `E0372`; the diagnostic names the functions on the way and the line that gives the value. A function may be declared before the binding, as long as the first statement that uses the function comes after it.
  - **No use after a move.** Once `move` has handed over the value of a binding, the binding cannot be used until it has another value (`E0396`), and no function that uses it can run (`E0382`). A function value that uses it can neither be returned nor be stored in a place that lives longer (`E0382`). Tasks and Iterators have a copy of their own of a `const` that can be copied, whatever happens to the binding. A `const` that cannot be copied is not for them once it is moved anywhere, and neither is a `var` that is moved for an Iterator (`E0382`).
  - **Functions that run beside the script.** What `go`, `Thread.spawn`, `produce`, and a `sendable fn` run must not use a `var` of the entry file (`E0363`), and a `const` that they use must be Sendable (`E0358`).
  - **Members of types.** Field defaults, constructors, and methods must not use a binding of the entry file (`E0363`). Pass the value in or keep it in a field.
  - **Exported functions.** They must not use a binding of the entry file (`E0363`).
  - A `const` whose value is a scalar, a string, or a unit enum case known at compile time is not a use of a binding: members of types and exported functions can use it wherever it stands.
- A file whose top level has only declarations and exports at least one of them is a library module. It is treated as one when it is checked or run directly, and the two items above do not apply to it.

After handing over `buffer`, give it a value first:

<!-- xr-source:example decl-script-move -->
```xray @id=decl-script-move @run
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

The diagnostic names the functions on the way, here `work → increment → count`:

<!-- xr-source:example decl-script-capture -->
```xray @id=decl-script-capture @error=E0363
var count = 0
fn increment() { count += 1 }
fn work() { increment() }
go work()                 // error: work → increment → count
```
<!-- /xr-source -->

- `fn main()` has no special meaning and follows the same rules as any named function: omitting `throws` means it does not throw. The entry file can call `main()` directly at top level:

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

- Top-level statements have no fixed thread by default. A program that needs the main thread starts its entry file with `@entry(main)` (§5.2.11).
- Top-level `return` is forbidden (compile error `E0306`).

#### 5.2.9 `extern "C"` C FFI Declaration Blocks

**Status: Partly implemented.** Only foreign functions of the form `fn(i64) -> i64` can be declared so far, under these conditions:

- The declaration is in the entry file. The only C unit (`[[native.unit]]`) in the `xray.toml` of the same project provides the function: one C11 source file, in which the function has the name of the declaration, without include folders, macro definitions, or libraries to link.
- `safe`, `main`, `pinned`, and `blocks` are in effect, and `reenters` is refused.
- `xray build` compiles that source file and links it into the executable. For `xray run`, the manifest must also say `vm = "verified-dynamic"`, name a dynamic library built from the same source file, and give a complete symbol contract. It supports a single foreign function, on macOS ARM64 and Windows x64 only.

Other parameter and result types, declarations in imported modules, several C source files, system libraries, symbol renames, the comparison of structure layouts, and passing a `CFn` to C are not implemented yet. The following are the rules of the complete feature.

`extern "C"` functions and `CFn` callbacks must not throw business errors. A Xray function exported to C must also be non-throwing. To report failure across the boundary, catch it in a Xray wrapper and convert it to a C status code.

In hosted executions that provide blocking compensation, a foreign call marked `blocks` requests compensation on entry, subject to the runtime's thread limits and backpressure. With the modifier omitted, the runtime treats the call as potentially blocking and requests compensation at the C6 blocking threshold. Execution continues on the original thread when the call returns. See §16.4 for suspension and cancellation during the call.

A foreign function may write `pinned` before `fn` (for example `pinned safe fn glClear(mask: u32)`) to say that it keeps state on the calling thread, or `main` to say that it works only on the main thread. The rules for calling it are those of a `pinned fn` and a `main fn` (§5.2.11).

An `unsafe extern "C"` block declares only external **functions** with the C ABI; leaving out `unsafe` is a compile error. External functions have no Xray body. The author of the declaration vouches for the memory safety of a function marked `safe`; it can be called directly, and its signature must not contain `Ptr<T>`, `MutPtr<T>`, or `CFn`. Calls of all other functions must be inside `unsafe { }`:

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

Libraries, targets, symbol renames, native sources/objects, typed flags, hashes, and licenses belong to the NativePackagePlan in `xray.toml`, not ordinary source. An `extern "C"` block does not accept `dylib`/`link` clauses, bodies, data/globals, structs, unions, packed layouts, or flexible members.

C ABI aggregates use ordinary Xray structs bound to a C header/type by `[[native.layout]]`. Before linking, the builder compiles static assertions for `sizeof`, `_Alignof`, and every `offsetof`; any mismatch fails closed. **Unimplemented:** the compiler reads `[[native.layout]]` and checks its form, but does not compare the layouts, so a struct that differs from the C type builds as well. `mem.sizeOf`, `mem.alignOf`, and `mem.offsetOf` below do not exist yet either:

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

Rules:
- The ABI string is mandatory; `"C"` is currently the only supported value.
- Functions inside an extern block declare signatures only and cannot have `{ }` bodies.
- The types and qualifiers of a function (`safe`, `main`, `pinned`, `reenters`, `blocks`) belong to the declaration, and the manifest holds only facts about the build. A symbol mapping is needed only where the C function has another name than the declaration. For now, the manifest of a shipping package (`audit_mode = "shipping"`) must still give a complete contract for every symbol. Compilation fails if a source file does not match its hash in the manifest.
- C output pointers write raw `Buffer` storage first. A success path may materialize `T` only with `unsafe { mem.assumeInitialized<T>(move buffer) }`, after exact size/alignment, complete output validity, success-path dominance, and header-layout evidence are proven. Partial or failed writes never produce `T`. `mem.assumeInitialized` is not implemented yet.
- Ordinary Xray functions have no output parameter mode. Returns always use `return value`, never `return move value`.
- Each target has one data layout, shared by the compile-time checks, the VM, the native backend, Slice/layout queries, and the comparison with C headers.
- The boundary types are `bool`, sized integers, `f32` / `f64`, `usize` / `isize`, `Ptr<T>`, `MutPtr<T>`, and `()` returns.
- C callbacks use `CFn<fn(A, B) -> R>`, not ordinary Xray function types. A `CFn` value must be a module-level, noncapturing Xray function with an exact signature match.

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

// zeroCmp is a module-level noncapturing function and can be used as a CFn callback.
```
<!-- /xr-source -->

#### 5.2.10 Manifest C ABI Exports

**Status: Unimplemented.** The compiler reads the export plan below and refuses a malformed one, but it exports no function: `xray build` makes executables only and has no option for a shared library or a C header. The following are the rules of the planned feature.

A module-level Xray function remains an ordinary `fn` in source. Its C ABI export, symbol, and visibility are selected by the typed export plan in `xray.toml`:

<!-- xr-source:example 006-5-declarations-example-019 -->
```xray @check
fn add(a: i32, b: i32) -> i32 {
    return a + b
}

print(add(19, 23))        // An ordinary function call inside Xray
```
<!-- /xr-source -->

```toml
[[export.c]]
xray = "add"
symbol = "xr_add_i32"
visibility = "default"
header = true
```

Rules:
- `xray` must resolve uniquely to a module-level function with a body; methods, function literals, nested functions, and extern declarations cannot be exported.
- `symbol` must be a nonempty C identifier; within one AOT bundle neither an Xray target nor a C symbol may occur twice.
- The types of an export boundary are `bool`, sized integers, `f32` / `f64`, `usize` / `isize`, `Ptr<T>`, `MutPtr<T>`, and `()` returns.
- Xray managed values and by-value aggregates are not exported directly; to share the memory of a structure with C, pass its address as `Ptr<T>` / `MutPtr<T>`.
- An export with `header = true` has a prototype in the generated C header. A shared library can export only functions that need no runtime initialization.
- The plan selects exports only; it never bypasses the ABI verifier or changes VM semantics or ordinary Xray calls.

#### 5.2.11 Suspension, Caller Obligations, and Threads

The types of the parameters and of the result leave three things open: whether a call can suspend, what the caller has to guarantee, and which thread the function needs. The following declarations state them.

#### `suspend fn` and `@strict(suspend)`: declaring whether a call can suspend

Named functions, ordinary methods and function literals carry no mark. The compiler infers from the body whether they can suspend. Only what hides the body from its callers declares it: function types (§2.8), interface methods, and methods that a subclass can override.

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

- An interface method is synchronous unless it says otherwise. When an implementation can suspend, the interface writes `suspend fn next() -> i64`; without it, an implementation that suspends is reported as `E0385` at the implementation. The implementation itself does not write `suspend`. A function type that the interface leaves plain on a parameter is synchronous.
- An override must not suspend more than the method it overrides: when the body of the parent method never suspends, an override that does is reported as `E0385` at the override. A parent method that never suspends itself but lets its subclasses do so is written `suspend fn`, and a call through a parent reference then counts as one that can suspend. `suspend` is an error (`E0374`) on static and private methods, constructors, operators, named functions, and methods that no subclass can override.
- `@strict(suspend)` on a named function or method requires that it never suspends, whatever arguments it is given. The check covers the whole chain of calls; a violation is reported as `E0385` with that chain. On a method that can be overridden, every override has to keep to it. It does not change the function type and is not part of the module interface.
- `yield` in a generator body is not a suspension: `@strict(suspend)` on a generator checks the other operations of the body.
- `CFn` callbacks, the body of a dedicated thread, operators and the `defer` bodies of generators must never suspend anyway and need no mark.

#### `@strict(alloc)`: never taking memory

`@strict(alloc)` on a named function or method requires that no call of it takes memory from the allocator, whatever arguments it is given. Both requirements can be written together: `@strict(suspend, alloc)`. A suspension allocates, so a function with `@strict(alloc)` never suspends either.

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

The check covers the whole chain of calls. A violation is reported as `E0339` with the chain down to the allocation:

<!-- xr-source:example decl-never-allocates-chain -->
```xray @id=decl-never-allocates-chain @error=E0339
fn label(n: i64) -> string { return "n = ${n}" }

@strict(alloc)
fn width(n: i64) -> i64 { return len(label(n)) }   // error: width -> label
```
<!-- /xr-source -->

- These allocate: creating a class object, an Array, a Map, a Set or a string (interpolation, concatenation and `toString()` included), `copy` of a container, taking a slice of a fixed-size array, keeping a closure that has captures, giving a function value whose function is not known at compile time a type with more errors, creating or advancing an iterator, using a Task, and turning an error into an `Error`. Writing an element of an Array, a Map or a Set counts as well: another value can share the storage, which is then copied first. An error that passes a `defer` is recorded by the runtime, which also allocates.
- These do not: structs, tuples, enums, nullable values and fixed-length arrays, reading a container, writing a view, a field or a variable, calling a method of a class, throwing and catching errors of a concrete type, and a closure that is used only during one call and captures parameters, values that are plain bytes, or `i64` variables.
- Panics, the growth of a stack and giving memory back are not covered.
- A non-escaping function parameter is the responsibility of the caller: when the body calls it, the function passed at each call must never allocate either, or `E0339` is reported at that call. A function with such a parameter can therefore only be called by name and not be used as a function value.
- Calling a stored function value or an interface method is always an error, because the compiler does not know what it runs. The requirement of a generic function has to hold for all type arguments.
- The error type of the signature has to be concrete: `throws(Error)` is reported as `E0333`, and a constrained generic error clause remains legal.
- On a method that can be overridden, every override has to keep to it. It does not change the function type.

#### `unsafe fn`: the caller keeps the promise

Some functions have preconditions the compiler cannot check, such as "`count` bytes starting at this address are readable". Declare them `unsafe fn`, and every call must appear in `unsafe { }`:

<!-- xr-source:example decl-unsafe-fn -->
```xray @id=decl-unsafe-fn @run
import mem

// The caller promises that count bytes starting at address are valid.
unsafe fn total(address: Ptr<u8>, count: i64) -> i64 {
    var sum = 0
    for (var i = 0; i < count; i++) {
        sum += unsafe { address[i] } as i64
    }
    return sum
}

// A buffer gives both the address and the length, so this function keeps the
// promise itself and its callers need no unsafe block.
fn totalOf(buffer: mem.Buffer) -> i64 {
    return unsafe { total(buffer.borrowPtr(), len(buffer)) }
}

fn main() {
    var buffer = mem.Buffer(4)
    unsafe { mem.set(buffer.borrowPtr(), 2, len(buffer)) }
    print(totalOf(buffer))   // prints 8
}

main()
```
```output
8
```
<!-- /xr-source -->

Rules:

- Module-level functions and the static and instance methods of classes, structs and enums can be marked. Write `unsafe` before `suspend`, and every other modifier before `unsafe`, as in `private static unsafe fn`. Constructors, operators, local functions, function literals and test functions cannot be marked.
- The call must appear directly inside `unsafe { }`. That includes `go` calls and functions of another module. The implicit `iterator()` call of a `for` loop is checked the same way.
- The marker does not turn the body into an `unsafe` block. Reading or writing a raw pointer in the body, or calling another `unsafe fn`, still needs `unsafe { }`.
- An `unsafe fn` is not a function value: it cannot be assigned, passed as an argument, or taken as a bound method value. Where a function value is needed, wrap it in an ordinary function or closure that keeps the promise itself.
- An interface method cannot be marked, and an `unsafe` method cannot satisfy an interface requirement. An override must be marked exactly when the method it overrides is.
- The marker is part of the public signature and counts in the module interface digest.

In the standard library, every function whose caller must guarantee a valid address should be declared `unsafe fn`. A function that can check its own precondition is not marked.

#### `unsafe` Fields: the Class Keeps Them to One Task

Several tasks may use an object of a Sendable class at the same time, so its fields cannot be assigned after construction (§10.12). A lock is the exception: its methods first make sure that a single task uses a field and then change it. The compiler cannot check that, so such a field is marked `unsafe`, like `private unsafe _value: T` in `sync.Mutex<T>`.

- Only the standard library can declare an `unsafe` field. It must be `private` and neither `const` nor `static`, its class must implement `Sendable`, and its type must be `Sendable`.
- The methods of the class use it without `unsafe { }`. They have to make sure that no other task uses the field while it changes, and that whoever uses it later sees the change.

#### `main fn` and `pinned fn`: Functions That Ask for a Thread

Some functions work only on the main thread, such as those that change a window. Others keep state on the thread of their caller, which therefore must not change under them. A declaration says so. The compiler reads the declaration only and infers nothing from the body.

| Declaration | Where it can be called |
|--|--|
| `fn` | anywhere |
| `pinned fn` | where the thread stays the same: a `go(pinned)` task, the thread of `sys.Thread.spawn`, the main thread, and the body of another `pinned fn` or `main fn` |
| `main fn` | on the main thread: the top-level statements of an entry file marked `@entry(main)`, a `go(main)` task, and the body of another `main fn` |

<!-- xr-source:example decl-thread-functions -->
```xray @id=decl-thread-functions @run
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
    label.show(await go load(7))        // still on the main thread after the wait
}

const label = Label()
await go(main) refresh(label)           // the object stays on the main thread and need not be Sendable
print(Task.isMain(), label.text)
```
```output
label: row 7
true row 7
```
<!-- /xr-source -->

<!-- xr-source:example decl-thread-refused -->
```xray @id=decl-thread-refused @error=E0338
main fn show() { print("on the main thread") }

fn helper() { show() }                  // error: `helper` can run on any thread
helper()
```
<!-- /xr-source -->

- **Form.** `main` or `pinned` stands right before `fn`, and only one of them may be written. `unsafe`, `suspend` and the other modifiers come before it, as in `export unsafe main fn`. Module-level functions, local functions, the methods of classes, structs, enums and interfaces, `extern "C"` functions, test functions and function types can carry it. A method that does keeps its `fn`, as in `main fn draw() { }`. Constructors and field defaults cannot, because they can run anywhere.
- **Entry.** A program has no fixed thread by default: after a wait its top-level statements may go on on another thread, and `Task.isMain()` is `false`. A line `@entry(main)` before the first import or declaration of the entry file makes the top-level statements run on the main thread. It is written once and only in the entry file; in a library file it is refused with `E0338`. It does not change what the functions of the file ask for.
- **Starting a task on the main thread.** Only code on the main thread may write `go(main)`. A task elsewhere that needs something done there sends the data through a Channel to a receiver on the main thread, or to a handler that was registered with `inbox` (§10.14). The arguments of `go(main)` stay on the main thread, so it can take ordinary mutable objects and every function value, which need not be Sendable. What `go(main)` runs may not use an outer `var` either (§5.2.8).
- **Function values.** A function that asks for less fits a place that allows more: a `fn` fits `pinned fn` and `main fn`, and a `pinned fn` fits `main fn`. The reverse does not hold. Keeping a `main fn` in a variable, field or container of an ordinary function type, or passing it to an `escaping fn` parameter, is refused with `E0338`.
- **Lent callbacks.** A non-escaping parameter runs only during the call, and when its type asks for no thread it runs on the thread of the caller. Code on the main thread can therefore pass a `main fn` to an ordinary function such as `items.forEach(...)`, and a function literal in that position may call a `main fn`. A `sendable fn` parameter may run on other threads, so this does not apply to it.
- **Overriding and implementing.** A method that overrides another or implements that of an interface may not ask for more than the original declaration (`E0374`). Where the original is a `main fn`, the new one may be a `fn`, a `pinned fn` or a `main fn`.
- **A `var` of a library module.** It belongs to the main thread: only code on the main thread and the initializers of its own file may use it, and any other use is refused with `E0338`. State that a library shares between tasks is a `const` of a synchronized type such as `Atomic` or `Mutex`.

#### Worked Examples

When a function literal stands where a synchronous `fn` is wanted, the compiler checks at its definition, under the current generic constraints, that it never suspends; specialization cannot supply a missing proof. Function values that it captures still go by their own types. Where no type is written, the body of the literal decides whether it can suspend (§2.8).

A default argument expression uses the parameter's declared expected type and is checked at its definition, even if no call omits that argument. Returning a restricted callable does not promise that computing the default cannot suspend; default evaluation effects still belong to the caller when an argument is omitted.

Closure capture and higher-order functions:

<!-- xr-source:example 006-5-declarations-example-020 -->
```xray @run
fn apply(f: fn(i64) -> i64, x: i64) -> i64 {
    return f(x)
}

fn main() {
    var base = 10
    var addBase = fn(x: i64) -> i64 { return x + base }   // closure captures base
    print(addBase(5))            // prints 15
    print(apply(addBase, 7))     // prints 17 (function passed as an argument)
}

main()
```
```output
15
17
```
<!-- /xr-source -->

Multiple return values (a tuple):

<!-- xr-source:example 006-5-declarations-example-021 -->
```xray @run
fn divmod(a: i64, b: i64) -> (i64, i64) {
    return (a / b, a % b)
}

fn main() {
    var (q, r) = divmod(17, 5)
    print(q)   // prints 3
    print(r)   // prints 2
}

main()
```
```output
3
2
```
<!-- /xr-source -->

### 5.3 `class` declaration

Classes have identity; assignment and saving a parameter copy references only. Class methods do not declare `ref` receivers. Ordinary methods invoked through a READ parameter or `const` binding may still mutate the object, but cannot rebind that parameter or binding. A `ref` / view access to a class field must retain the object. Its conflicts are decided by field at compile time (see §2.4.2); objects are not compared at run time.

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

> **About default public visibility and explicit overrides**:
>
> - Public is the **default visibility**—every field/method without `private` / `protected` is public; the language has no `public` modifier.
> - Visibility is **compile-time enforced**: accessing a `private` / `protected` member from outside the class, or a `protected` member from a non-subclass, reports `E0377`.
> - Every actual override must declare `override`. The compiler independently checks the non-private parent-chain target, signature and receiver contract; a missing marker, absent target or mismatch is an error.
> - Implementing an interface alone does not require `override`. Same-name different-signature methods and member hiding remain compile errors.
>
> The standard library and the regression tests consistently use the "omit the default modifier" style.

#### 5.3.1 Basic class

<!-- xr-source:example decl-class-basic -->
```xray @id=decl-class-basic @check
class Animal {
    name: string                       // field
    private _age: i64 = 0              // private field with default value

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

#### 5.3.2 Inheritance

<!-- xr-source:example decl-class-inheritance -->
```xray @id=decl-class-inheritance @check
class Animal {
    name: string
    init(name: string) { this.name = name }
    speak() -> string { return "..." }
}

class Dog extends Animal {
    init(name: string) {
        super(name)                    // **must** be the first statement (derived classes only)
    }

    override speak() -> string {         // Explicit parent method override
        return "woof"
    }
}
```
<!-- /xr-source -->

**Constraints**:
- A derived class constructor's **first statement** must be `super(...)` (unless no constructor is declared); otherwise it is a compile error.
- `this` must not be accessed before `super(...)`.
- **Overriding requires `override`**, only on class instance methods. Fields, constructors, static methods, struct and enum methods cannot declare it. Modifier order is optional visibility followed by `override`; class methods do not declare `ref` receivers.
- Same-name different-signature methods are not overloads or hiding; rename the method or use default arguments / named factories.
- Apart from an override, a derived class cannot declare a field or method, static methods included, with the name of an inherited member. A `private` member of the parent chain is not accessible, but its name stays taken. A violation reports `E0374`.
- By default, a class may be extended only in its declaring file. `export class` permits use from other files. Extending a class in another file requires an explicit `export open class` declaration on the parent. Direct, renamed and qualified imports and re-exports all use the original declaring file. This also applies to the standard library and third-party packages. One interactive session counts as one file.
- A subclass does not inherit openness. An open class may extend a non-open parent in the same file. Subclasses in other files may override inherited public and `protected` instance methods. Methods have no individual openness modifier. Every override requires `override`.
- A class with a private constructor or an operator declaration, a generic class and a class implementing `Sendable` cannot be declared `open`. A class defining an operator cannot have subclasses even in its own file. Inheritance also currently requires a non-throwing constructor on the parent. Without an explicit constructor, every field must have a non-throwing default. Violations of inheritance scope or eligibility report `E0350`.
- `open` acts as a contextual modifier only before `class` and must follow `export`. Attributes come first. `final` is an ordinary name. Bare `open class`, the obsolete `final class` form and individual `open` or `final` method modifiers report `E0211`.
- `super.method()` invokes the shadowed parent method from inside an override.

#### 5.3.3 Modifiers

| Modifier | Applies to | Semantics |
|--|--|--|
| (none) | field/method | Default public—externally visible |
| `private` | field/method | Accessible only inside the declaring class (including other instances of the same class); subclass and external access report `E0377` |
| `protected` | field/method | Accessible inside the declaring class and its subclasses; external access reports `E0377`. What counts is the class that contains the code, not the type of the object: a subclass may also access a `protected` member of a parameter `other: Base` |
| `override` | class instance method | Requires a matching non-private inherited signature and receiver contract; cannot narrow visibility: the override of a public method stays public, and the override of a `protected` method may stay `protected` or become public; a violation reports `E0374` |
| `static` | field/method | Class-level, not part of an instance; called as `ClassName.method()` |
| `const` | field | Immutable field—assignable once via `this` in the declaring class's constructor; later writes report `E0378` |
| `open` | exported class declaration prefix | Allows subclasses in other files |
| `unsafe` | method; private field of a standard library class | A method is written `unsafe fn` and its caller keeps the promise. For fields see unsafe fields in §5.2 |

**Modifiers may combine**: `private const secret: string = "key123"`, `protected static counter: i64 = 0`.

Static methods are qualified by their declaring type, for example `Box<i64>.make(value)` or `module.Box<i64>.make(value)`. Instance-qualified static access and type-qualified instance method calls or values are invalid. Ordinary name resolution lets a local binding shadow a type. Static methods have no implicit receiver and provide no `this` in their body or parameter defaults. Type arguments belong to the declaring type; a method's own type arguments belong to that method and cannot substitute for the former. Ordinary generic bodies are checked against definition constraints; instantiation cannot expand visibility or construction authority.

Direct static calls obey the trailing default-argument, left-to-right evaluation, effect, suspension and failure-cleanup contracts. Their function values capture no receiver and indirect calls require the full signature. Private static methods and private construction inside a static factory require declaration-owner authority; a public factory grants callers no direct access to private members. Results obey ordinary function value and ownership rules. Admitting static methods does not implicitly admit static fields, static initialization or inheritance rules.

> Use `const` for immutable fields.

#### 5.3.4 Constructors

An initializer can declare `init(...) throws(E)`; omission means non-throwing. Its `Type(...)` call propagates business errors according to that signature, and failure does not publish a partially initialized value. Methods, including static, enum, and operator methods, use the same clause position and local checking rules.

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

// Parameter types may be omitted (inferred from same-named fields)
class Vector2 {
    x: f64
    y: f64
    init(x, y) {         // equivalent to (x: f64, y: f64)
        this.x = x
        this.y = y
    }
}
```
<!-- /xr-source -->

- `init` is contextual at a type member declaration. The retired `constructor` declaration spelling is rejected without an alias. Elsewhere `init` remains an ordinary identifier.
- A class has **at most one constructor** (no overloading); multiple creation paths use `static` factory methods.
- Constructor parameters **may omit their types**—if a parameter shares a name with a field, the type is inferred from that field; otherwise an explicit type is required; call sites do not infer definition types or capabilities.
- The constructor implicitly returns `this` (compiler-injected).
- An explicit struct constructor evaluates declaration defaults in field declaration order before its body. Fields without a declaration default remain uninitialized, including numeric fields. A legal default constructor is synthesized only when no explicit constructor is declared.
- A legal implicit constructor infers its error type locally from field initialization; a construction call must mark or handle escaping business errors under §8. It does not infer from the caller or whole-program error sets, and non-throwing field initialization contributes no error.
- An explicit `init` must declare a `throws(E)` covering errors escaping both field initialization and its body; omitting the clause permits no business error to escape either region. Constructor parameter defaults contribute separately at the call site under §5.2.2; they are distinct from field-initialization errors.
- A field read requires initialization on every incoming path. Returning the whole `this`, calling a method on it, or capturing it requires every field to be initialized. Normal completion and bare `return` return the complete `this`; constructors cannot explicitly return another value. Failure publishes no partial struct and does not roll back prior external effects.
- A field that has its value is a place like a field of any `var`: the constructor may change a part of it, or lend it with `ref`, before the other fields have theirs. Doing either to a field without a value reports `E0372`, and to a `const` field `E0377`.
- Constructor fallthrough and bare `return` both execute exit cleanup before assembling and publishing the complete `this` from initialized fields. Permitted cleanup updates to mutable fields become part of the constructed result; failure publishes no result. This does not change ordinary explicit return expressions, whose values are evaluated and snapshotted before cleanup.
- A const field is initialized exactly once by its declaration default or a body assignment. A write is rejected if any incoming path may already have initialized it, including loop backedges. Mutable fields permit subsequent updates.
- A struct declaring explicit `init` admits field literals only in its declaring module; outside callers use `Type(...)` or a named factory. Structs without explicit `init` retain ordinary field-literal rules. Spread cannot bypass this boundary, and neither form grants private-field permission.
- Derived class constructors must call `super(...)` first.
- A `struct` may have **no** constructor. `Point()` is then available when every field has a default value (§5.1.1): numeric fields start at zero, `string` and container fields start empty. It is not available when some field has no default value.

#### 5.3.5 `Iterator<T>` and `Iterable<T>`

`Iterator<T>` is a built-in prelude interface. It is the pull protocol behind `for-in` and the return type of a generator function (§3.16):

<!-- xr-source:example decl-iterator-protocol -->
```xray @id=decl-iterator-protocol @fragment
interface Iterator<T> {
    hasNext() -> bool       // is another element available; does not consume one
    next() -> T             // take the next element and advance
    nth(index: i64) -> T    // advance index elements from the current position and return it
}

interface Iterable<T> {
    iterator() -> Iterator<T>
}
```
<!-- /xr-source -->

Rules:

- Any type implementing `iterator()` can be used with `for-in`; the built-in collections and `string` (by `rune`) already do.
- `for-in` guarantees only that it pulls through `hasNext()` / `next()`; nothing beyond the number and ordering of those calls is guaranteed.
- `next()` returns `T`, not `T?`: **exhaustion is not encoded in the return value**. The protocol is two-step — every `next()` / `nth()` must be preceded by a `hasNext()` that returned `true`. Calling `next()` after `hasNext()` is `false` violates the contract: the runtime reports it as an `E0432` panic rather than returning a zero value or a `null` that `T` forbids (§18.3).
- `Iterator<T>` is **single-use**: once exhausted, `hasNext()` stays `false` and it cannot be reset. Call `iterator()` again, or call the generator function again, to traverse again.
- Mutation during iteration follows the collection contract. Built-in `Array<T>` for-in owns a logical value snapshot; mutation or rebinding of the source array does not invalidate that snapshot (§14.7). Other collections and identity iterators define their own invalidation rules.
- `Iterator<T>` has no Source `close()` method. Lifecycle close drains registered generator cleanup; early abandonment never executes the ordinary remaining body (§3.16.3).

A generator function (one whose body uses `yield expr`) implements this interface automatically; it is never written by hand.

#### 5.3.6 Worked Examples

Self-contained programs that run as-is and pass `xray check` (comments show the real output).

Inheritance with explicit override:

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
    print(d.name)      // prints Rex
    print(d.speak())   // prints woof
}

main()
```
```output
Rex
woof
```
<!-- /xr-source -->

Named-value calls obey the contracts above, with complete implementation qualification in §17.

### 5.4 `struct` declaration

A copyable struct preserves logical copies according to the declared type of each field. Owned container fields such as Array retain value semantics; class and synchronized fields copy identity references only. Fields may be Arrays or classes. Structs are not restricted to scalars and strings, and copying a struct does not copy an entire class object graph. Fields still satisfy initialization, storage, and copyability requirements (§2.14.6).

A struct / enum method that mutates its own value-semantic components explicitly uses a `ref` receiver. A READ receiver may save a copyable value but cannot mutate itself directly. A `ref` method may write `this = v` to replace the whole value in the place that it was called on, by the rules of an assignment to a `ref` parameter. An enum has no field to write to, so this is how its `ref` methods change it, as in `ref next() { this = Light.Green }`. A READ method and a class method cannot assign to `this`. No method can take over its receiver, because the call would not show that the value goes away; `move finish()` is a syntax error. Declare a function or a static method with a `move` parameter instead, such as `static finish(builder: move Builder)`, and call it as `Builder.finish(move builder)`. See §17 for implementation qualification of complete aggregate, receiver, and borrow declaration families.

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
```xray @id=decl-struct-point @check
struct Point {
    x: f64
    y: f64

    magnitude_sq() -> f64 {
        return this.x * this.x + this.y * this.y
    }
}

// Two creation styles
var p = Point()                  // default-construct (zero-valued fields), then assign
p.x = 3.0
p.y = 4.0

var q = Point{x: 3.0, y: 4.0}        // struct literal: TypeName + { field: value }
var pt = Point{x: 1.0, y: 2.0}

// Value semantics: assignment and parameter passing copy
var b = q                            // b is an independent copy of q
b.x = 99.0
// q.x is still 3.0
```
<!-- /xr-source -->

**Field rules for aggregate literals** (identical to sealed Records):

- Every field name in the literal must be declared by the type; an undeclared name is compile error `E0380`.
- Every declared field must be set. Only fields that carry a **declaration default** or whose **type admits null** may be omitted; any other omission is compile error `E0381`.
- Struct field defaults are checked in the declaring module and type-parameter scope, including unused declarations; they cannot capture a construction caller's locals. Literals evaluate explicit fields in written order, followed by omitted fields' defaults in declaration order. An explicitly supplied field does not run its default. Defaults permit ordinary admitted function effects; failure preserves earlier side effects but publishes no partial struct value.
- Use `Point()` when a whole zero value is what you want; do not obtain zero values implicitly by omitting literal fields.
- **`union` is the exception**: its members share one storage location and exactly one is live, so a union literal sets **exactly one** member. Setting none (which member is live would be undefined) or several (the writes overwrite one another) is `E0381`.

<!-- xr-source:example 006-5-declarations-example-029 -->
```xray @check
struct Config {
    host: string
    port: i64 = 8080        // declaration default: omittable in a literal
    label: string?          // nullable: omittable in a literal
}

var c = Config{host: "localhost"}    // OK
// Config{host: "h", ports: 1}       // compile error E0380: no field 'ports'
// Config{port: 1}                   // compile error E0381: missing field 'host'
```
<!-- /xr-source -->

**Differences from `class`**:

| Dimension | `class` | `struct` |
|--|--|--|
| Memory model | Identity reference | Logical value; physical layout does not change the copy contract |
| Assign / save parameter | Copy identity reference | **Field-wise copy** (`var b = a` preserves a logical copy) |
| Inheritance | Supports `extends` | **No** inheritance |
| `implements` | ✅ | ✅ |
| Generics | ✅ | ✅ |
| `static` / `private` / `protected` / `const` | ✅ | ✅ |
| Constructor | `init(...)` | When omitted, `T()` requires a default value for every field (§5.1.1) |
| Literal | none | `TypeName{field: value, ...}` |

**When to use**:
- Math types (Vec2/Vec3/Quat/Color)
- Short-lived values (iterator state, ad-hoc tuples)
- Performance-sensitive data where heap allocation should be avoided

#### 5.4.1 Value-semantics example

A copyable `struct` is a value type: assignment and saving a parameter preserve logical copies field by field. An ordinary READ parameter accesses the value read-only and may save a copy, without requiring a particular physical ABI.

<!-- xr-source:example 006-5-declarations-example-030 -->
```xray @run
struct Point {
    x: i64
    y: i64
}

fn main() {
    var p = Point{x: 3, y: 4}
    var q = p            // struct assignment copies
    q.x = 99
    print(p.x)           // prints 3 (unchanged)
    print(q.x)           // prints 99
}

main()
```
```output
3
99
```
<!-- /xr-source -->

#### 5.4.2 Declaration alignment

A `struct` declaration may write `align(N)` after its type parameters and before `implements`, fixing a minimum alignment for every storage position of the type. Generic structs take the same clause, and the alignment does not change with the type arguments.

- `N` is an integer literal and must be a power of two no smaller than the struct's natural alignment (the largest field alignment). A non-power-of-two or a value below the natural alignment is a compile error, and so are zero, negative values and a result beyond the target platform's capability.
- Alignment is part of the declaration identity: two structs with the same name and field list but different `align(N)` are different types; they cannot be assigned to one another, compared, or used as the same generic argument.
- The type size is padded to a multiple of `N`. Array stride equals the padded size, so every element satisfies `N` alignment.
- Every storage position of the type satisfies `N` alignment: struct fields, module variables, stack values, heap values, and array elements. Safe code cannot observe addresses; `unsafe` and FFI can, so the constraint is guaranteed as observable behaviour rather than only recorded at the declaration.
- Without `align(N)` the type lays out at its fields' natural alignment.

#### 5.4.3 Values that cannot be copied: `move struct` and `move enum`

A type declared with `move struct` or `move enum` has values that exist once. Such a value can be read, changed in place, lent, and given away whole with `move`, but nothing makes a second one, even when the type holds a single integer. It suits values that stand for one thing in the world: a connection, a handle, a permit.

<!-- xr-source:example decl-move-struct -->
```xray @id=decl-move-struct @run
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

- **Giving it away always takes the word `move`.** A value that has a name already goes to a new name, a field, a parameter or another value as `move x`, and the old name cannot be used after that. Leaving the word out is `E0397`. `return x` needs none for a variable of the function itself. A value that is only borrowed cannot be given away, which is `E0383`; declare the parameter `move`, or use the value in place through `ref`.
- **`exchange(ref place, next)` keeps a place filled.** It puts the new value in and gives the old one back. That is how a value leaves a field, a module variable, or a variable that stays in use.
- **`copy x` does not work** and is `E0358`. A type parameter that asks for `Copyable` does not take the type either (§9.2). So it cannot be the element of an `Array`, a `Set` or a `Map`, a channel message, the result of a task or an error, and it cannot be passed to a `...` parameter.
- **What contains it cannot be copied either.** The rule applies to nullable values, tuples and every type argument of a generic struct or enum, even an argument unused by its fields or payloads. A `struct` or an `enum` with such a field or payload has to be declared `move` itself, otherwise the field is `E0358`. A class may hold one directly, because copying a reference to an object does not copy what is in the object.
- **Taking it apart.** `match (x)` and destructuring only name the parts, and the value stays in `x`. `match (move x)` takes it apart, and each part can then be given away.
- **Function values.** A function value that does not escape may use it. One that is stored or returned may not, which is `E0383`. For long use, put the value into a class and let the function value use that object.
- `move` stands behind the visibility and in front of `packed`. Classes and interfaces do not take it.

### 5.5 `interface` and `implements`

xray's interface implementation is **explicit** (unlike Go's structural implementation): a class/struct must list interfaces with `implements`.

<!-- xr-source:grammar 006-5-declarations-grammar-05 -->
```ebnf
InterfaceDecl ::= Visibility? 'interface' Identifier TypeParams?
                  ('extends' NamedType (',' NamedType)*)?
                  '{' InterfaceMember* '}'
InterfaceMember ::= ('suspend'? ThreadModifier? 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? WhereClause?
```
<!-- /xr-source -->

<!-- xr-source:example decl-interface-shape -->
```xray @id=decl-interface-shape @check
interface Shape {
    area() -> f64
    perimeter() -> f64
}

// Interface method return types may be omitted (default ())
interface Greeter {
    greet(name: string)             // same as greet(name: string) -> ()
    log()                           // no parameters, no return value
}

class Circle implements Shape {
    radius: f64
    init(r: f64) { this.radius = r }
    area() -> f64 { return 3.14 * this.radius * this.radius }
    perimeter() -> f64 { return 6.28 * this.radius }
}

// Implement multiple interfaces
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

fn describe(s: Shape) -> string {     // an interface as the type of a parameter
    return "area=${s.area()}"
}

print(describe(Square(2.0)))
```
<!-- /xr-source -->

**Constraints**:

- Interfaces may extend other interfaces (`extends`); generics (`interface Container<T>`) and constraints (`interface Stats<T: Integer>`) are supported.
- Classes/structs use `implements I1, I2, ...` to declare implementation of one or more interfaces (**explicit**; structural implementation is not supported).
- The implementing type **must** provide every interface member (matching name/parameters/return type for methods; matching name/type for properties).
- **Return types in interface method declarations may be omitted** (default `()`).
- Interface methods are `abstract` by default (no body).
- Interface methods may declare `throws(E)`; implementation and override error types must be subsets of the requirement and may be non-throwing. Parameters, modes, receivers, and results retain their existing matching rules.
- Interfaces may declare **property signatures** (`length: i64`, `const id: i64`); the implementing type may provide a field or accessors of the same type. A const property requires reading; an ordinary property requires reading and writing. Implementation read/write access cannot be narrower than the corresponding interface requirement.
- Implementing types may add additional methods (the interface defines the minimum surface).

#### Method Requirement Identity and Static Generic Witnesses

An interface is identified by its canonical module and declaration name; an application additionally includes ordered type arguments. A member belongs to its original interface declaration; expanding inheritance creates no new identity. Type parameters bind by owning declaration and ordinal. Explicit `implements` on the nominal declaration establishes conformance, with at most one declaration per type and interface application; a same-named method alone proves no conformance.

Inheritance must be acyclic, including unused declarations. The same originating member under the same substitution is deduplicated; same-named members from different origins merge for lookup only when their complete contracts are identical, retaining every implementation obligation. Contracts include member kind, receiver, parameter count/modes/types, result type and callable promises. A mismatch rejects as ambiguous, without choosing by inheritance, constraint or import order. Redeclaring an inherited member also requires an exact match. Parameter names do not affect signature equality, but each declaration's manifest binds its own parameter names.

A witness must be a public instance method of the implementing type, exactly matching parameter, result and receiver contracts. Static, private, protected, constructor and cleanup functions cannot serve as witnesses. Apart from error-type subset covariance, no general covariance/contravariance conversion is introduced. An implementation of a `suspend fn` may never suspend, but it must not suspend more than the interface says, nor require that a parameter which the interface declares `suspend fn` never suspends. Merged same-named requirements must bind the same method identity of that type.

Generic constraints conjoin markers and interface applications, with identical duplicates idempotent. A derived interface entails ancestor requirements through explicit type substitution. Definition-site member access must bind a requirement identity and complete signature provided by the constraints; extra methods of a concrete argument cannot supply missing proof, and unused invalid generics reject too. Proof and cache identity must include the parameter environment. An abstract method has no checked implementation body: its `throws` signature alone determines its error type, with omission meaning `Never`. Other capabilities retain their own public contracts or unknown-callable upper bounds when undeclared. Implementations prove these obligations at definition time.

An interface requirement may declare its own type parameters, such as `I<A>.map<U:C<A>>(value:U)->U`. Interface parents and method parameters bind to authentic owners and ordinals in `[interface parent, method own]` order. Own names cannot shadow parents, and conditions may refer to later own parameters. A method where clause constrains only its own parameters. Explicit call arguments fill only the own suffix; the prefix comes from definition-site constraint applications, and the caller proves every condition. Inherited same-named methods compare own arity, complete signatures and alpha-aligned conditions by mutual entailment; duplicate and redundant ancestors are idempotent while all original identities remain. An implementation uses `[nominal parent, method own]`, and its conditions must follow from nominal and original requirement-method premises without using its own conditions to prove itself. Its body still checks against its own declaration. Checked specialization and independent provenance retain the complete nominal-plus-own tuple, even for parameters absent from the physical signature.

Interface method values on constrained receivers, such as `receiver.read` and `receiver.map<i64>`, check the original requirement application and complete conditions before capture. The receiver evaluates once and saves its current value. The first execution family admits zero own parameters or a complete explicit own list; the callable has no defaults and retains the original signature and promises, without borrowing capabilities from a future concrete implementation. An ordinary typed helper and FUNCTION_REF preserve the authentic caller parameters and conditions. The inner requirement call retains parent+own, the outer reference retains the full caller tuple, and both origins are independently reverified. Capture, copy, suspension, result ownership and physical release follow ordinary function-value contracts; no format, dictionary or additional execution path is introduced.

Checked owns constraints, interface applications, requirement identities and explicit implementation maps. Monomorphization selects only proved witnesses, converts them to ordinary calls and rechecks before Lowered; it cannot guess an implementation by looking up the concrete type's member name again. Ordinary instances complete before immutable Program sealing, without runtime generic dictionaries or unresolved-witness fallback. This rule does not remove dynamic dispatch for interface values or overridable class methods. When an overridable class method satisfies a requirement, both a direct call and a call through a method value select the implementation for the actual type of the receiver. A method value keeps the receiver captured at extraction. As for ordinary class calls, checks for suspension, errors, allocation and thread requirements account for every possible override.

New XIR now admits ordinary read-receiver methods, explicit struct/enum implementations, and generic member calls checked at definition time. Checked retains original requirement identities and implementation mappings; witness selection and specialization occur on Checked and are reverified before Lowered. Generic struct/enum implementations depend on their nominal declaration premises; additional method conditions cannot supply missing type premises. Ordinary enum READ/static methods reuse nominal method production and require match before payload extraction; method and builtin member collisions reject at declaration time under §5.6.7. This subset has Windows VM/native validation against independent expectations, without claiming complete declaration-family or safety qualification. Complete explicit own arguments and inline conditions of generic interface methods have the Windows scope qualification above. Own where and value-shape inference have Windows scope qualification; late result completion and explicit method values form the next qualification family. Full bidirectional and contextual function-value inference remain OPEN. Properties, other receivers, unimplemented enum name/toString/variants consumers, and interface values still require separate implementation and verification. Unimplemented surfaces reject explicitly; these language objectives remain unchanged.

<!-- xr-source:example 006-5-declarations-example-032 -->
```xray @check
// interface inheritance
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

#### Implementation Qualification

Interfaces, `implements` and polymorphism obey the contracts above, with complete implementation qualification in §17.

### 5.6 `enum` declaration

xray's `enum` is a **safe tagged aggregate**: each value contains a compiler-assigned declaration-order tag, and only the payload for the active tag may be read. A payload-free enum is just a tagged aggregate whose variants have payload size 0; payload enums are the same model used as a safe sum type.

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

> Variant declarations come first (comma-separated); method declarations follow all variants (no commas, separated by block boundaries — same convention as `class` member methods). See §5.6.7.

An enum type is identified by its declaring module, declaration and ordered type arguments; a local type index or matching ordinal is not sufficient identity. A non-nullable enum requires explicit initialization and never implicitly selects its first variant. A declaration has at least one variant; variant names are unique within the declaration, while payload field names need only be unique within their own variant. Copy and destruction affect only the active payload; escaping values do not extend the execution authority of a Program or Instance.

#### 5.6.1 Simple enums (0-payload enum)

<!-- xr-source:example decl-enum-simple -->
```xray @id=decl-enum-simple @run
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

Enum variants use declaration order for their stable `ordinal` and do not declare a separate backing value. Express protocol numbers, string symbols, and similar external representations with `const`, methods, or explicit conversion functions.

#### 5.6.2 Payload enum

Payload variants use named record fields. Every field has a non-empty name unique within the variant:

<!-- xr-source:example decl-enum-payload -->
```xray @id=decl-enum-payload @check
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

// A recursive enum payload must be indirected through a class node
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

A directly recursive enum payload would have infinite size and is rejected at compile time (`E0352`). Recursive data structures must use explicit indirection, in one of two forms:

- **Class node**: classes are reference types, so the field costs one pointer and `Binary { op: string, left: ExprNode, right: ExprNode }` has a finite layout.
- **Container slot**: `Array<Expr>`, `Map<K, Expr>`, and other containers keep elements in their own storage, so the payload holds only the container handle.

`T?` is not indirection — nullable does not change the by-value layout of the payload, so `Binary { op: string, left: Expr?, right: Expr? }` is rejected by `E0352` as well.

#### 5.6.3 Construction and destructuring

Construction:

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
var e3 = NetEvent.Connected                         // unit variant: no braces
```
<!-- /xr-source -->

<!-- xr-source:example 006-5-declarations-example-035-inferred -->
```xray @pending
enum Option<T> { Some { value: T }, None }

var r1 = Option.Some { value: 42 }                  // the payload gives T=i64
```
<!-- /xr-source -->

Destructuring (match):

<!-- xr-source:example decl-enum-match -->
```xray @id=decl-enum-match @check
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

See §6.3.

#### 5.6.4 Enum value API

Instance properties (act on the enum value):

<!-- xr-source:example decl-enum-properties -->
```xray @id=decl-enum-properties @run
enum Color { Red, Green, Blue }

print(Color.Red.name)        // variant name (string)
print(Color.Red.ordinal)     // declaration-order tag (i64, zero-based)
print(Color.Red.toString())  // "<EnumName>.<VariantName>" format
```
```output
Red
0
Color.Red
```
<!-- /xr-source -->

Enum values provide `name`, `ordinal`, and `toString()`. name returns the active variant declaration name; toString returns only the original enum declaration name and active variant name. Neither appends generic arguments, reads or formats payloads, or invokes payload callbacks. Original type and member permissions still apply; these operations grant no construction authority or implicit Stringable witness, and descriptive queries cannot supply missing generic premises. They do not expose implicit backing-value/reflection APIs such as `value`, `rawValue`, `fromName`, or `fromOrdinal`.

#### 5.6.5 Iteration

A concrete enum containing only payload-free variants can be iterated directly as actual enum values. Every concrete enum can expose declaration metadata through `.variants`:

<!-- xr-source:example decl-enum-iteration -->
```xray @id=decl-enum-iteration @pending
enum Color { Red, Green, Blue }
enum NetEvent {
    Connected,
    Error { code: i64, message: string },
}

for (color in Color) {
    print(color.name)                     // color: Color; Red, Green, Blue
}

for (variant in NetEvent.variants) {
    print(variant.ordinal)                // variant: EnumVariant<NetEvent>
    print(variant.name)
    for (field in variant.payloads) {
        print(field.name)                 // field: EnumPayloadField<NetEvent>
        print(field.type)                 // i64: canonical TypeId for the concrete field type
    }
}
```
<!-- /xr-source -->

The two loop forms deliberately yield different types:

| Expression | Availability | Loop variable | Meaning |
|---|---|---|---|
| `E` | concrete unit-only enum | `E` | actual enum values in declaration order |
| `E.variants` | any concrete enum | `EnumVariant<E>` | read-only variant descriptors in declaration order |
| `variant.payloads` | an `EnumVariant<E>` | `EnumPayloadField<E>` | read-only payload-field descriptors in declaration order |

If `E` contains any payload variant, `for (value in E)` is a compile error and the diagnostic recommends `E.variants`; the compiler never invents payload values. `for (variant in Color.variants)` is also valid for a unit-only enum, but `variant` remains a descriptor, not a `Color` value. A loop does not print by itself; only explicit effects in its body produce output.

The descriptor API is a closed whitelist:

| Type | Properties / operations |
|---|---|
| `EnumVariants<E>` | `length: i64`, checked `[index] -> EnumVariant<E>`, and `for-in` |
| `EnumVariant<E>` | `ordinal: i64`, `name: string`, `payloadCount: i64`, `isUnit: bool`, `payloads: EnumPayloads<E>` |
| `EnumPayloads<E>` | `length: i64`, checked `[index] -> EnumPayloadField<E>`, and `for-in` |
| `EnumPayloadField<E>` | `index: i64`, `name: string`, `type: i64` (canonical TypeId) |

Every payload-field `name` is its source declaration name. Metadata with an empty name, duplicate names within one variant, or mismatched name/type counts is rejected.

Users cannot construct these types, descriptors are not callable, and they do not provide name/ordinal-to-value construction. Out-of-range access fails like other checked indexing. Descriptors have no C ABI and are rejected at FFI boundaries.

This facility is a compiler-recognized static type domain, not an `Iterable` conformance. Direct loops and non-escaping descriptors may use ordinal/index scalars in Lowered without allocating an array or iterator. Description values crossing a union, generic storage, container, closure or cross-coroutine channel must preserve their concrete declaration identity and valid metadata lifetime. Description queries cannot bypass generic constraints, visibility or construction authority. Descriptor references or unused metadata may be eliminated only when query results and lifetime remain unchanged.

Actual unit-only enum values follow the same nominal identity rules as payload enums. An ordinal cannot replace the declaring module, declaration and ordered type arguments. Across calls, storage and suspension, `.name`, `toString()`, equality and string formatting must retain their complete semantics, without extending execution authority for escaped values. The single Lowered pipeline determines physical carriers; reducing a value to an ordinal requires proof that identity is recoverable and metadata lifetime remains safe. The language requires neither a legacy carrier width nor a separate allocation per value.

Generic code must identify a concrete enum layout. `Option<i64>.variants` is valid; `E.variants` on an unconstrained type parameter is not. Aliases, imports, and separate compilation preserve declaration order and concrete type substitution.

#### 5.6.6 Reverse lookup (value to member)

`Enum(value)` and reverse lookup from backing values are not supported by default. Protocol parsing should be written as an explicit function:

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

#### 5.6.7 Enum methods

An enum resolves members separately in its type-access and value-access domains. The value-domain builtin properties `name` and `ordinal`, and builtin method `toString`, cannot be replaced by user instance methods. The type-domain builtin member `variants` cannot be replaced by a variant or a user static method. These identifiers are not globally reserved: subject to the other uniqueness rules, variants and static methods named `name`, `ordinal`, or `toString`, and instance methods named `variants`, are allowed. All user method names within one enum are unique; static and instance methods cannot form a same-name overload. No user method may share a name with a variant. Collisions reject at declaration time, rather than choosing a meaning according to whether a use reads a property, calls a method, or takes a method value. A builtin member name establishes neither interface conformance nor an automatic witness.

Instance and static methods may be defined inside `enum` bodies with the same syntax as `class` methods (no `impl` keyword is introduced). Instance methods are callable on every variant; method bodies typically `match (this)` to dispatch on the variant:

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

Static methods use `static name(...)`. Instance methods have a READ receiver by default, use `ref` to mutate value-semantic components; see §17 for qualification of complete declaration families. Enum methods do not write `fn`:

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

> Note that `Triangle { ... }` is not followed by a comma — the last variant is separated from the method block by whitespace (a trailing comma is allowed but not required).

**Rules**:

- Type-body method forms are `name(...)`, `ref name(...)` and `static name(...)`; enum methods do not write `fn`.
- Inside a method, the static type of `this` is the enum itself (e.g. `Option<T>`); use `match (this)` to extract a variant's payload.
- Static methods have no `this`; call them as `EnumName.method(args...)`.
- `constructor` is **not** supported (variant syntax already serves as the constructor).
- Inheritance is **not** supported (`enum E extends ...` is illegal); for shared behaviour use interface implementation (`enum E implements Iface`) or top-level functions.
- Simple (payload-free) enums may also define methods; inside such methods `this` is the enum value and can be compared directly with `==`:

<!-- xr-source:example decl-enum-equality -->
```xray @id=decl-enum-equality @run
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

- Methods **may not** share a name with a variant.

> This design matches Java enums, Swift enums, and Kotlin sealed classes. Rust's `impl` blocks are **not** introduced in xray—xray defines methods inside the type body uniformly.

### 5.7 `type` aliases

<!-- xr-source:grammar 006-5-declarations-grammar-07 -->
```ebnf
TypeAliasDecl ::= Visibility? 'type' Identifier AliasTypeParams? '=' Type
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
```
<!-- /xr-source -->

<!-- xr-source:example decl-nominal-type-aliases -->
```xray @id=decl-nominal-type-aliases @check
type Outcome = i64 | string                          // union alias
type Mapper = fn(i64) -> i64                           // function-type alias
struct Point { x: f64; y: f64 }
type Position = Point                              // alias of the same nominal type
type Pair<T> = (T, T)                               // generic alias of an unlabeled tuple
```
<!-- /xr-source -->

**Semantics**:
- An alias is **purely a syntactic** substitution; it does not introduce a new nominal type.
- A generic alias substitutes type arguments at the use site; substitution happens at compile time and introduces no runtime representation or AOT branch.
- Generic alias parameters are only a name list; constraints are not supported. Put constraints on the generic declaration that uses the alias.
- An alias of a nominal type preserves its declaration identity. Equal field sets do not make distinct structs equal. An anonymous object shape is not a valid alias RHS.
- `type T = JSON.Value` equals `JSON.Value`; `type O = JSON.Object` equals `Map<string, JSON.Value>`.
- Aliases may be referenced before their declaration but **must not be cyclic**.

See §2.4.7 and [§2.8](#28-type-aliases).

### 5.8 `import` / `export`

See [§11](#11-modules). Syntax highlights:

<!-- xr-source:example 006-5-declarations-example-043 -->
```xray @fragment
// stdlib / third-party packages: bare identifiers; alias auto-derived
import time
import http
import "alice/utils" as utils

// File path or directory path: string, with explicit `as` or alias derived from the trailing segment
import "./modules/mod_a" as a
import "../utils/string_utils" as strings
import "models/user" as user

// Named import: supports quoted paths or bare module names; members may be renamed with `as`
import { readFile, writeFile as write } from io
import { helper } from "./modules/mod_a"

// Exports
export fn publicFn() -> string { return "hi" }
export const VERSION = "1.0"
export { name1, name2 as alias } from "./other"
export * from "./other"
```
<!-- /xr-source -->

**xray does not support** the JavaScript default-import form `import name from "module"`. Use `import "module" as name`, `import module`, or `import { name } from module`.

For full rules, path resolution, and visibility details see [§11 Modules](#11-modules).

### 5.9 Operator declarations

A `struct`, `enum` or `class` may declare comparisons `==` and `<` and arithmetic operators `+`, `-`, `*`, `/`, `%` and unary `-`. Interfaces cannot declare operators. A type may also generate comparisons with `@derive`. Section 3.3.3 defines all six comparison expressions.

<!-- xr-source:grammar 006-5-declarations-grammar-08 -->
```ebnf
OperatorDecl ::= 'operator' ( ('==' | '<') '(' Identifier ':' NamedType ',' Identifier ':' NamedType ')' '->' 'bool'
                             | ('+' | '-' | '*' | '/' | '%') '(' Identifier ':' Type ',' Identifier ':' Type ')' '->' Type
                             | '-' '(' Identifier ':' NamedType ')' '->' Type )
                 WhereClause? Block
```
<!-- /xr-source -->

All parameters are read-only borrows. There is no `this`. The parameters cannot have `ref`, `move`, defaults or variadic markers. An operator has the visibility of its type and takes no modifiers. Its body cannot suspend or throw errors. It can panic.

Declare a binary arithmetic operator on the type of its left operand. When the left operand is a built-in number, declare it on the type of the right operand instead. Declare unary minus on its sole operand type. The parameter for the declaring type must use its matching type arguments. The other parameter may have any type. The operator must return a value, which may have a different type. Overloads of one symbol must differ in their parameter types or arity. Changing only the result type or constraints does not create a distinct overload. See §3.3.1 for selection and compound assignment.

<!-- xr-source:example decl-arithmetic -->
```xray @id=decl-arithmetic @run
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

Both comparison parameters have the declaring type with matching type arguments. The result is `bool`. Each comparison can be declared at most once. Declaring `<` requires `==` on the same type, either written or derived. These two operations determine `!=`, `>`, `<=` and `>=`, which cannot be declared separately. A hand-written `==` must be reflexive, symmetric and transitive. A hand-written `<` must define a strict order in which `a == b` holds exactly when neither value is less than the other. The compiler checks signatures and effects. The author must ensure these properties. The tickets below compare by identifier alone.

<!-- xr-source:example decl-comparison -->
```xray @id=decl-comparison @run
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

A class that declares operators or derives comparisons cannot be `open` or have subclasses, even within its own file. An inheritance conflict points to `extends`. A class with a parent may write its own operators but cannot derive comparisons.

`@derive(Eq)` requires every field to support `==`. `@derive(Eq, Ord)` generates equality and ordering together, comparing fields in declaration order. An enum compares variants by declaration order first, then compares payloads within the same variant. `Ord` requires a derived `Eq`. Direct `bool` and `rune` fields use the order of `sort()`. A tuple field must itself satisfy `Comparable`, so every tuple member must support `<`. A fixed field that fails the requirement produces a diagnostic at the declaration with the field name and type.

`@derive(Eq, Hash)` generates a synchronous instance method `hash() -> i64` for a struct, class or enum. It combines field hashes in declaration order and includes the variant ordinal for an enum. Each contributing field must satisfy `Hashable`. The compiler reports the name, type and location of a fixed field that fails this requirement. It checks conditions on type parameters when the method is used or the type must satisfy `Hashable`. Types with a handwritten `operator ==` must supply their own `hash` so that equivalent values have equal hashes (§9.2).

<!-- xr-source:example decl-derived-order -->
```xray @id=decl-derived-order @run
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

An operator on a generic type can constrain the type parameters with `where`. A derived comparison carries the requirements of the field operations it uses, preserving the order of type arguments through nested types. Callers must prove those conditions when using the corresponding comparison. Using `<` also requires the conditions for `==`. Requirements specific to ordering do not limit uses of `==` alone. See §9.2.
<!-- /xr-spec:en -->
