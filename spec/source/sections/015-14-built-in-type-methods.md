---
id: spec.14_built_in_type_methods
order: 015
---

<!-- xr-spec:cn -->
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
```xray @id=float-fixed-decimals @run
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
```xray @id=string-search-by-regex @run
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
```xray @id=integers-in-bytes @run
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
```xray @id=array-ref-current-binding @run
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
```xray @id=array-push-own-element @run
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
```xray @id=array-push-move @run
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
```xray @id=array-comparison @run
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
```xray @id=json-boundary-and-path @check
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
```xray @id=range-members @run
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
```xray @id=regex-replace-groups @run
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
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 14. Built-in Type Methods

> Implementation reference: `stdlib/types/*.xr` (methods that the runtime provides), `stdlib/prelude/*.xr` (methods written in Xray).
> MCP knowledge uses the API inventory generated from these declarations; it does not maintain its own copy of built-in method signatures.

This section summarizes the methods, signatures, and behavior of each built-in type by topic.

### 14.1 `i64` Methods

| Method | Signature | Description |
|--|--|--|
| `abs()` | `() -> i64` | absolute value |
| `toString()` | `() -> string` | decimal string |
| `toHex()` | `() -> string` | hexadecimal string |
| `max(other)` / `min(other)` | `(i64) -> i64` | binary max/min |
| `checkedAdd(other)` / `checkedSub(other)` / `checkedMul(other)` | `(Self) -> Self?` | returns `null` on overflow |
| `saturatingAdd(other)` / `saturatingSub(other)` / `saturatingMul(other)` | `(Self) -> Self` | clamps overflow to the boundary of the type |
| `wrappingAdd(other)` / `wrappingSub(other)` / `wrappingMul(other)` | `(Self) -> Self` | explicit two's-complement wrap |
| `overflowingAdd(other)` / `overflowingSub(other)` / `overflowingMul(other)` | `(Self) -> (Self, bool)` | the wrapped value, and whether it overflowed |
| `popcount()` | `() -> i64` | number of set bits in the two's-complement representation |
| `leadingZeros()` / `trailingZeros()` | `() -> i64` | leading/trailing zero bit count (`0` yields `64`) |
| `byteswap()` | `() -> Self` | reverses the byte order |
| `rotateLeft(n)` / `rotateRight(n)` | `(i64) -> Self` | bit rotation (`n` taken modulo 64) |

`Self` in the table is the type of the receiver. These methods exist on `i8`..`i64` and `u8`..`u64`, and the argument must have the receiver's type; write `as` first where it does not.

`abs()` follows integer wrap semantics: `(-9223372036854775807 - 1).abs()` returns itself. `toHex()` keeps a sign prefix for negative values, for example `-0x8000000000000000`. Bit-manipulation methods and overflow predicates have the same semantics in VM and AOT builds.

### 14.2 `f64` Methods

| Method | Signature | Description |
|--|--|--|
| `toString()` | `() -> string` | string conversion |
| `toFixed(decimals)` | `(i64) -> string` | text with a fixed number of decimals |

<!-- xr-source:example float-fixed-decimals -->
```xray @id=float-fixed-decimals @run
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

`toFixed(decimals)` writes every digit of the whole part and exactly `decimals` digits after the point, and never uses an exponent. With `0` it writes no point. It rounds the exact value: `1.005` is stored as a little less, so the result is `1.00`. A value halfway between two results goes away from zero, as in `math.round`. Negative numbers and negative zero keep their sign, even in front of zeros: `(-0.001).toFixed(2)` is `-0.00`. NaN and the infinities have the text of `toString()`. `decimals` must be from `0` to `100`; any other value panics with `E0445`.

These methods also exist on `f32`. `toFixed` first converts an `f32` to `f64`, which loses nothing, and then follows the rules above.

Convert between numeric types with `as`. Rounding, square roots, powers and the NaN test belong to the `math` module (see §15.7).

### 14.4 `bool` Methods

| Method | Signature | Description |
|--|--|--|
| `toString()` | `() -> string` | returns `"true"` or `"false"` |

### 14.4.1 `rune` Methods

| Method | Signature | Description |
|--|--|--|
| `toString()` | `() -> string` | return a one-Unicode-scalar string |
| `toUInt32()` | `() -> u32` | return the Unicode scalar code point |
| `isLetter()` | `() -> bool` | whether the scalar belongs to Unicode category `L` |
| `isNumber()` | `() -> bool` | whether the scalar belongs to Unicode category `N` (`Nd`, `Nl`, or `No`) |
| `isAlphanumeric()` | `() -> bool` | whether the scalar belongs to `L` or `N` |
| `isWhitespace()` | `() -> bool` | whether the scalar is whitespace |

These three classification methods use the scalar's Unicode 17.0.0 `General_Category`. For example, `'7'` (`Nd`), `'Ⅰ'` (`Nl`), and `'²'` (`No`) all return `true` for both `isNumber()` and `isAlphanumeric()`. Combining marks and symbols belong to neither `L` nor `N`. These predicates do not change the lexical rules for numeric literals. Neither `Ⅰ` nor `²` can serve as a decimal digit.

`rune` is an independent primitive type and does not inherit integer methods; use `toUInt32()` explicitly when the code point is needed. `toUInt32()` / `i64(c)` return the complete code point without failure, allocation or suspension. `toString()` / `string(c)` produce owned UTF-8; U+0000 preserves one NUL byte with length one.

### 14.5 `string` Methods

The next declaration slice freezes `ref unshift(value: move T)` (takes over one argument of exactly T and returns unit) and `ref reverse() -> Array<T>` (no explicit arguments, an owned result). Freezing does not establish admission or qualification. Both require only the existing copyable/storable Array element capabilities, without Equal, Compare or ToString. Ordinary generic definitions are checked under their declared capabilities; future instances grant no missing authority. The receiver must be a writable logical place whose root/path selectors are evaluated once. unshift reads that binding's current Array after its argument succeeds; completed argument side effects are not rolled back. A negative integer T is an ordinary element, not a length argument.

Both methods prepare a private owned candidate: reverse reverses the element order, while unshift places the input before the original elements. Empty reverse returns an empty Array; unshift on an empty Array creates one element. Element copying stops at class identity. reverse prepares its result ownership before the final single writeback; its result and receiver are independent logical copies after publication. Failure during method preparation/publication, or cancellation before publication, preserves the pre-commit logical value and releases temporary ownership normally. Later statements, whole-function result handoff failures, and cancellation after method publication follow ordinary call semantics without undoing completed method effects. Internal loops introduce no language suspension point or user callback. Candidate construction may choose a different backing capacity and does not promise to preserve the old capacity; public growth/detachment guarantees for capacity/withCapacity/reserve remain subject to their separate declaration-family admission.

| Member | Type / Description |
|--|--|
| `len(s)` | O(1) Unicode scalar count |
| `bytes()` / `copyBytes()` | borrowed `Slice<u8>` / independent `Array<u8>` |
| `runes()` | `Iterator<rune>`; bare `for (r in s)` has the same semantics |
| `string.fromRune(r)` | constructs a string from one Unicode scalar |
| `string.fromUtf8(bytes)` | copies and strictly validates a `Slice<u8>`; invalid UTF-8 throws `Utf8Error.InvalidUtf8` |
| `string.fromUtf8Lossy(bytes)` | copies a `Slice<u8>`, replacing invalid sequences with U+FFFD |
| `contains(by)` | whether a substring or a match is present |
| `count(by)` | number of places, none overlapping another |
| `indexOf(s, start?)` / `lastIndexOf(s)` | return a rune ordinal, or `null` when there is none |
| `slice(start, end?)` | independent rune-ordinal slice; requires `0 <= start <= end <= len(receiver)`, with omitted end using the receiver length; an invalid range panics with E0433 and message `string slice range is invalid` |
| `sliceBytes(start, end)` | slice by byte offset; invalid boundaries throw `StringSliceError.InvalidByteRange` |
| `split(by, limit?)` | the parts between the places of `by`, as an `Array<string>` that keeps leading, trailing and adjacent empty parts |
| `replace(by, with)` / `replaceAll(by, with)` | an owned string with the first / every non-overlapping place replaced; the content is unchanged when there is none |
| `find(by, offset?)` / `findAll(by, limit?)` / `matchWhole(by)` | accept only a `Regex`, see §14.14 |
| `trim()` / `trimStart()` / `trimEnd()` | without the white space at both ends / the start / the end |
| `toLower()` / `toUpper()` | convert case by the Unicode rules, without a locale |
| `padStart(length, padding?)` / `padEnd(length, padding?)` | repeat `padding`, one space by default, at the start / the end up to `length` characters; text that is long enough and an empty `padding` change nothing |
| `reversed()` | the runes in reverse order |
| `translate(table)` | puts in place of each character the string that `table`, a `Map<rune, string>`, has for it; a character that is not in `table` stays as it is |
| `repeat(n)` | repeat; empty when `n <= 0` |
| `startsWith(s)` / `endsWith(s)` | prefix/suffix check |
| `toString()` | return self |

`len(s)` reads the cached Unicode scalar count of validated UTF-8 and returns i64; the empty string has length zero and embedded NUL counts as one scalar. The query itself does not allocate; its argument evaluates exactly once with ordinary evaluation, initialization and retention failures. `==`/`!=` require two strings and compare their full byte lengths and contents, independently of object identity, with no case folding or Unicode normalization. Combining and precomposed sequences can differ. Operands evaluate left to right as value snapshots. These operations grant no string or Lengthable capability to an unconstrained generic definition.

`contains`, `startsWith`, and `endsWith` with a string return bool over complete UTF-8 bytes, without case folding or normalization; NUL does not end matching. Empty patterns match every string; nonempty patterns do not match empty strings. The receiver evaluates once into a value snapshot before the pattern evaluates once; changing the original variable during argument evaluation cannot change the snapshot. Queries allocate nothing, do not mutate or transfer inputs, and introduce no suspension or language exception; operand evaluation and retention can still fail. Generic definitions must have the required capability when checked.

`indexOf(search, start?)` takes a rune ordinal start, defaulting to 0, in the inclusive range `0..len(receiver)`; negative or excessive starts cause a bounds panic without clamping. It returns the first matching rune ordinal at or after start, `null` for no match, and start for an empty pattern. `lastIndexOf(search)` returns the last matching rune ordinal, `null` for no match, and `len(receiver)` for an empty pattern. Matching uses complete UTF-8 bytes without normalization; runes are Unicode scalars, not graphemes. Receiver, pattern and start are evaluated once in that order with value snapshots. The query allocates nothing, does not suspend or change ownership; argument evaluation and retention failures still propagate. Unicode coordinate conversion may scan a prefix; repeated queries have no constant-time guarantee.

The `by` of `contains`, `count`, `split`, `replace` and `replaceAll` is a string or a `Regex`; a string is searched for as it is written. With a `Regex`, the `with` of `replace` and `replaceAll` may also be a `fn(Regex.Match) -> string`, which is called once for each match and returns the text to put there. A string `with` is written as it is and has no special characters. The static type of the argument decides which search runs; an argument whose type is a union must be narrowed with `is` first and otherwise reports `E0352`.

<!-- xr-source:example string-search-by-regex -->
```xray @id=string-search-by-regex @run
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

`limit` is the largest number of parts, and the last part holds the rest of the text; `null` means no limit, and zero or a negative number gives an empty array. An empty `by` is a mistake in the program: `count`, `split`, `replace` and `replaceAll` panic with E0445. Existing parts are put together with `join(separator?)` of `Array<string>`.

String `<`, `<=`, `>` and `>=` compare the complete explicitly sized UTF-8 values in unsigned byte lexicographic order. Embedded NUL participates; after an equal prefix the shorter string is smaller. No locale, normalization or grapheme ordering applies.

Strings do not support integer indexing or the slice operator; use `s.runes().nth(i)`, `s.bytes()[i]`, or `s.slice(start, end)` explicitly. Concatenation uses `+`.

### 14.6 `Array<u8>`

`Array<u8>` is a directly available specialization of `Array`; construction is handled via builtin paths such as `Array<u8>(n)` / `Array<u8>(n, fill)`. Its `toString()` uses the same container formatting as every Array; decode text explicitly with `string.fromUtf8(bytes[:])` or `string.fromUtf8Lossy(bytes[:])`. It has no type declaration of its own; tooling should not treat it as a second, Array-isomorphic API surface.

### 14.6.1 Integers in Bytes

`Array<u8>`, `Slice<u8>` and `MutSlice<u8>` read and write integers of several bytes directly. The name of a method says what it does, the sign (`U` unsigned, `I` signed), the width (16, 32, 64) and the byte order: `LE` starts with the lowest byte, `BE` with the highest. Each action therefore has 12 methods; the table shows `U32BE`.

| Method | Receiver | Description |
|---|---|---|
| `readU32BE(pos: i64) -> u32` | `Array<u8>`, `Slice<u8>`, `MutSlice<u8>` | reads the integer that starts at `pos` |
| `writeU32BE(pos: i64, value: u32)` | `Array<u8>`, `MutSlice<u8>` | overwrites the bytes from `pos` on; the length stays |
| `pushU32BE(value: u32)` | `Array<u8>` | appends the bytes of the integer |

`value` has exactly the type that the name says, without an implicit conversion from another integer: write `length as u16`. `pos` needs no alignment, and a negative one does not count from the end. The whole integer has to fit, which means `0 <= pos` and `pos` plus the number of bytes at most `len`; anything else panics with `E0430`, and a write panics before it changes a byte. Arrays and views of other elements do not have these methods (`E0380`). A single byte is read and written through an index.

<!-- xr-source:example integers-in-bytes -->
```xray @id=integers-in-bytes @run
fn packet(id: u16, body: Array<u8>) -> Array<u8> {
    var out: Array<u8> = []
    out.pushU16BE(id)
    out.pushU32BE(0)                          // the length follows below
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

### 14.7 `Array<T>` Methods

`Array<T>` is a growable value type whose element type is copyable and storable. Assignment, saved parameters, index reads and returns preserve logical copies; shared backing does not permit mutation of other copies. Storage alone does not require comparison, hashing or string conversion; each corresponding method has its own admission contract.

The first owned-array execution subset freezes `len(array: Array<T>) -> i64`, read-only `get(index: i64) -> T`, `ref set(index: i64, value: move T) -> ()`, `ref push(value: move T) -> ()`, array literals and the index expressions in §3.4/§3.11. The set method returns unit; an index assignment gives no value. len itself does not allocate; reads/copies can reach retention limits; construction and mutation can fail for budget, allocation or retention limits. Both set and push can relocate element storage when detaching shared backing.

Read-only get and indexing borrow the Array as §3.0 E2 says until the element is taken; the code of index may neither change nor rebind it (`E0382`). Ref set/push instead bind the root place once. Only after all arguments finish do they establish exclusive access to the binding's current value, check bounds, detach, mutate and write back. If an argument rebinds that root, the operation applies to the new value; set checks its new length. `a.push(a[0])` is valid and independently owns its element result before push. Failure publishes no partial array and preserves the pre-commit logical value; earlier argument effects and rebinding are not rolled back.

An ordinary read parameter cannot be a writable receiver for these ref methods. pop removes an element without consuming the whole Array. Ref in the table is a declaration mode: the dot call remains `a.push(x)`.

<!-- xr-source:example array-ref-current-binding -->
```xray @id=array-ref-current-binding @run
var a: Array<string> = ["old"]
fn replaceForPush() -> string {
    print("arg")
    a = ["new"]
    return "tail"
}
a.push(replaceForPush())
print(a[0], a[1])           // Prints arg, then new tail
```
```output
arg
new tail
```
<!-- /xr-source -->

<!-- xr-source:example array-push-own-element -->
```xray @id=array-push-own-element @run
var a: Array<string> = ["head"]
a.push(a[0])
print(a[0], a[1])           // head head
```
```output
head head
```
<!-- /xr-source -->

A method that puts a value into a container takes it over: `push`, `unshift` and `set`, the key and the value of `Map.set`, `Set.add`, and the three sends of a channel (§10). `xs.push(move row)` hands over the value that `row` has, and `row` cannot be used again until it is assigned (`E0396`). `xs.push(copy row)` stores another value and leaves `row` as it is. A value that was just made, such as a literal or the result of a call, needs no word. A container that exists already without either word is an error; §5.2.4 has the rule.

<!-- xr-source:example array-push-move -->
```xray @id=array-push-move @run
fn collect() -> Array<Array<i64>> {
    var rows: Array<Array<i64>> = []
    var row = [1, 2]
    rows.push(copy row)         // `rows` gets another one
    row.push(3)
    rows.push(move row)         // `rows` gets this one, `row` cannot be used
    row = [4]                   // usable again after an assignment
    rows.push(move row)
    return rows
}

print(collect())
```
```output
[[1, 2], [1, 2, 3], [4]]
```
<!-- /xr-source -->

Every member of the source-derived Array inventory is admitted except iterator, entriesIterator, ptr and mutPtr. With no arguments, `sort()` accepts elements satisfying `Comparable` as well as `bool` and `rune`. It sorts numbers by ascending value, with NaNs last. All NaNs tie and the two signed zeros tie. `false` precedes `true`, strings use lexicographic UTF-8 byte order, and runes use code point order. Tuples and derived types apply these rules member by member. A hand-written order uses `operator <`.

`sort(compareFn)` lets the caller supply an order. `compareFn(a, b)` returns a `bool` that is `true` exactly when `a` should precede `b`. Both sorts are stable under a strict order, retaining input order on ties. Use `<` or `>` in a callback. Using `<=` type-checks but may swap tied elements. With NaNs present, floating-point `<` alone fails to define an order and the result is unspecified. Use `sort()` without a callback in that case.

<!-- xr-source:example array-comparison -->
```xray @id=array-comparison @run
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

toString uses the existing Array container display. Operation identities come from the structured declarations in `stdlib/types/array.xr`; the members written in the language come from `stdlib/prelude/array.xr`, `stdlib/prelude/array_order.xr` and `stdlib/prelude/array_search.xr`. Names serve lookup only. Admission defines the compiler and execution boundary. Full safety, resource and performance qualification still requires batch evidence.

These READ callbacks/queries borrow the receiver from its evaluation until the call returns, and evaluate each explicit argument once in source order; neither an argument nor the callback may change the borrowed Array (`E0382`), so store it in a `const` first to change it while going through it; reduce orders receiver, callback, initial. reduce hands its accumulator to the callback: the first callback parameter is declared `move U`, so editing it in place and returning it copies nothing. A function literal that writes no mode takes this one from its place, and a named function has to declare `move`. map/filter/forEach visit increasing indices and allow the trailing index argument to be omitted where the declaration permits it. find/findIndex/every/some short-circuit using a single-element bool callback. Empty reduce returns initial, empty every is true, empty some/contains is false, and no match produces none for find or -1 for findIndex/indexOf. `contains` and `indexOf` require `T: Equal` at the definition and use the lookup relation in §9.2. This join subset admits string/bool/rune/admitted numeric elements, defaults its separator to the empty string and preserves UTF-8/NUL bytes. ref clear uses existing writable-place and writeback contracts; copied values remain independent. Callbacks keep ordinary indirect-call throw/panic/suspend/cancellation and ownership semantics; future instances cannot supply missing constraints. This paragraph freezes operation contracts; full regression, safety, OOM and physical-release qualification requires actual batch evidence.


The `ref pop() -> T?` and `ref shift() -> T?` declarations are frozen: no explicit, optional, default, variadic or method type arguments; they remove the tail/head element without consuming the receiver. An empty Array returns outer None without publishing an Array write. A nonempty result owns an exact T logical copy wrapped in one Some. Nullable elements are not flattened: removing null from Array<i64?> returns Some(None):i64??, removing 7 returns Some(Some(7)):i64??, and only an empty Array returns None:i64??. This adds neither Some/None source syntax nor Equal/Compare/ToString/NotNullable requirements. Ordinary generic definitions are checked before Checked specialization and revalidation.

The receiver is an already authorized writable logical place. Root/path selectors run once; after path evaluation the current bound Array is read, and completed path effects are not rolled back. Const/read Array value parameters, temporary Arrays, inaccessible and const fields reject. Mutable Array fields reached through read class handles retain existing class identity and field authority. Before the sole publication, nonempty removal prepares the complete owned Nullable result and a private Array candidate: pop retains the first n-1 elements; shift retains the last n-1 in their original order. Copying stops at class or synchronization identity, and results never borrow backing interior addresses. Every fallible method result hold/cell read precedes publication. Preparation/publication failure or prepublication cancellation preserves the logical root, aliases and identities and releases temporary ownership normally. Later parent-expression/function result handoff failure or cancellation does not undo the method effect. Internal loops introduce no language suspension or user callback. The empty path reads no element and publishes no write, but promises neither zero allocation nor exemption from admission, retain or budget failure.

Both declarations have allocation=may_heap, failures=allocation,retain,limit and ownership=owned, without callback effects. Candidates may select another backing capacity; old capacity is not preserved by contract. Public growth/detachment guarantees for capacity/withCapacity/reserve remain separately frozen on that family's admission, as for reverse/unshift. Freezing this contract does not qualify the new operations.

The declaration family is frozen as `ref resize(length: i64, fill: T) -> Array<T>`. Its two required READ arguments evaluate length then fill once each; there are no defaults, optional/variadic arguments or method type parameters. Length is exactly i64 and fill exactly T. Only existing copy/store capabilities are required, without Equal/Compare/ToString/NotNullable additions; ordinary generic definitions are checked before Checked specialization and revalidation. The receiver is an authorized writable logical place. Selectors run once, and the current bound Array is read after both arguments succeed; completed effects are not rolled back. Const/read Array value parameters, temporaries and unauthorized fields reject, while mutable fields reached through read class handles retain existing authority.

For n>=0, the first min(oldLength,n) elements are preserved and growth uses logical copies of fill, producing length n. The owned return and published receiver are independent logical copies; old aliases retain their old value, copying stops at class/synchronization identity, and Nullable layers remain intact. Zero returns an owned empty Array; equal length promises neither zero allocation nor unchanged backing. Negative n rejects after both arguments with the existing NUMERIC_RANGE/E0422 panic and no publication. Unrepresentable sizes and finite resource exhaustion use existing LIMIT/budget failures. Candidates may reselect capacity; capacity/withCapacity/reserve observation guarantees remain separately frozen.

The complete candidate, result cell read and every fallible hold precede one PLACE_WRITE. Preparation/publication failure or precommit cancellation preserves the current root, aliases and identities and drops temporary owners. Later parent-expression/result handoff failure or cancellation does not roll back the method effect. Internal loops introduce no user callback, language suspension or suspended loan; driver quantum cancellation observes the actual commit point. Qualification is allocation:may_heap, failures:allocation,retain,limit, ownership:owned. Resize is admitted: see the current same-source admission inventory retains independent VM/native/both mixed outputs, all admitted element categories, actual failure ordinals, resource axes, escaped results and physical release of both domains.

The capacity declaration family freezes the READ property `capacity: i64`, `static withCapacity(capacity: i64) -> Array<T>` and `ref reserve(capacity: i64) -> Array<T>`. The constructor and reserve each take one required exact-i64 READ argument, without optional/default/variadic arguments or method type parameters. T needs only existing Array copy/store capabilities, without Default, Equal, Compare, ToString or Sendable additions. Check ordinary generic definitions before Checked specialization and revalidation. Only the actual governed Array identity receives these builtin operations; lexical shadows, same-named user declarations and descriptive queries grant no extra construction, visibility or write authority.

capacity itself reads an authenticated Array header without allocation and returns a capacity satisfying `0<=len<=capacity<=INT64_MAX`; receiver evaluation, place resolution and required retention propagate ordinary failures and consume finite work. Const/read and temporary Arrays permit this query. After evaluating its argument once, withCapacity(n) constructs an owned empty Array with len=0 and capacity>=n, without constructing any T or default elements. reserve(n) uses an absolute total-capacity lower bound, not an additional count: resolve the logical root/path once, evaluate n once, then read the Array currently bound after the argument. Prepare a complete owned candidate and return owner with unchanged length/elements/order and capacity>=max(oldCapacity,n), followed by one authorized PLACE_WRITE. Even n<=oldCapacity promises neither zero allocation/retention nor unchanged physical backing. Const/read value receivers, temporaries and unauthorized fields cannot reserve.

Ordinary Array copies preserve capacity and logical contents at copy time. The reserve return and published receiver are independent logical copies, and old aliases keep their capacity/contents. COW detachment for ordinary set/push, cross-domain values and nested paths must not reduce the prior capacity; growth keeps len<=capacity. Existing candidate-capacity rules for reverse/unshift/pop/shift/resize/clear/entries/fill/concat are not changed into capacity-preservation promises. Copying still stops at class/synchronization identity; Nullable layers, nested values and NUL bytes remain intact. Spare capacity is not initialized elements: never traverse, retain or destroy unused slots. Admitted zero-sized T still has finite i64 logical capacity, without usize-maximum behavior or new ordinary-generic Unit/resource admission.

Negative constructor/reserve n rejects after argument evaluation with existing NUMERIC_RANGE/E0422. Unrepresentable sizes and finite live/requested/work exhaustion use existing LIMIT/budget failures without clamping or overflowing arithmetic. Precharge every actual heap request, including full realloc replacement bytes; OOM retains cumulative fees and retry does not refill them. Preparation/publication failure or precommit cancellation preserves the current root/aliases/element identities and drops temporary owners. Completed argument effects or later parent-expression failure do not roll back a published effect. There is no internal user callback, new language suspension or suspended loan; actual quantum cancellation and fees remain. The capacity kernel has allocation:no_heap, failures:limit and ownership:owned; constructor/reserve have allocation:may_heap, failures:allocation,retain,limit and ownership:owned, without exact-capacity, backing-address or complexity promises. All three members have structured operation admission; full fault, safety and performance qualification still requires actual batch evidence.

The READ declaration family `concat(...arrays: Array<T>) -> Array<T>` has one possibly empty trailing variadic parameter, no optional/default parameters or method type arguments, and exact Array<T> READ arguments. Evaluate the receiver once, then each explicit argument once from left to right. All of them stay borrowed until the call returns, as §3.0 E2 says, so a later argument may not change an earlier one (`E0382`). Only after all arguments succeed, construct the result from the receiver's elements followed by each argument's elements in order. Zero arguments returns an independently owned logical copy. Const/read and temporary receivers are allowed. Existing Array copy/store capabilities suffice; no Equal, Compare, ToString, Sendable or reflection/construction authority is added. Check ordinary generic definitions before Checked specialization and revalidation.

concat neither consumes nor writes its inputs and emits no PLACE_WRITE. Publish only a completely constructed, retained result. Inputs and result can be modified independently; nested values, Nullable layers and exact String bytes including NUL are preserved, with copying stopping at class/synchronization identity. Earlier receiver, argument or retain failures take priority; completed argument effects are not rolled back. Result preparation failure or cancellation releases temporary owners without publishing a partial result. The operation has no internal user callback, new language suspension or cross-suspension loan; argument effects use the ordinary pipeline. Existing finite-size and resource limits apply without an overflowing total-length sum. Its qualifications are allocation:may_heap, failures:allocation,retain,limit and ownership:owned, without capacity, address, zero-allocation or complexity promises. Complete Source/VM/native/mixed, fault, resource-axis, cancellation, escape and physical-release qualification remains outstanding.

The next READ declaration family is frozen as `entries() -> Array<(i64, T)>`, with no explicit, optional, default, variadic or method type parameters. The receiver expression evaluates once into an owned logical Array snapshot A. The independently owned result has the same length L and contains [(0,A[0]),...,(L-1,A[L-1])] in increasing i64 index order; empty input returns an owned empty Array. Every T field is an ordinary owned logical copy, preserving inline values and Nullable layers and stopping at class/synchronization identity. The operation neither consumes nor writes the receiver and has no PLACE_WRITE. Replacing result elements does not change the source Array or old aliases, while mutations of shared identity objects remain observable. Only existing Array copy/store capabilities are required; it neither requires Equal/Compare/ToString/Sendable nor grants reflection/construction authority. Ordinary definitions are checked before Checked specialization and revalidation. Const/read parameters and temporary Arrays are valid READ receivers.

Qualification is allocation=may_heap, failures=allocation,retain,limit and ownership=owned. There is no user callback, new language suspension or suspended loan; existing receiver-expression effects are unchanged. Prepare the complete result before handoff. Copy/retain/budget failure or cancellation drops unfinished Tuple/element/Array owners without publishing a partial result or modifying the source. Completed receiver effects are not rolled back. Empty input promises neither zero allocation/retention nor preserved capacity or backing addresses. Escaped results retain their ordinary owners until the final drop. Entries is implemented and admitted: see the current same-source admission inventory. iterator()/entriesIterator(), user iterators and generators require separate contracts and qualification; this materialized Array does not supply those protocols.

| Member | Type / Description |
|--|--|
| `len(arr)` | global `i64` query |
| `capacity` / `arr[i]` / `arr[i] = v` | read-only capacity/index query and writable-place assignment; get is read-only and set is ref |
| `ref push(x)` / `ref pop()` | tail insert/remove |
| `ref shift()` / `ref unshift(x)` | head insert/remove |
| `concat(...arrays)` | read-only receiver; produces a concatenated result |
| `indexOf(x)` / `contains(x)` | read-only query |
| `join(sep?)` | read-only receiver; concatenates into a string |
| `ref swap(i, j)` | exchanges two elements |
| `ref reverse()` / `ref sort(cmp?)` | changes the receiver's ordering; `sort` is stable |
| `map(fn)` / `filter(fn)` / `reduce(fn, init)` | read borrow; map/filter callbacks may take an index; reduce uses `fn(move U, T) -> U` |
| `forEach(fn)` / `find(fn)` / `findIndex(fn)` / `every(fn)` / `some(fn)` | read borrow; forEach may take an index; the others short-circuit with `fn(T)->bool` |
| `ref fill(v, start?, end?)` / `ref clear()` | fill or clear |
| `ref reserve(capacity)` / `ref resize(length, fill)` | capacity and length management |
| `ptr()` / `mutPtr()` | returned-borrow contracts remain to be frozen; mutPtr cannot grant writable access through an ordinary read receiver |
| `toString()` | read-only receiver; container representation |
| `entries()` | READ snapshot, independently owned Array<(i64,T)>; admitted |
| `iterator()` / `entriesIterator()` | READ receiver; result types, ownership and iteration protocols freeze separately before admission |

Array for-in evaluates its collection expression once and owns a logical value snapshot. Element replacement, append, or rebinding of the source does not change that sequence; element access produces an owned value copy. Copying stops at class identity, so changes to a referenced object remain observable through references to the same identity. Each iteration binding is immutable, an empty array runs the body zero times, and continue cleans up the iteration before advancing once. Suspension retains the snapshot and index; cancellation releases their ownership. A generic `Array<T>` can be traversed using its shape known at the definition; arbitrary `T` does not gain iteration authority because one instance happens to be an Array. Iterator methods, other collections, and borrowed views require their own admission checks.

Array has no `slice()` / `splice()` / `flat()` / `copyWithin()` methods. `arr[start:end]` produces a borrowed `Slice<T>` whose target type must be explicit and whose lifetime follows the borrow rules in §2.4.2; use `copy arr[start:end]` for independent data.

`Array.swap(i, j)` exchanges two actual elements of one array, checking both indices before exchange. An index out of range ends the program with E0430 while the array is unchanged. It avoids constructing two potentially overlapping `ref` arguments.

### 14.8 `Map<K, V>` Methods

| Member | Type / Description |
|--|--|
| `len(m)` | global `i64` query |
| `m[k]` / `m[k] = v` | indexed read/write |
| `get(k)` / `set(k, v)` | `get` returns `null` when absent; `set` writes |
| `containsKey(k)` / `containsValue(v)` / `delete(k)` / `clear()` | query and remove |
| `keys()` / `values()` / `entries()` | keys, values, key/value pairs |
| `forEach(fn)` | insertion-order traversal with exact `fn(K,V)->()` |
| `iterator()` / `entriesIterator()` | iteration protocol |

**Map literal**: `{"k1": v1, "k2": v2}`; empty `{}` needs an expected type. Keys are expressions. See §3.10 for duplicate explicit keys and spread.

`m[k]` requires the key to exist; a missing key raises runtime error `E0431`. Use `m.get(k)` for optional lookup.

`containsValue(value)` is a READ query: evaluate the receiver, then value, once each and check value against exact V. This method alone requires definition-site V: Equal; other Map operations acquire no such condition. It uses the lookup relation of §9.2, including recursive comparison of composite values. NaNs match each other, as do signed zeros. An empty Map does not bypass the type condition. The bool query consumes neither input; allocation, retention and finite-resource failures preserve inputs and publish no result.

`forEach(callback)` is a READ operation returning `()`. Borrow the receiver from its evaluation until the call returns, and evaluate callback once; the callback may not change this Map (`E0382`), including for an empty Map, which invokes it zero times. The callback must take exactly two READ parameters K and V and return Unit, without an extra index or omitted parameters; V acquires no Equal/Compare/Sendable requirement. Copy the parameters for each entry immediately before its ordinary indirect call in insertion order, without copying all entries in advance. Class and synchronized identities retain ordinary shared identity semantics. Parameter-copy failure, throw, panic, suspension and cancellation follow the ordinary Call pipeline. Completed argument and callback effects remain, and later entries do not execute. Definition-site Hashable and ordinary call-effect obligations remain.

`keys()`, `values()` and `entries()` are zero-argument READ queries returning independently owned `Array<K>`, `Array<V>` and `Array<(K,V)>` snapshots in insertion order. Updating an existing key preserves its position; deleting and reinserting a key places it last. The receiver evaluates once, and an empty Map returns an owned empty Array. Mutating the result or its COW copy does not modify the Map, and later Map mutations do not change an existing result. Elements and tuple fields use ordinary owned logical copies, stopping at class/synchronization identity; mutations of shared identity objects remain observable. Results may outlive their source container, Instance and Program. Queries do not consume the receiver, require REF, or add Equal/Compare/Sendable constraints to V. Allocation, retention and finite-resource failures publish no partial result.

The key position of a subscript is typed and checked against `K`, symmetrically with the value position against `V`: `m[1]` on a `Map<f64, V>` is the f64 key `1.0`, not an i64 key stored in a f64 map. Key matching uses the key equivalence relation from §9.2, not `==`.

### 14.9 `Set<T>` Methods

| Member | Type / Description |
|--|--|
| `len(set)` | global `i64` query |
| `add(x)` / `contains(x)` / `delete(x)` | insert, query, remove |
| `clear()` | empty the set |
| `values()` | returns `Array<T>` |
| `toArray()` | independently owned `Array<T>` |
| `union(other)` / `intersection(other)` | union/intersection returning `Set<T>` |
| `difference(other)` / `symmetricDifference(other)` | difference/symmetric difference returning `Set<T>` |
| `isSubset(other)` / `isSuperset(other)` | inclusive subset/superset relation returning `bool` |
| `forEach(fn)` | insertion-order traversal with exact `fn(T)->()` |
| `iterator()` | iteration protocol |

**Set construction**: `Set([1, 2, 3])`. Use `Set<T>()` for an empty set, or `Set()` with an expected type.

`values()` returns `Array<T>` under the same zero-argument READ and owned-snapshot rules, preserving first insertion order. Adding an existing element preserves its position; deleting and adding it again places it last.

`forEach(callback)` follows the Map READ borrow, single callback evaluation and ordinary failure/suspension rules, invoking exact `fn(T)->()` in insertion order. No index or omitted parameter is accepted. Each item is an ordinary owned copy prepared immediately before its call; an empty Set invokes no callback. Definition-site T:Hashable remains, without an added Equal/Compare/Sendable condition.

`toArray()` uses the same owned-snapshot rules as `values()`. The four algebra operations and two relations use a non-consuming READ receiver and an ordinary `other: Set<T>` argument with exactly the same T, under the key equivalence relation of §9.2. Evaluate the receiver once, followed by other once. Union preserves left order then appends right-only elements. Intersection and difference preserve the order of qualifying left elements. Symmetric difference preserves left-only order followed by right-only order. Results are independently owned Sets: later mutations of either input, an old alias or a returned result do not rewrite the others. The empty Set is a subset of every same-typed Set, and both relations include equality. Failure preserves the inputs and publishes no partial result. These operations neither consume nor require REF and add no Equal/Compare/Sendable constraints beyond T's existing Hashable obligation.

### 14.10 `Sender<T>` and `Receiver<T>` methods

See §10.5 for the complete operation table and the timeout, disconnection and explicit closure rules. Senders provide `send`, `trySend` and `sendTimeout`. Receivers provide `recv`, `recvOr`, `tryRecv` and `recvTimeout`. Both provide idempotent `close()`, advisory `isClosed()` and a `capacity` property.

A `Receiver<i64?>` distinguishes a received `Recv.Value { value: null }` from `Recv.Closed`.

### 14.11 `JSON` Namespace

`JSON` is a prelude namespace, not a value type that variables can use, and it needs no `import json`. Use `JSON.Value` for schema-less JSON and `JSON.Object` when the dynamic value is known to be an object. `JSON.Object` is a pure alias for `Map<string, JSON.Value>`, so enumeration, dynamic subscripts, field insertion/removal, and `len` use the Map API in §14.8 directly.

`JSON.Value` is the recursive boundary domain `null | bool | i64 | f64 | string | Array<JSON.Value> | JSON.Object`. It has no magic dot access, subscript, iteration, or `len`: commit to a schema with typed decode, explicitly unwrap it with `asObject` / `asArray`, or use the path API for arbitrary depth.

| Static function | Description |
|--|--|
| `JSON.parse<T: JSON.Decodable>(text, unknown?, maxDepth?)` | constructs a typed value directly and throws `JSON.ParseError` on failure. Unknown fields default to `Reject`, with explicit `JSON.UnknownFields.Ignore` available. A repeated member name throws `DuplicateField` in an object that is read, and is not looked for in a value that is ignored. Constructors and field defaults run only after the whole text is valid; the fields that the object has are read first, then the defaults are taken in declaration order |
| `JSON.parseObject(text, maxDepth?)` / `JSON.parseValue(text, maxDepth?)` | constructs an object root or any JSON root, respectively, and throws `JSON.ParseError` on failure |
| `JSON.parseWithRest<T>(text, nestedUnknownFields?, maxDepth?)` | constructs known fields as `value: T`, keeps unknown top-level fields in `rest: JSON.Object`, and throws `JSON.ParseError` on failure |
| `JSON.decode<T>(value, unknown?)` / `JSON.decodeObject<T>(object, unknown?)` | attempts to construct `T` from an existing schema-less value; failure returns `null` |
| `JSON.value<T>(value)` | explicitly materializes an encodable composite value as `JSON.Value` |
| `JSON.stringify<T: JSON.Encodable>(value, indent?)` | serializes an encodable value with an optional non-null `i64` indent. A finite float has the text of `string(value)`, such as `10.0` or `1e+16`. A non-finite number at any depth throws `JSON.EncodeError.NonFiniteNumber` |
| `JSON.isValid(text)` | checks the strict syntax of a complete JSON document |
| `JSON.kindOf(value)` / `JSON.isNull/isBool/isInt/isFloat/isString/isArray/isObject(value)` | inspects the active JSON arm |
| `JSON.asObject(value)` / `JSON.asArray(value)` | returns a nullable view sharing the underlying object/array storage, without copying |
| `JSON.get<T>(root, path)` / `JSON.require<T>(root, path)` | Reads and decodes at a `JSON.Path`. `get` returns `null` on failure. `require` throws `JSON.PathError.NotFound` when the path cannot reach a node and `JSON.PathError.TypeMismatch` when the node exists but cannot decode as `T`. |
| `JSON.containsPath(root, path)` | tests whether the complete path exists |
| `JSON.set(root, path, value, createParents?)` / `JSON.remove(root, path)` | Edits a path of `root` in place. `root` is a `var` of type `JSON.Value` or `JSON.Object`, or a field or element of one, and the argument is written without `ref`. A missing parent, an index out of bounds in `set` and an empty path throw `JSON.PathError.NotFound`. A node on the path that is not the object or array its segment needs throws `JSON.PathError.TypeMismatch`. When the final key is missing or the final array index is out of bounds, `remove` returns `false`. |
| `JSON.merge(parts)` | recombines the typed and top-level rest parts of `JSON.WithRest<T>` as a `JSON.Object` |

The four functions that read a text let at most `maxDepth` arrays and objects nest, 128 by default; a scalar is not a level. They stop at the first `[` or `{` beyond that and throw `JSON.ParseError.MaxDepthExceeded`; only a mistake in the grammar before it is reported first. Reading a `JSON.Value` does not depend on the stack, so `maxDepth` may be any number. A target type that contains itself is read with recursion for each level, and a very large `maxDepth` then needs enough stack. `JSON.isValid` looks at the grammar only and has no limit.

Explicit `i64` decoding accepts integer tokens. A valid number with a decimal point or exponent throws `JSON.ParseError.TypeMismatch`. Explicit `f64` decoding rounds any valid JSON number to the nearest binary64 value with ties to even and preserves the sign of an underflow to zero. A number outside the target range throws `JSON.ParseError.OutOfRange`.

`JSON.decode`, `JSON.decodeObject`, `JSON.get` and `JSON.require` read a value instead of a text. Reading one as `f64` or `f32` accepts an integer that the type represents exactly, such as `17` or `9007199254740992` as `f64`. Another integer, such as `9007199254740993`, does not match the type. A float is never read as an integer. The same holds inside arrays, maps and fields. An `as` cast still asks which kind the value is.

`JSON.Path` is `Array<string | i64>`: a string segment is one complete object key, and an i64 segment is an array index. `["user", "profile", "name"]` addresses nested fields; `"user.profile"` is only one key containing dots. A dynamic object key can also use the Map subscript and methods on `JSON.Object` directly.

<!-- xr-source:example json-boundary-and-path -->
```xray @id=json-boundary-and-path @check
struct Request { action: string; userId: i64 }
var body = "{\"action\":\"create\",\"userId\":7}"

var request = try! JSON.parse<Request>(body)       // unknown fields reject by default
var payload = try! JSON.parseObject(body)          // JSON.Object, therefore a Map
payload["traceId"] = "req-42"               // scalar widening is implicit

var path: JSON.Path = ["user", "profile", "name"]
var name = JSON.get<string>(payload, path)
try! JSON.set(payload, path, "Ada", true)
```
<!-- /xr-source -->

JSON scalars (`null`, `bool`, `i64`, `f64`, and `string`) widen implicitly with an explicit `JSON.Value` target. Structs, arrays and other composites still require explicit `JSON.value(...)` encoding. `{"name": "alice"}` is a Map literal; under `JSON.Object`, keys are strings and values use existing scalar widening into JSON.Value. Fixed-field typed decoding targets are structs.

### 14.12 `Range<T>`

`a..b` is the half-open interval `[a, b)`, while `a..=b` is the inclusive interval `[a, b]`. Both forms work in expressions, `for-in`, and range patterns in `match`. `T` is one of the eight fixed-width integers; §3.9 says how the ends decide it.

`Range<T>(start: T, end: T, inclusive: bool)` also constructs a range. All three arguments are required; there are no defaults or step argument. `false` selects a half-open interval and `true` an inclusive interval; the step is always 1. `start` and `end` are public and read-only. A start greater than the endpoint still produces an empty range.

| Member | Description |
|--|--|
| `start` / `end` | The start and the declared endpoint |
| `contains(x)` | Tests membership using the range's half-open or inclusive semantics |
| `toArray()` | Produces an independent `Array<T>` in iteration order |
| `toString()` | Returns an `a..b` or `a..=b` string |
| `iterator()` | iteration protocol; yields the same elements as `toArray()`, lazily |
| `count()` / `len(range)` | Returns the number of elements in the range |

The count is an `i64`. If the mathematical number of elements exceeds the `i64` maximum, it saturates at `MAX_I64` (`9223372036854775807`) without integer wraparound.

<!-- xr-source:example range-members -->
```xray @id=range-members @run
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

The `datetime` module provides factory functions through `import datetime`: `now`, `utc`, `create`, `createUTC`, `fromTimestamp`, `fromTimestampMs`, `parse`, and `offset`. `DateTime` is not a prelude type; import it explicitly with `import { DateTime } from datetime` when the name is used as a type.

| Member | Type / Description |
|--|--|
| `year` / `month` / `day` | date-component properties |
| `hour` / `minute` / `second` / `millisecond` | time-component properties |
| `weekday` / `yearday` / `timestamp` | derived properties |
| `toString()` / `format(pattern?)` / `toISOString()` | formatting |
| `add(amount, unit)` / `diff(other, unit?)` | date arithmetic |
| `toUTC()` / `toLocal()` | timezone conversion |
| `isBefore(other)` / `isAfter(other)` / `a == b` | Compare timestamps and milliseconds |
| `isLeapYear()` / `daysInMonth()` | calendar queries |

### 14.14 `Regex`

A `Regex` is a compiled pattern and needs no import. A pattern in the source is a literal, `re"..."` (§1.6.7), which the compiler checks; a pattern that is known only at runtime is made with `Regex(pattern, flags?)`, which throws `RegexError` for a wrong pattern or flag. A `Regex` never changes, so tasks may share it; `pattern` and `flags` hold the text it was made from. `Regex.escape(text)` returns a pattern that matches only `text` itself. The flags are letters: `i` ignores case, `m` lets `^` and `$` match at every line, `s` lets a dot match a newline, and `U` swaps the meaning of a quantifier with and without `?`.

Matching is done by members of string, whose receiver is the searched text:

| Method | Description |
|--|--|
| `text.contains(by)` | whether there is a match |
| `text.count(by)` | number of matches |
| `text.find(by, offset?)` | first match at or after the byte position `offset`, a `Regex.Match?` |
| `text.matchWhole(by)` | match that covers the whole text, a `Regex.Match?` |
| `text.findAll(by, limit?)` | all matches from left to right, none overlapping another, an `Array<Regex.Match>` |
| `text.replace(by, with)` / `text.replaceAll(by, with)` | replace the first match / every match |
| `text.split(by, limit?)` | the parts between the matches; an empty match does not split |

`limit` is the largest number of results, and `null` means no limit. A replacement that needs the groups is a function:

<!-- xr-source:example regex-replace-groups -->
```xray @id=regex-replace-groups @run
const day = re"(\d+)-(\d+)"
print("12-25".replace(day, (m) => m.group(2)! + "/" + m.group(1)!))  // 25/12
```
```output
25/12
```
<!-- /xr-source -->

A `Regex.Match` has the fields `start` and `end`, byte positions in the searched text; `text()` returns the matched text, `group(index)` the text of a group, or `null` for a group that took no part or that the pattern does not have, and `groupCount()` the number of groups.

`RegexError.Pattern` has the fields `message` and `position`, the byte position of the mistake in the pattern; the field `flag` of `RegexError.Flag` is the flag that is not known.

The leftmost match wins. Among matches with the same start, the first alternative as written that succeeds wins, so `a|ab` matches `a` in `"ab"`.

### 14.15 Building Strings

In a loop, use `result += part` to append one part at a time. Each append updates only the target variable and preserves earlier copies of the string. For an existing `Array<string>`, use `parts.join("")` to concatenate the parts or `parts.join(separator)` to insert a separator between adjacent parts.

`StringBuilder` is an ordinary identifier. A user-defined class with that name follows the usual rules for construction and formatting. Without a visible declaration, `StringBuilder()` produces an unresolved name error.

### 14.17 `Task<T, E>` and Enum Values

`Task<T, E>` provides three `ref` methods, which require a mutable Task binding: `cancel()` requests cancellation idempotently; `poll()` returns `TaskResult<T, E>?`; `awaitResult()` returns `TaskResult<T, E>`. `poll()` only reads an authenticated terminal snapshot and does not schedule or execute the child; it returns `null` while unfinished. `awaitResult()` may suspend for a terminal outcome and reports the child's business error as a value without rethrowing E. Cancellation of the waiter itself, engine or protocol failures, and fatal outcomes retain their independent channels.

The three terminal outcomes of `TaskResult<T, E>` are `Success(T)`, `Error(E)`, and `Cancelled`; parentheses denote payload types. Logical type arguments T and E retain their actual declaration bounds. The Error variant uses the canonical `Error` execution carrier; erasure does not widen E, `Never` cannot construct that variant, and an error union gains no ordinary value layout.

`await task` returns T on success and propagates the declared `E`; when the awaited task ends `Cancelled`, the waiter itself enters cancellation unwinding (§10.3); panic keeps its independent channel. A Task retains its complete owned terminal outcome and repeated observations obtain independent logical snapshots, with value copies stopping at class and synchronization identities. There is no `await (move task)` form or reference-count-selected single take. Enum values provide the cold-path `name`, `ordinal`, and `toString()` surface.

### 14.18 Thread and Synchronization Handles

`Thread<T>` is a prelude handle type with the `done` field and the `join()` method. After importing `sys`, start an OS thread with `sys.Thread.spawn(body)`; as with `go`, the body is a function value with no parameters or a direct call, and it captures only what a task may. The body runs on a thread of its own to its end: it may neither suspend nor throw, and like a task it inherits the `ContextKey` bindings in force where it is spawned. `join()` blocks without suspending, so a `defer` or code that must not suspend may join; it returns a copy of the body's result and may be called again. A panic in the body ends the whole process (§8.2.1), so `join()` does not return. A Thread is not awaited and is never detached: the end of the program waits for every thread. Import `CountdownLatch`, `EventCount` and `Semaphore` from `sync`; import `Logger` from `log`; and import connection and listener types from `net`.

### 14.19 `Atomic<T>` Methods

`Atomic<T>` wraps `i64`, `f64`, or `bool` with lock-free atomic operations. Name the handle with `const`; audited atomic methods provide synchronized interior mutation.

| Method | Signature | Description |
|--|--|--|
| `load(ord?)` | `(Ordering?) -> T` | Atomically read the current value |
| `store(val, ord?)` | `(T, Ordering?) -> ()` | Atomic write |
| `add(val, ord?)` | `(T, Ordering?) -> ()` | Atomic add |
| `sub(val, ord?)` | `(T, Ordering?) -> ()` | Atomic subtract |
| `fetchAdd(val, ord?)` | `(T, Ordering?) -> T` | Atomic add, returning old value |
| `fetchSub(val, ord?)` | `(T, Ordering?) -> T` | Atomic subtract, returning old value |
| `swap(val, ord?)` | `(T, Ordering?) -> T` | Atomic swap, returns old value |
| `compareExchange(expected, desired, ord?)` | `(T, T, Ordering?) -> (T, bool)` | CAS, returns `(old_value, success)` |
| `toggle(ord?)` | `(Ordering?) -> bool` | Atomic negate (bool only), returns old value |
| `toString()` | `() -> string` | Returns string representation of current value |

The `ord?` parameter accepts an `Ordering` enum; defaults to `Ordering.SeqCst`. See §10.9.

The complete constraints and operation admission follow §9.2/§10.9: the type requires `T: AtomicValue`; each of the four numeric methods requires method `where T: AtomicNumber`, while toggle requires `where T: AtomicBoolean`. Other methods keep the full AtomicValue domain. load/store reject invalid orders. compareExchange returns an owned real Tuple with all result resources prepared before its side effect. f64 bits/CAS and software RMW, i64 wrapping and the single-snapshot toString follow §10.9. The unconstrained declaration currently in `stdlib/types/atomic.xr` and the fixed i64 instructions still await an atomic complete-family migration; they do not establish implementation of this frozen contract.
<!-- /xr-spec:en -->
