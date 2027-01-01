# 已接受目标规则：Task338：递归 JSON.Value 与类型化编解码

> 2026-11-16 从任务文档迁入统一规范源。此处维护已接受的目标定义；原任务只维护实施、依赖、理由与验收记录。
> 迁入不表示实现完成。下面保留的示例是目标验收材料，不能据此声称当前编译器、VM 或 AOT 已支持。历史修订和已明确被取代的规则保持历史身份；不能将旧版本重新激活。
> 实施任务：[338-recursive-json-value-and-typed-codec-cn](../../../../xray-docs/tasks/done/338-recursive-json-value-and-typed-codec-cn.md)。

## 2. 已定公开模型与不变量

- `JSON` 是无需 import 的 prelude 命名空间，不是值类型；`JSON.Value` 精确覆盖 `null | bool | i64 | f64 | string | Array<JSON.Value> | JSON.Object`，保留 arm 区别与有限递归数据。不是任意值擦除／`any`。
- `JSON.Object` 与 `Map<string, JSON.Value>` 是真实类型别名，不能变成外观相似的自定义对象、Class 或第二种动态字典。已有 Map 的键、顺序、READ／ref／move及复制、别名规则仍适用。
- 目标明确时 JSON 标量隐式 widening；typed 复合值必须显式 `JSON.value(...)`，裸结构对象不因上下文变成动态 object。没有 JSON.Value 的 dot、下标、遍历或 len 魔法；使用 typed decode、显式 asObject／asArray 或 path API。
- `asArray`／`asObject` 返回共享底层存储、无深拷贝的可空 array／object 视图，已定，不重新询问。这里的“视图”不能偷换为 `Slice` 借用或新增可逃逸裸指针；其拥有式寿命、变异及派生 alias 仍须同时满足既定容器和借用合同，不能按 RC 数目决定可观察语义。
- `JSON.Value?` 是独立外层 Optional：缺席与 `Some(JSON null)` 不同；`Map.get`、路径缺失与显式 null 不能折成同一载荷。失败报告仍按具体 API 的合同，不以 null 通吃语法、类型、OOM、取消或协议错误。
- `JSON.Path = Array<string | i64>` 是现有规范的非 error 联合需求，不新增公开PathSegment别名：string 是完整 key，含点号不拆段，i64 是索引。实施须为此真实准入、构造、接收、分支和同 C 留下闭环，不能复用 error-union 认证、改成 Array<Value> 或用编码字符串暗替。此限定需求不授权任意递归 union。
- 内部可采用 canonical tagged payload 并复用现有受管 Array／Map／String／Domain 与 TypeArena；只冻结语义和真实身份，不预先指定 ABI 布局、native ID 或新 opcode。按实际类型／编码／准入改变协调必要版本与前代拒绝，不能为消警或填表机械 bump。
- 编码和解码只处理规范准许的字段及明确资格，不能把递归值域当成任意Class私有字段读取权。所有公共操作必须认证真实 namespace／声明、类型与实际参数，保词法遮蔽、导入权限、effects、Root、NoSuspend 与当前执行入口，不因名字 JSON／同形结构／包内标签授予权限。不得保旧 Json／JsonValue 别名、旧 raw fallback、双签名或迁移开关。

## 3. API 完整性、错误、alias 与借用

以语言规范 §14.11 及 `stdlib/types/json.xr` 的完整声明清单逐项对齐，不能只登记函数名：

| 家族 | 本任务必须闭合的真实行为 |
|---|---|
| parse | `parse<T>`、`parseObject`、`parseValue`、`parseWithRest<T>`；完整语法／UTF-8／escape，任意 JSON 根与指定根区别；typed 目标直接构造，未知字段默认 Reject、显式 Ignore，rest 只保留既定顶层未知项 |
| encode／decode | `value<T>`、`stringify<T>`、`decode<T>`、`decodeObject<T>`、`merge<T>`；定义处可编码／可解码约束及真实 nominal／结构目标验证，不只改 tag 或类型 ID；错误字段、嵌套目标与类型参数都沿普通检查 |
| inspect／unwrap | kind／is 各七 arm、asArray／asObject、已规定的JSON类型判断与标量解包；不能把复合 typed 解码伪装 scalar cast，也不能因为空容器跳过类型约束 |
| path／mutation | `get<T>`、`require<T>`、`containsPath`、`set`、`remove`；混合 key／index、空 path、负／越界 index、错误中间 kind 与 createParents 保原规则；保 receiver 和实参一次求值、顺序、副作用及所有失败的持责 |

声明中的错误集必须与 Task329／331／336 当前规则一致。`get/decode` 的普通失配返回 Optional 不代表可吞 OOM／LIMIT／取消；`require` 的 `JSON.PathError` 与 parse 的业务错误必须有真正声明、enum 身份、throws(E)、调用点 try 和普通清理运输。公开 `JSON.parse<T>` 的目标签名使用 `throws(JSON.ParseError)`，调用点按语言的类型化错误规则处理。其它入口的错误集按各自合同界定。borrow／ref／move 模式也须按真正 path mutation 与共享视图的实际写集核对，不把 READ handle 当全图写权限。

`JSON.require<T>(root, path) throws(JSON.PathError) -> T` 在路径无法走到目标节点时抛 `NotFound`。目标节点存在但无法解码为 `T` 时抛 `TypeMismatch`。存在的 JSON null 可作为 `JSON.Value` 返回。

`JSON.set` 和 `JSON.remove` 从可写根值修改路径，均声明 `throws(JSON.PathError)`。空路径、父节点缺失时抛 `NotFound`，`set` 遇到越界索引也抛 `NotFound`。路径上已存在的节点与段的类型不匹配时抛 `TypeMismatch`：字符串段要求对象，整数段要求数组，`createParents: true` 也不替换这样的节点。只有最后一步找不到对象键或数组索引越界时，`remove` 返回 `false`。业务失败和 `false` 保留根值。`createParents: true` 可补建缺失的对象父节点。下一段必须是对象键，数组长度不会由此增加。

### JSON 编解码资格

`@derive(JSON)` 编码只选公开字段，省略未授权的私有字段。每个选中的字段都须满足 `JSON.Encodable`。解码使用现有合法构造路径，按构造和字段访问规则验证所需权限。

| 目标类型 | 编码表示 | 直接解码 |
|---|---|---|
| `rune` | 包含一个 Unicode 标量的 JSON string | 拒绝 |
| 元组 | 按元素顺序编码为 JSON array，每个元素类型须可编码 | 拒绝 |
| 普通数据联合 | 编码当前活动分支的 JSON 表示，每个分支类型须可编码 | 拒绝 |

### JSON.isValid 的语法校验

`JSON.isValid(text: string) -> bool` 严格校验一份完整的 JSON 文档。字符串内的裸换行返回 `false`，合法的 `\n` 转义返回 `true`。语法有效的 `1e309` 返回 `true`。显式解码为 `f64` 时，其上溢按下文的范围错误处理。

### JSON 解析的业务错误

`JSON.ParseError` 是 prelude 命名空间 `JSON` 中的枚举。调用方可以用普通的类型化 `catch` 和 `match` 区分七个成员。

| 成员 | 触发条件 |
|---|---|
| `InvalidSyntax` | 输入未构成完整 JSON 文档，例如 `1e+` |
| `TypeMismatch` | 文档符合 JSON 语法，值的类型与目标不符，例如将 `true` 读为 `f64` |
| `OutOfRange` | 数值超出目标类型的可表示范围，例如将 `1e309` 读为 `f64` |
| `MissingField` | 类型化对象缺少必填字段 |
| `UnknownField` | 类型化对象在 Reject 策略下含目标类型未声明的字段 |
| `DuplicateField` | 同一对象出现重复的解码成员名 |
| `MaxDepthExceeded` | 数组和对象的嵌套超过 `maxDepth`，默认 128 |

## 4. 实施前有限政策核对

公开 `JSON.parse<i64>` 只接受 JSON 整数词形。具有小数点或指数的有效数字（例如 `1.0`、`1e0`）抛 `JSON.ParseError.TypeMismatch`。整数词形超出 `i64` 的有符号范围时抛 `JSON.ParseError.OutOfRange`。完整文档的语法不合法时抛 `JSON.ParseError.InvalidSyntax`。

公开 `JSON.parse<f64>` 对符合 JSON 数字语法的输入按 binary64 的最近值舍入，中点取偶数。正负上溢均报告类型化范围错误。下溢产生的非零次正规数保留其舍入值，舍入到零时保留输入符号。例如，`1e309` 和 `-1e309` 产生范围错误，`1e-400` 得到 `+0.0`，`-1e-400` 得到 `-0.0`。此条款仅规定显式浮点解析。

从已有的值读 `f64` 或 `f32` 时（`decode`、`decodeObject`、`get`、`require`），也接受该类型能精确表示的整数。其他整数与目标类型不符：`decode` 和 `get` 返回 `null`，`require` 抛 `JSON.PathError.TypeMismatch`。浮点数不会读成整数。`as` 转换只看值是哪一种，不受影响。

`JSON.parseValue` 和 `JSON.parseObject` 均声明 `throws(JSON.ParseError)`。每层对象在当前对象范围内按解码后的成员名判重，重复时抛 `DuplicateField`。整数词形进入 `i64`，含小数点或指数的词形进入 `f64`，超出对应类别范围时抛 `OutOfRange`。坏文法抛 `InvalidSyntax`，`JSON.parseObject` 接到可解码的非对象根时抛 `TypeMismatch`。`JSON.isValid` 只检查文法。

公开 `JSON.stringify<T: JSON.Encodable>(value, indent?)` 声明 `throws(JSON.EncodeError)`。任意层的 NaN、正无穷或负无穷均使整次调用抛出 `JSON.EncodeError.NonFiniteNumber`，编码结果在完整成功后才返回。JSON 空值编码为 `null`。有限 `f64` 的文本与 `string(value)` 相同：用最少的有效数字，按位回读得到原值，并保留浮点种类与零符号。十进制指数在 `[-4, 16)` 内时用定点写法，整数值以 `.0` 结尾，其余用指数写法。示例包括 `10.0`、`1000000000000000.0`、`1e+16`、`1e-5`、`0.0` 和 `-0.0`，整数 `1` 编码为 `1`。

下列是静态旧行为线索，不是本任务已选的新规则，也不是动态验证结论；只就冲突／空缺补齐最小决定，不能重问第 2 节。

| 接缝 | 当前事实及需冻结的边界 |
|---|---|
| 数值范围与类别 | 继续核对其它 typed 数值目标的范围及 int／float 类别的转换。动态解析沿用已明确的七种类别。 |
| 精确业务失败 | 明确 parse／typed mismatch／require／set 的 error enum 与签名，既有 Optional 失配规则保持；真正资源失败、取消和 panic 独立。 |

递归类型不等于循环对象合法；按现有容器／JSON mutation 与 stringify 的实际环规则核对。旧 stringify 有环与深度拒绝逻辑，不得无界递归、默默输出 null 或以“用了 RC”承诺环回收；不得借此新增通用 GC／owner 框架。
