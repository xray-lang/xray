---
id: spec.17_compilation_pipeline
order: 018
---

<!-- xr-spec:cn -->
---

## 17. 编译流水线 (Compilation Pipeline)

> 实现参考：`src/frontend/`、`src/ir/`、`src/vm/`、`src/aot/`、`src/toolchain/`、`src/app/cli/xcmd_build.c`、`src/app/cli/xcmd_compile.c`。

### 17.1 两条执行路径

```
源码 (.xr) -> lexer -> AST -> analyzer / canonical evidence
   -> xi_lower -> Xi IR -> optimization
        |-> tagged 表示                        -> xi_emit -> XrProto -> VM
        `-> native 表示 + backend lowering     -> C source
                 -> host/cross C toolchain -> native binary
```

Xray 当前没有 JIT。默认 `xray run` 和默认 `xray build` 使用字节码/VM 路径；`xray build --native` 才选择 AOT 路径。

两条路径共享 parser、analyzer、模块图、**Xi IR** 与运行时语义。分叉发生在 Xi 流水线内部的表示选择与后端下降阶段（`xi_pipeline_default_config` 与 `xi_pipeline_aot_config`）：VM 路径使用 tagged 表示政策，不运行 select-rep 与 backend lowering，由 `xi_emit` 发射 `XrProto`；AOT 路径运行 select-rep（native 表示政策）与 backend lowering，再由 `src/aot/` 生成 C。因此两者的输出表示和后端优化并不相同。

### 17.2 前端

- lexer：`src/frontend/lexer/xlex.c` / `xlex.h`，关键字表为 `xkeywords.def`；输入必须是合法 UTF-8。
- parser：`src/frontend/parser/xparse*.c`，手写递归下降与优先级表达式解析，输出 `AstNode` 模块树。
- analyzer：`src/frontend/analyzer/`，执行名称解析、类型/泛型/可见性/所有权/捕获/错误集检查。
- canonical evidence：`src/frontend/canonical/` 与 module/toolchain 层把跨模块事实收敛成供后端消费的稳定证据。

### 17.3 字节码与 VM

`src/frontend/codegen/xcompiler.c` 运行分析流水线（类型推断、单态化、逃逸分析）后委托 Xi IR 流水线 `xi_pipeline_compile_program` 完成 lowering、验证、优化与字节码发射，产物是 `XrProto`；它没有独立于 Xi IR 的字节码生成路径。opcode 的唯一清单是 `src/runtime/value/xinstruction_table.h`，VM 实现在 `src/vm/`。VM 使用寄存器式指令布局，并包含属性/调用快路径以及 coroutine、错误通道、tail-call 等专用 opcode。

独立 `.xrc` 产品已移除；`xray compile file.xr` 必须使用 `--format c|header --output FILE.c|FILE.h` 显式生成供编译器开发使用的离线 C 源/头文件字节码容器。`bytecode`/`bc` 格式和 `.xrc` 输出会在创建 isolate 前拒绝，运行时也不会执行 XRC。这里的 `--format c` 是**字节码容器的 C 表示**，不是 native AOT C 后端。

字节码必须以确定性顺序序列化 extern 聚合布局及目标 ABI 指纹。加载器必须在执行前校验布局深度、递归环、字段范围、总大小、尾随数据和 ABI 一致性；任何损坏或目标不匹配都必须拒绝加载，不能回退到宿主机布局。

### 17.4 Xi IR 与优化

两条路径都将程序 lowering 为 `src/ir/` 中的 Xi IR，区别在优化等级与表示政策：VM 路径为 light 等级、tagged 表示政策，AOT 路径为 full 等级、native 表示政策。优化流水线由 `xi_pipeline.c` / `xi_pass.h` 组织，当前实现包括 SCCP、DCE/CFG 简化、内联、devirtualization、tail-call、escape/ownership、循环优化、GVN/PRE、边界检查消除和向量化等 passes；具体启用集合由优化等级、目标和合法性检查决定，不能把某个 pass 的存在理解为每个程序都保证发生该优化。

### 17.5 Native AOT

`xray build --native file.xr` 经 `src/aot/` 的 prepare/verify/representation/container/link plan，把 Xi IR 生成 C，再调用 host、Clang 或 Zig C toolchain 编译链接。hosted native 仍链接 Xray runtime；`--profile freestanding` 使用受限的 freestanding capability 集。`--target`、`--toolchain`、`--cpu`、`--lto` 等选项以 `xray build --help` 为准。

native AOT 不是直接从 SSA 发射机器码，也不是 JIT；最终机器码由所选 C toolchain 产生。
### 17.6 分阶段 XIR 合同

内部协议的现行版本只由下列实现常量定义；语言章节引用其责任，不复制递增编号。
所有声明族共享这些现行协议，不存在按章节选择的版本。旧版本拒绝，不保留兼容reader或适配。

| 协议 | 唯一版本定义 |
|---|---|
| 值边界 | `src/xir/xxir_value.h`：`XR_XIR_VALUE_ABI_VERSION` |
| 可恢复调用 | `src/xir/xxir_call.h`：`XR_XIR_CALL_ABI_VERSION` |
| 不可变Program | `src/xir/xxir_program.h`：`XR_XIR_PROGRAM_ABI_VERSION` |
| Checked wire | `src/xir/xxir_checked.h`：`XR_XIR_CHECKED_SCHEMA` |
| Checked语义 | `src/xir/xxir_checked.h`：`XR_XIR_CHECKED_CONTRACT` |
| Construction C接口 | `src/xir/xxir_construction.h`：`XR_XIR_CONSTRUCTION_C_INTERFACE_VERSION` |

不可变 Construction 还拥有完整模块槽事实。`XrXirSlotFact` 保存实际 `slot` 序号、
UTF-8 `name` 字节及 `name_length`、值为0或1的 `exported`；不承诺名称以NUL结尾，名称内部不能含NUL。
`XrXirSlotFacts` 是完整稠密表的只读视图，零槽时也必须显式提供非NULL视图、NULL rows和零count。
单一 `xr_xir_compile_construction_new_v4` 接收原五字段 `XrXirConstructionSpec` 与该完整视图，
将每行及名称复制到接收方编译资源所有者；旧构造符号不提供别名。
`xr_xir_compile_construction_slots` 只借用当前所有者的视图，生命周期到该所有者释放为止；缺失所有者返回NULL。
共同检查必须将事实数量与实际Module槽数、稠密序号、槽所属模块及可变性对应起来；导出标志不能用于可变槽。
此检查先于无名义声明或Lowered的早退。原Module、Declarations、Slot及名义Spec布局不变。
真实Source从实际声明及隐式声明产生名称；库与历史映射保留原名称和标志，查询别名不能改写它们。
clone、物化、生命周期重定位、comptime、特化及lower保留完整事实，SourceFacts比较当前完整组件。
每个Construction在原名义行、物化行和comptime表之后编码必有的u32槽数，再逐行编码u32序号、
u32名称长度、精确名称字节及u32导出标志；递归来源同样编码。版本以本表中的实现常量为准，旧包拒绝。
这些槽名称和导出事实不授予跨模块读取、初始化、写入或运行时历史存储权限；公开状态读取仍由独立准入决定。

新编译主干唯一阶段顺序为 `Built → Checked → 特化与复验 → Lowered`。
本节先冻结非泛型标量子集；前述旧产品实现尚未迁移，本节不宣称 CLI 已切换。
普通泛型定义按约束检查，单态化位于 Checked；显式派生的新内容重新检查。
普通实例在不可变可执行 image 封存前完成，VM 只执行 Lowered。

首个内部子集接受 `unit`、`bool`、`i64`，标量复制保持值，`i64` 加法按二补码环绕，
相等及有符号小于比较产生 `bool`，条件分支只接受 `bool`，返回类型须与声明相同。此内部子集参数
只含 bool/i64；unit 可作结果和终结操作类型，不产生值 ID。
此子集没有托管值、借用、泛型或新源码拼写；未实现操作必须拒绝。内部直接调用另见下文。
CFG 的块完整划分指令，均从入口可达，并以一个终结操作结束；入口无前驱。
SSA 使用必须由同块较早定义或支配块定义提供；unit 指令不能作为值使用。
抽象 copy 只在 Built/Checked，物理 scalar-copy 只在 Lowered，不能仅改阶段标签。
阶段转换重新验证并复制所有元数据，成功产物不借用输入；失败不发布部分产物。
验证的结构、类型、支配关系和工作量有预算，未知阶段、操作和类型均拒绝。
精确内部字段由 `test_xir_stages` 等断言验证；这些断言不授予执行资格。

内部标量执行由 `test_xir_execution` 与 `test_xir_native` 验证：唯一目标是64位指针、小端字节序的值模型，
值边界使用本节所列现行 ABI。布局只取决于指针宽度与字节序，因此 x86_64、AArch64 等所有64位小端宿主执行同一份映像；
其他宿主没有 XIR 执行目标，`run`/`test`/`check`/调试器明确拒绝。布局查询同时包含类型、目标、用途与ABI；lowering保存唯一的
帧槽偏移和边界布局，VM/C后端不得另行决定。bool/i64的SSA及帧槽为8字节，
边界值为16字节（类型、零保留字段、i64载荷），bool载荷只准0/1，unit无帧槽。
参数必须精确匹配，错误清空结果；每条指令消耗一步，帧和步骤均受预算限制。
有符号算术须用无符号计算及受检除法避免宿主未定义行为，所有退出释放帧，标量结果独立存活。
Checked不可执行；未知目标/ABI拒绝。此内部子集不授予模块、调用或可恢复ABI资格。

内部可恢复调用由 `test_xir_calls` 与 `test_xir_call_native` 验证。直接CALL引用模块函数身份，
CALL参数通过函数自有操作数表传递，数量和类型须精确匹配声明；SUSPEND保存下一指令，THROW传递i64错误token。
这些是内部XIR操作，不引入源码关键字，也不授予模块、泛型或stdlib缓存资格。
VM与生成C均通过同一typed帧/结果协议交还trampoline，调用者不把待恢复的子调用留在C栈上。
帧地址稳定，深度、实际字节与恢复工作分别有预算；挂起token只可消费一次，重入驱动/销毁拒绝。
取消在回调交还控制后按子帧到父帧清理；清理不能再次挂起或重新争取完成权。
当前内部接口只允许单宿主线程独占驱动，不声称并发取消、分段池或完整image/instance已完成；托管string扩展见17.7。
闭合标量叶子可使用经明确验证的非挂起入口，但CALL/SUSPEND/THROW不能退回该入口。

### 17.7 内部托管值与结果交接

内部值与调用使用§17.6的现行 ABI，不保留旧边界别名。string 保存严格 UTF-8，
允许内嵌 NUL，不隐式归一化或替换；字节数、Unicode 标量数与字素数是不同概念。
复制保留原子引用，修改执行独占窗口内的写时复制；共享副本不因其他副本修改而改变。
所有分配属于显式、计费且可独立存活的域，字符串不依赖执行帧、实例或代码镜像寿命。
借用字节视图不能跨越所有者修改或释放。计数溢出拒绝，非法释放不因 Release 构建而忽略。

调用参数在准入时复制到帧，恢复回调和 return action 的值是借用。调用驱动器在子帧清理前
取得结果的拥有权；poll 返回借用结果，take 仅一次转移拥有权，未取走结果由调用销毁释放。
独立结果在调用、输入和镜像释放后仍有效。typed output 按显式 stdout/stderr 流和真实
bool/i64/string 类型以借用组调用实例配置的同步 provider；缺失或拒绝是运行时失败。
原始输出组只有一个值，不加空格或换行；print 输出组在参数从左到右求值后一次发布，
渲染时值间恰一个 ASCII 空格，末尾一个 LF，零参数也输出 LF。渲染器先完整验证、
预算检查和分配，再调用字节 sink 一次，失败不发布部分组。PRINT 和 native group 均准入
0–65536 个值，并受资源预算限制；未实现的源码类型与显示协议仍需单独验证。

以上仅冻结内部 C 边界；源码 string 声明、模块实例、泛型库发布和最终产品资格仍分别验收。
实际预算、并发、失败原子性及释放义务由 `test_xir_values` 与 `test_xir_value_allocations` 验证。
XIR准入string参数/结果、COPY→OWNED_RETAIN、CONCAT_STRING与OUTPUT；
lowering保存并复验全部拥有槽，VM与生成C在覆盖和退出时按此清理。字面量表由Program封存，源码生产仍待接入。


WRITE_STREAM借用一个string并以immediate 1/2选择stdout/stderr，结果为bool。
已配置provider的拒绝返回false；缺失provider仍为运行时OUTPUT_ERROR。PRINT/OUTPUT的
拒绝仍终止执行。provider重入取消优先于写入结果，已接受字节不回滚。该内部原语不代表
源码stdlib绑定、host flush或文件短写策略已实现；旧调用ABI准入失败，无适配路径。

### 17.8 不可变Program与模块实例

内部多模块闭包在Lowered后封存；Program拥有模块/函数身份、依赖、声明槽、字面量、
初始化顺序及代码环境租约，Instance拥有运行时状态和分配域。模块DAG依赖优先，
同批可初始化模块按UTF-8名称字节序选最小者；循环、重复依赖与闭包外模块拒绝。
每模块的私有无参unit initializer仅执行一次，入口为另一个无参i64函数。

const槽仅由所属initializer发布一次；模块var仅准入根模块主执行流，不扩大库级var。
const Atomic<i64>持有每实例创建的同步身份对象，复制保留同一对象；首批SeqCst load和
fetchAdd遵循原子合同，fetchAdd返回旧值并按二进制补码环绕。它不采用string CoW。
初始化跨挂起保留单发布者；未发布读拒绝，失败清理逆序执行并保持失败粘滞。
实例销毁禁止新准入并完成活动调用清理；独立结果不保留无关模块状态。
恢复必须匹配执行epoch和wake，防止跨调用迟到恢复。首版仅准入单宿主线程独占驱动。
精确准入、预算与租约责任由 `test_xir_instances` 验证；这不授予源码或缓存格式资格。

内部 VM 接收把真实 Lowered Artifact 及其规范 Input/Final 转交给 Program，
不借内部 packet 重新解码或重新 Lower。外部 native 描述只携带
`XrXirProgramPacket` 的 bytes、length、identity，边界解码一次后进入同一拥有型接收核；
packet 不携带调用者提供的布局权限。接收核独立检查当前语义、body、声明、布局和接线，
成功才转交 Input、入口表及代码租约，失败保全调用者输入且不发表 Program。
准备期只借用调用者拥有的入口表和参数块；失败保留同一 Input、表与参数，可在不重置账本下重试，成功无回调提交时才一并清空拥有槽。VM失败清理按实际分配的固定数量遍历，不能采用末次回调改变的模块计数。
拥有型 Input、Artifact、入口表和非空参数块须分别位于原账本中的存活分配起点，不能将可读的内部区间当成可释放的拥有指针。拥有表及其参数在深读前检查物理范围，发布前再检查当前表、参数、数量及归属；零参数行的拥有指针须为空，多个拥有行不能重复转交同一参数块。失败不分配新的接收对象来修补畸形的物理输入，检查所用 work 仍计入原账本。
内部载体转交核验原账本拥有、规范 body 与布局对应，使后续绑定可安全读取；载体本身不授语义或执行权限。完整当前 Input/Final 语义核验由统一 receiver 在准备期和末次回调后承担，不能把载体构造时的重复核验或保存的 PASS 当作权限依据。物理 body/布局不对应时不转交；语义事实被篡改的物理载体仍必须在发表 Program 前拒绝并保全输入。
Program直接使用所转交规范Input拥有的不可变声明；不再深复制另一份声明，失败销毁Program时也不释放调用者仍拥有的Input声明。运行时类型arena仍独立拥有其类型，以支持逃逸值寿命。
内部 packet 先死亡、外部 packet/spec 随后死亡均不能使成功 Program 借用失效存储。
旧 Program ABI 及旧 Proof/getter 接口拒绝，不保留适配分支。

末次准备回调后的 Error 检查，若从完整当前 Input 证明所有操作只有空逃逸传递和
内部直接调用，则其最小解必须全空，包括无种子递归调用环；当前 Error 行及
throws/task_errors 公开投影须同时匹配。此检查不分配或释放，按真实读取收费，
拒绝联合伪造行与两个公开字段。即使其他函数有真实Error种子，完整无调用且无deferred cleanup的叶子函数仍须从当前Input独立证明Error行及两个公开投影全空；此局部检查不为其他函数授予权限。含真实错误种子、精确间接调用或一般泛型绑定的
完整当前 Error V 仍有独立责任；拥有型载体不代表一般 Final 证明、全部构造
Workspace 退役或完整故障/资源/安全资格已经完成。

### 17.9 新 XIR 源码准入边界

新 source owner 复用实际 parser 与模块 resolver/graph，直接检查声明和构造 Built，
只发布拥有数据的 Checked；不调用旧 analyzer、IR 或执行器。首批按声明族准入
bool/i64/string、只读参数的普通具名函数、直接调用、局部绑定、模块状态、string拼接、
print及默认SeqCst的Atomic<i64>构造/load/fetchAdd。未实施语法明确拒绝；不将未约束泛型
按实例猜测检查。每个函数体都检查，包括不可达函数。未标注返回类型的值返回推断尚不准入。

顶层函数提升，顶层执行语句及绑定初始化按源码顺序每实例执行一次；main只是普通函数。
各模块私有unit initializer与返回0的合成i64入口分开。库模块状态必须是const Sendable，
最初准入scalar/string/Atomic<i64>；后续类型按本章各节准入，Array见§17.26。根var属于实例。跨模块调用要求直接导入与export，
模块身份来自resolver，重复/私有/未解析声明与环拒绝。字符串AST已经解码，不重复解码。

CALL/PRINT用args[0]/args[1]表示函数自有操作数表的起点/数量；非空范围按指令顺序
完整分割该表，空范围必须为0/0，PRINT immediate为0。单组上限65536，每个值均检查
类型与支配关系。嵌套参数从左到右求值完成后才追加外层范围。Lowered保存并复验最大
出站参数数量，稳定帧为其分配typed value暂存区并计入物理字节预算。
泛型、完整stdlib、协程语法、foreign provider、parser完整
OOM恢复与输入预算、默认CLI及产品资格仍单独验收。接口由 `test_xir_source_admission` 与 `test_xir_source` 验证。

标准库源码子模块`std/io/output`以普通函数发布writeStdout(string)->bool和
writeStderr(string)->bool，只报告宿主typed provider接受结果。该模块的精确stdlib身份
才可调用私有__writeStdout/__writeStderr，降为WRITE_STREAM；导入与函数体仍正常检查。
文件路径、函数拼写或项目同名模块不能取得权限。此接口不承诺File的flush/短写行为，
也不替代既有yieldable文件操作；同源Checked/native产物发布另行验收。

### 17.10 自持有 Checked 产物边界

当前已实现的封闭声明、类型与操作子集使用唯一的目标无关 Checked 包。
头部绑定 schema 和语义合同版本、Checked 阶段、精确负载长度及 SHA-256 内容标识。
摘要不是认证。固定小端字段编码不包含宿主指针、物理布局、native 代码、运行时状态
或已验证标记。未知版本、非法长度、保留字段和尾随字节必须拒绝；不提供 Built、
Lowered 或旧格式读取器。

读取器在分配和遍历前限制字节数、累计计数、分配内存和工作量，自持有全部解码数据，
发布前执行现有完整 Checked 语义与布局复验。重算摘要不能绕过类型、CFG/支配关系、
可见性、import、初始化或槽权限。加载成功后输入存储可立即销毁；失败不发布产物，
释放全部部分构造。VM 与 native 消费者继续使用同一复验后的 Lowered 转换。
精确字段与预算由 `test_xir_checked` 验证。

该子集（含§17.11的标记约束模板）不代表完整成员约束/见证、效应、诊断来源序列化、包链接、native 缓存配对、
installer 发布或完整无源码标准库分发已经验收。

Program 在所有准备分配及释放回调结束后，将当前描述和拥有副本分别与独立检查的规范类型、声明、签名及物理布局比较；VM 拥有权交接还将实际执行 body 和绑定接线对应到同一输入。最终比较不分配或释放存储。摘要仅检查 packet 漂移，不授语义权限。失败不取得调用者 artifact 或代码租约，不发表 Program；此边界不认证任意 native 回调行为，也不替代一般 Final 独立验证与全部构造 Workspace 退役要求。

准备阶段从独立规范输入复制语义元数据，避免把被准备回调失效的调用者表作为拥有副本的来源。最终比较先拒绝所有非空表缺失的存储，再逐项遍历，包括模块表及函数表。恢复原调用者存储后，可在同一累计账本重试；拒绝不退还工作量或分配费用。

Program 的当前 body 对应检查在读取前，用同一累计账本的实际活分配范围核验规范 body 和 Lowered 投影的头、名称、签名、块、指令、操作数、压缩记录及默认记录；按所读类型检查对齐和完整范围，并拒绝记录计数越过容量。检查不分配，实际扫描仍计费。合法物理范围不证明字段对应、语义、历史分配代际或完整 Final；最后准备回调后的当前字段仍须独立比较，拒绝保全输入与空输出。

### 17.11 定义处检查与 Checked 泛型特化

普通类型参数准入域为可复制、可保存的值，不包括 unit、视图和 noncopyable 资源。
最初具体类型为 bool/i64/string/Atomic<i64>；后续数值、函数与Array类型按本章各节准入。函数可以声明 `<T, U:Sendable>`，
或使用该声明自身参数的 `where U:Sendable`；调用须显式给出全部类型实参。
参数名不重复，Sendable 是保留标记名。已准入标记的合取按集合处理，重复要求幂等。
条件方法的实施合同允许方法对外层及自身参数增加 Sendable/Error 要求，要求归方法所有，
不加强名义类型本身；定义处证明和调用处义务沿同一 Checked 路径处理。
默认类型参数、完整成员/见证约束及类型推断尚未准入；条件方法的执行资格须单独验证。

每个模板体（包括未使用模板）在定义处检查。复制、读传参、保存与返回由普通准入域
保证；Sendable 不授予成员、算术、显示或默认构造。无约束 T 不能调用要求 Sendable
的泛型，即使当前具体类型恰好全都 Sendable。泛型转发必须从声明本身证明约束。
复制保持 string 值语义、Atomic 身份语义；具体 retain/清理和布局在特化后确定。

Built/Checked 使用函数局部类型参数 ID，保存约束和独立调用类型实参表。
CALL 的类型实参范围与值实参范围分别规范化并复验；替换后的参数/结果须精确匹配，
正常可见性、模块和支配关系规则仍有效。Checked 包使用§17.6的现行 schema与语义合同（局部存储见§17.12，整数见§17.14），
旧schema或语义版本直接拒绝。解码后重新验证模板定义与转发证明。

特化只读取 Checked，不访问 AST。按声明身份与有序具体类型实参建立有界工作队列，
重复或递归实例复用同一条目；先完成实例闭包并复验，再进入唯一 Lowered 管线。
当前宿主函数 ID 接口保留所有普通定义为根；仅发射从这些根可达的泛型实例。
模板独占包没有普通根时不能直接成为可执行程序。实例数、累计参数/块/指令、内存
及工作量有预算，失败发布空结果并释放临时存储。Lowered 和不可变 Program 不保留
开放类型参数，不在执行期追加实例。实例调试名字不是 native 缓存身份凭证。

成员见证、符号回调效应、用户声明的泛型类型构造器、类型推断、诊断来源序列化与完整标准库包
链接/缓存配对仍待实现；本族未准入的效应/借用/callable 声明仍拒绝。精确接口由
`test_xir_generics` 与 `test_xir_source_generics` 验证，不得用本族通过代替普通泛型完整资格。

### 17.12 局部可变存储与结构化控制流

局部var必须有初始化值；它表示当前调用帧中的typed place，const与read参数仍是值。
读取取得独立值快照，赋值先完整求值再替换，不改变之前保存的string副本；Atomic复制仍保留身份。
place不能逃逸、返回或直接作为值实参。初始化支配每次访问，类型精确一致；泛型在定义处检查。
Built/Checked保留LOCAL_NEW/READ/WRITE，Lowered唯一选择标量或托管存储动作和帧偏移。
托管写入先retain后drop，帧所有退出路径负责清理；精确最后使用释放和不可复制资源析构尚未据此验收。

if/else与while条件必须bool；只执行选中分支，循环每次重新求条件。局部更新跨分支与回边保存，
块内名字不外泄；无标签break/continue指向最内层while。值函数每条存活路径必须返回；return、throw、break、continue 之后的语句不可达，不被降级，其中的闭包被拒绝。
本族接通具体i64加法/相等/小于与既有string加法；不授予无约束T任何运算见证。
块/指令/内存/深度/工作预算以及运行步数/取消合同继续有效。Checked wire schema与语义合同遵循§17.6，
旧语义版本拒绝；没有第二条兼容检查路径。精确接口由 `test_xir_locals` 与 `test_xir_local_native` 验证。

### 17.13 布尔短路与C风格for

新源码入口的!、&&、||严格要求bool；定义处检查右侧，即使运行时必然跳过也不放松约束。
左侧先且仅求值一次，&&在true时、||在false时才求右侧；!返回反值。统一降为已有CFG与typed place，
没有新增运行时或IR分支。可空收窄尚未据此接通。

for(init; condition; step)初始化一次，循环初始化绑定只在该循环内可见；省略条件为true。
正常迭代和continue先执行step再求条件，break/return跳过step；step看不到循环体内的绑定。
嵌套while/for的无标签出口指向最内层。即使step没有入边也检查其源码类型，丢弃其临时指令/块及
操作数、类型实参范围且不返还预算，最终CFG不保留不可达块；字面量仍按现有闭包表政策保留。
独立语句及step中的name++/name--只接受可变i64，使用同一环绕加法与赋值路径，
不能用作表达式。标签、for-in协议与其他数值族仍待接通。现有Checked语义已完整表达这些构造，包与ABI版本不变。

### 17.14 XIR i64算术与关系比较

新源码族按§2.3.1统一采用二补码环绕：+、-、*、一元负号与增减均按2^64取模；
取代早期内部checked-add子集。二元实参从左到右各求值一次，不因交换比较方向重排副作用。
==、!=、<、<=、>、>=按有符号值比较并返回规范bool，不能通过减法比较。
除法向零截断，非零余数与被除数同号；INT64_MIN/-1为INT64_MIN，INT64_MIN%-1为零。
除数为零产生独立DIVIDE_BY_ZERO fault，没有结果并逆序清理所有帧；初始化中失败保持粘滞，
已初始化实例的普通调用失败允许后续调用。生成C在宿主/和%之前检查特殊对，不执行有符号溢出。
一元负号降为零减操作数，其他运算经同一Checked→Lowered→共享标量运行时。
当前Checked包及值/调用/Program边界统一遵循§17.6，无旧reader或适配路径。
具体i64能力不能通过实例化补给普通泛型；其他数值族与显式checked/saturating库方法尚未接通。

### 17.15 XIR i64位运算

具体i64的&、|、^按64位二补码位型运算，~降为与-1异或。<<丢弃高位并补零；
>>为算术右移并补符号位。计数按64取模，包括负数：-1为63、-64为0，零有效计数保持原值。
宿主实现仅移位无符号位型；负数右移用补码变换明确补符号，不依赖C有符号右移。
操作数从左到右各求值一次，位运算拒绝bool/string/Atomic及未约束T。变量复合赋值先读左值，
再求右侧，计算后写回并返回新值；右侧即使修改同一变量也不能改变已读取的快照，失败不写回。
+=另准入string拼接及快照，其余复合运算要求i64；const/read、成员与索引目标暂不准入。
当前Checked包及执行边界遵循§17.6，无旧包或ABI适配。其他定宽整数与显式转换见§17.21，完整上下文推导仍未准入。

### 17.16 XIR拥有式函数值与间接调用

本族沿用§2.8的函数类型拼写，准入read参数（外围泛型参数遵循§17.17）、普通具名函数值、嵌套函数参数/返回、
局部可变存储、入口模块槽、条件选择及普通泛型身份传递。未准入的ref/move、捕获闭包、
借用来源、Sendable和显式效应承诺继续拒绝，不能从选中的函数体补充证明。
函数类型按有序参数type/mode、返回和承诺形成模块拥有的规范表；嵌套条目严格后向引用。
函数引用检查声明可见性和import权限，不允许取initializer；间接调用先捕获callee，
再从左到右求实参，验证callee的值角色、支配关系、完整签名及结果，不能枚举目标替代合同。

Built→Checked深复制描述；普通特化和复验后，唯一Lowered布局把函数值纳入明确的copy/drop、
局部place和PHI所有权。VM与生成native均使用相同可恢复CALL和结果协议。Program封存时拥有
全部签名、入口和必要代码。函数值只保活分配域及独立准入记录；记录保活Program代码租约，
但不强持有全部Instance槽、provider和执行帧，因而入口槽持有函数值不会构成Instance引用环。
停止/释放Instance先撤销准入；外逃值仍可读取、复制和合法释放，最后租约释放代码。
当前同一宿主线程的驱动器只接受原实例内调用；另一实例或Program即使数字ID相同也拒绝。
跨实例转交及并发准入仍待完整资格，不能据当前拒绝边界缩减总任务。

当前唯一包和执行边界使用§17.6的现行版本；
没有旧reader、boxed适配器或第二执行链。源码/包验证、VM/native独立预期、挂起/取消、
结果外逃、代码租约和逐处分配失败测试按机器合同验证；这不构成完整语言或产品资格。

### 17.17 函数签名中的外围泛型参数

普通read函数类型准入`fn(T)->T`及嵌套签名。自由参数序号在使用该类型的函数中解释；
所有使用在定义处按外围声明参数和约束检查，调用传入函数只依据其签名。
显式类型实参递归替换参数和结果签名；结构相等不产生Sendable，不读取未来实例的函数体。

Checked保存每个规范签名的准确自由参数范围，含嵌套签名贡献；验证器沿后向引用独立复算。
全局槽必须闭合。特化重新生成闭合规范类型表，并重映射参数、结果、指令、显式实参和槽，
随后复验。Lowered和不可变Program拒绝全部残留开放签名，包括未使用条目。
结构替换与匹配消耗工作量和元数据预算，最多允许128层活动结构替换。
Checked与Program、值和调用边界使用§17.6的现行版本，不接受先前版本。
捕获、其他mode、效应承诺、类型推断及成员见证继续按各自合同和门独立接通。

### 17.18 XIR 拥有式不可变捕获环境

函数值可以保存一组有序的按值捕获。FUNCTION_REF 的操作数范围是捕获值；目标函数的参数前缀逐项匹配捕获类型，剩余参数和返回匹配公开函数签名。显式泛型替换、值角色、支配、可见性和初始化限制全部在 Checked 验证，特化后复验；捕获不授予额外调用权限。

已闭合的按值叶 Function 捕获须验证其真实 Program producer、目标、声明类型及完整 captures，不能仅凭 NONE 广告或地址取得准入。运行期以原 FUNCTION_REF 捕获操作数的已拥有声明上界验证捕获前缀，并与封存执行节点的完整实参行逐字相符。无环境的具体叶函数不继承外层 closure 的无关环境列；symbolic 或有环境的 producer 保留完整关系并继续普通精确验证。其它 constructed 捕获、Function 跨 GO 的 Sendable、NO_SUSPEND、私有可见性及资源责任不因这一有限能力解除。

捕获环境在构造时取得每个值的逻辑副本，失败不发布部分函数值；复制函数值共享不可变环境。string 保持值语义，Atomic 保持同步身份，函数捕获保留原有执行准入。环境不得保存调用方帧指针。最后一个函数引用释放全部捕获及代码租约；嵌套环境清理不得随捕获深度递归消耗宿主栈，也不得为清理再次分配。

间接调用仍发布同一可恢复 CALL action，携带借用的函数值；唯一帧驱动器把环境前缀和显式实参复制到新帧。在新帧完成拥有前，调用方帧继续保活环境；挂起、抛出、取消和返回沿用统一清理。宿主函数调用入口同样保留捕获和实参，再释放前次结果。实例 stop/free 撤销执行准入，但外逃环境和值仍可读取、复制和释放。

该内部合同不把 var 变成按值捕获，也不授予 Sendable、noescape 或 no_suspend。普通 var 的共享 cell、循环回收及源码闭包生产入口须分别接通并验收；内部构造通过不代表源码闭包完成。唯一现行协议由§17.6列出的实现常量定义，旧版本拒绝。

### 17.19 XIR 共享捕获 cell

内部cell类型编码为`0x40000000 | 元素类型`；元素是非unit普通值类型或作用域内类型参数，不允许cell嵌套。它是实现能力，不是源码类型或Sendable证明；公开callable签名及模块槽不暴露cell，私有实现的捕获参数前缀可携带cell。Checked替换保留包装并复验元素，Lowered只接收闭合元素。CELL_NEW复制初值，CELL_READ产生拥有式逻辑副本，CELL_WRITE先复制新值、再交换并drop旧值；失败不改变内容。

普通var捕获保留同一共享存储身份，所有别名看到相同更新；读取结果自身仍具有值语义。cell RC始终原子，但内容访问只获当前Instance单宿主线程准入，不授予跨worker或原子换值承诺。cell内函数与捕获的cell必须属于同一实例值域，不能经cell绕过函数能力的实例隔离。最后引用释放使用现有无分配工作链处理内容，不递归销毁环境。强环仍可能形成，可在保留owner时显式断环；不可达强环回收保持OPEN，不引入收集器，也不据此声称所有合法图无泄漏。

当前唯一协议遵循§17.6，无旧版本读取或ABI适配。源码var不得以快照冒充共享cell。
### 17.20 定宽整数运行时基础

统一无分配整数核心显式接收8/16/32/64位和符号；有符号payload符号扩展，无符号payload零扩展，u64保留全部64位。非规范payload和非法宽度拒绝。算术、比较、显式转换及§3.3.2移位遵循§2.3.1；失败返回状态并将数值输出清零。当前i64的VM与native路径均使用该核心，旧入口已删除，现行调用ABI拒绝旧native条目。Checked与值/Program边界遵循§17.6。本节确认运行时基础；八种整数的XIR、显式cast、同符号运算提升和输出接入见§17.21，完整上下文推导与其他容器仍OPEN；Array子集见§17.26。

### 17.21 类型化定宽整数XIR

整数类型ID为i64=2、i8=5、i16=6、i32=7、u8=8、u16=9、u32=10、u64=11。唯一CONST_INT与算术/比较/移位INT操作族替代旧i64专用名称；CONVERT_NUMBER显式转换具体整数，所有指令继续检查类型、值角色和支配。算术两侧及结果类型相同；比较两侧同类型并返回bool；移位保留左类型，计数可为任意整数。无约束T不能通过特化获得算术资格。

常量和边界值保持规范payload；copy、phi、调用、模块槽、cell、callable签名和输出保留精确类型。存储宽度/对齐为1/2/4/8字节，frame仍为8字节，boxed/参数/结果仍16字节且8对齐。无符号输出按完整无符号十进制解释，u64全一位型为18446744073709551615。输出预算及一次发布不变。仅接受§17.6的现行协议，旧包与条目拒绝。源码已接通八种类型名称、具体整数as、已定型操作数的同符号宽化、原宽度一元运算/增减、共享cell、模块状态及print。nullable cast、bool/rune/float与无约束T转换拒绝。直接整数字面量与赋值/参数/返回宽化见§17.22；完整推断、浮点和其他容器仍OPEN；Array子集见§17.26。


### 17.22 整数上下文与无损宽化

声明注解、赋值目标、已声明返回类型、普通/间接调用参数（显式泛型替换后）给出唯一上下文。直接整数字面量包含括号和一次直接负号；无整数上下文时默认i64，有上下文时先检查数学值范围再产生该类型常量。因此u64最大值与i64最小值不经过宿主有符号溢出；负零可表示为无符号零。已有类型的表达式仅同符号向更宽整数转换，不隐式窄化、改符号或把无约束T当整数。转换显式进入CONVERT_NUMBER，仍由Checked复验。推断返回类型的闭包不从外部调用签名获得未经实现的推断权限。

二元算术/比较中的直接字面量由另一已定型操作数获得上下文；两侧均为直接字面量时采用外层整数上下文，否则默认i64。只由字面量组成的操作数同样取另一操作数的类型（§3.3.1），含有已定型值的子表达式不从外部取得类型。作用于这类操作数的一元运算可用外层数值上下文，已定型一元操作保留其操作数类型。移位左侧直接字面量可用外层上下文，但计数独立定型，不因左侧窄类型而拒绝256或负数；结果仍按§3.3.2处理。复合赋值的非移位RHS采用绑定类型；先读取左侧快照，再执行RHS，成功才写回。显式as的输入独立定型，`200 as i8`继续环绕，不变为越界字面量错误。唯一例外是超过i64正范围且仍可由u64表示的直接正字面量（包括括号）：它保留完整u64幅度作为转换源，再按目标宽度取模；负字面量不借此绕过i64下界检查。

有明确上下文的条件表达式分别检查并宽化分支，在各自前驱块产生转换，运行时只执行选中分支；无外部上下文时先分别定型两个分支；同符号整数取较宽类型，在对应前驱路径显式转换再由PHI合流。直接分支字面量仍独立默认i64，不从另一分支暗取窄类型。其他类型仍要求相同，本节不声称完成union或通用分支类型推断。普通/间接调用保持callee先于按序实参求值；仅无副作用的直接字面量允许延后产生IR以取得另一操作数类型。未调用函数和泛型定义体照常检查，不以实例化绕过约束。此批只扩展源码生产者，已有XIR操作语义、wire与ABI版本不变；浮点、完整推断和其他容器仍OPEN；Array子集见§17.26。


### 17.23 二进制浮点转换基础

CTFE 的整数位浮点核心显式接收IEEE binary32/binary64位型（binary32高32位必须为零），整数侧沿用位宽/符号与规范payload。整数到浮点、f64到f32采用round-to-nearest ties-to-even，溢出为带符号无穷，保留subnormal渐进下溢和负零；f32到f64精确。任意NaN位型统一为正canonical quiet NaN（f32为0x7fc00000，f64为0x7ff8000000000000）。同宽转换也规范化NaN。

浮点到整数先向零截断再检查目标完整范围；(-1,0)可转unsigned零。NaN、无穷或截断后越界返回RANGE；非法宽度/编码返回BAD_ARGUMENT，失败清零输出。比较返回less/equal/greater/unordered，任一NaN为unordered，正负零相等；负号翻转非NaN符号并规范化NaN。全部通过整数位运算实现，不分配、不执行宿主浮点运算/转换、不更改宿主舍入模式或异常标志，也不依赖旧scalar标签/生成元数据。

此处只确认共同转换/比较/负号基础；XIR类型、packet、layout及源码执行边界见17.24；浮点算术和typed output按§17.27准入，不能以辅助函数测试代替VM/native浮点贯穿。17.24修订唯一准入版本，完整浮点与跨平台资格仍OPEN。


### 17.24 XIR 浮点值与执行边界

运行 f64 接受全部 binary64 位型，含带符号、任意 payload 的 quiet/signaling NaN；运行 f32 高32位为零，NaN 仍只准正 canonical quiet NaN。
CONST_FLOAT 是独立 wire 编码边界：两精度的 NaN 常量仍必须正 canonical quiet，不能因 runtime f64 扩域接受非 canonical 包常量。
存储为4/8字节，SSA/frame 为8字节，boxed/参数/结果为16字节且对齐8。
CONST_FLOAT、NEG_FLOAT、六种浮点比较与唯一 CONVERT_NUMBER 经同一 Checked/Lowered 管线执行。
CONVERT_NUMBER 原子替换先前仅限整数的转换指令；浮点转整数先截断再检查完整范围，失败为 NUMERIC_RANGE，清理后结果为 unit。
NaN 的 EQ 为 false、NE 为 true，其余关系均为 false；正负零相等。数值范围和转换遵循17.23；现役硬件 F64 执行遵循 §2.3.2 的默认浮点环境前提，不保证保存自然产生的异常标志。
源码接受显式数值 cast、浮点负号/比较、f32 到 f64 隐式宽化及条件合流；整数/浮点混合必须显式 cast。
拷贝、槽、cell、闭包、泛型实例、参数/返回、Tuple/Array/Nullable/已准入名义存储与挂起保留合法值的精确位型；跨界仍核 exact 类型、arena、owner 和既有执行权限。浮点比较遇任一 NaN 为 unordered（EQ 为 false、NE 为 true、有序关系为 false）；整数 payload 搬运不能暗中 canonicalize。十进制字面量及精确整数上下文准入见§17.25；算术、浮点转换和负号的 NaN 符号和载荷不保证；位串、打印、哈希和原子比较观察统一 NaN，浮点输出见§17.27。内部 payload accessor 不得在没有 F64 类型事实时把整数位型当作 NaN 规范化。
唯一协议版本遵循§17.6，旧版本拒绝，无兼容路径。

### 17.25 精确十进制字面量

十进制浮点token的完整拼写由AST拥有；共享转换不截断输入，不使用strtod、locale或宿主浮点指令。按目标binary32/binary64精度一次ties-to-even舍入，溢出为带符号无穷，渐进下溢保留负零；所有指数位和分隔符仍验证。固定大整数保存有理数，1152有效数字及非零尾标志足以区分所有IEEE舍入中点；不把缓冲截断当作数学截断。
无唯一浮点上下文默认f64；注解、赋值、已声明返回和实例化后参数直接选f32/f64，括号及直接负号保留上下文。已成形f64不隐式窄化。直接整数处于浮点上下文时必须完整精确可表示；显式as允许舍入。泛型定义仍先按声明约束检查。格式化保留原始拼写，AST拷贝复制到目标owner。现有CONST_FLOAT、Checked复验与唯一Lowered执行不变，浮点算术/输出按§17.27准入。

### 17.26 XIR Array值与源码边界

`stdlib/types/array.xr`的`struct Array<T>`是此声明族的唯一源码权威。编译器、成员适配器和API清单消费同源结构化声明；当前32成员的26项操作准入及六个未准入方法见§14.7，不能把旧批次的20/23项记成当前清单。Source先查找准确public成员声明，再按准入native operation/recipe identity选择实现，query保留声明身份与CALL引用；不按名字另立执行表。索引读写使用相同操作，全局`len`独立按core intrinsic身份解析。词法、模块和import解析先于prelude，用户同名函数仍为普通函数。完整安全与性能资格须实际批次验证。

源码准入显式`Array<T>`、同类型元素字面量、有Array上下文的空字面量、普通赋值复制、参数、返回、局部及入口模块状态。空字面量没有元素上下文时拒绝。元素从左到右求值，使用既有上下文类型规则；嵌套Array与函数元素遵循统一构造类型池的可复制、可存储准入，unit、内部CELL、视图和未准入的不可复制资源不能成为普通元素。`Array<T>`泛型体在定义处按约束检查，在Checked上特化后复验；普通实例在Program封存前完成，不能按具体实参补造定义处未证明的能力。其他容器与用户struct/class声明族仍须分别准入。

Array复制保留独立逻辑值，无需显式`copy`或`move`。共享backing在写入前取得独立存储，独占且容量充足时可原地修改；紧凑元素存储使用唯一类型布局与copy/drop规则。const与READ参数不能成为可写接收者；把其可复制值保存到普通局部var后，可修改该副本。backing是否独占不授予写权限。已有多模块可见性与库模块可变状态限制继续生效。

§7.3 的死实参所有权转移当前覆盖元素为定宽标量或 String 的 Array 形参，以及无类型化错误的直接调用。被调函数对这样的形参有拥有式使用时，另有一个以该形参为消费参数的入口；直接调用一律经此入口传入实参的一份拥有副本，消费入口在入口块收下这份引用。实参在调用后死亡时，LIR 的所有者合并把这份副本与调用者自己的所有者合成同一引用，调用后仍被读取的实参保留副本。VM 与生成 C 执行同一份 LIR 事实。String 与 Map 形参、带类型化错误的调用和函数值调用仍按复制执行。

跨分配域写入不能把当前执行域的敏感身份植入外域可复制容器。既有有预算的准入遍历在同一次访问中汇总实值的 Cell、Function、Class 与 Task 身份，不增加未计费类型遍历或第二次实值遍历；Error 按实际 enum backing 的活动载荷检查。写入含这些身份时，Array SET/PUSH、独立 struct SET 和字段/索引路径上的全部外域可复制祖先先取得当前准入域拥有的新存储，包括独占且容量充足的 backing。Cell/Class 保持身份语义和原域权限，不以复制放宽准入。纯标量/String 聚合保留原可用的原地路径，纯 String 外域独占余量写入仍零分配。准备、复制、峰值和累计费用使用原账本；失败保持旧值与别名。独占 SET 重定位实际转移新槽所有权，先发表完整新值，再执行旧槽释放回调；清理不临时分配。本规则保护已覆盖的敏感写边，不证明 Task 跨域完整闭环、任意 Source 图可达性或所有循环已被处理。

已准入的可复制 struct/enum 可作为 Array 元素，元素及嵌套值字段按封存的唯一布局 inline 保存；只有 enum 活动载荷持有所有权，不以逐元素 boxed 指针替代聚合步幅。共享存储分离直接复制字段并保留叶子所有权；独占重定位转移已有所有权。读取在既有值边界物化独立拥有的结果，需要接收分配域时按该域计费；失败释放已完成字段和未发布父对象。零大小聚合仍有类型化 backing 与 i64 范围内的逻辑长度/容量，数据区零分配。最终释放使用预留遍历空间和迭代释放工作链，不依赖临时分配。此准入不授予额外可见性、构造、回调或写权限，也不表示嵌套字段/索引地点写回已准入。

GET及索引读返回独立拥有的元素，并保留索引求值前选定的接收者值。SET、索引写及PUSH先确定支持的根绑定，再按序求值实参，最后读取该绑定当前的Array；RHS重绑根后，写入针对新值。`a.push(a[0])`有效。越界严格要求`0 <= index < len`，否则产生E0430并保留有符号index与实际length；初始化期间的失败保持原有粘滞语义。set/push返回unit，索引赋值表达式返回已转换RHS的独立逻辑值，其可能失败的结果retain在提交前完成。失败不提交本次修改，但不撤销此前实参求值的副作用。len只借用接收者，以有界常数工作量读取长度，不分配或遍历元素；GET对嵌套函数元素的传递准入可能分配有界scratch。

返回的Array拥有所需TypeArena与backing寿命，可在原调用、Instance和Program宿主句柄释放后继续读取、复制和释放；纯Array不为类型元数据反向保留Program代码。同Program的纯Array可在Instance间按值传递；不同arena即使数字类型ID相同也拒绝。函数元素仍须通过真实存活的执行gate，Array包装不增加调用权限。新分离或增长存储计入当前接收Instance的物理分配域，已有存储仍由原域记账；准入、元素搬移及调用工作遵守累计预算。最终释放按实际owner归还物理存储，不按嵌套深度递归销毁。

源码查询快照独立拥有Array类型节点、成员签名、泛型声明owner、源码位置及内容身份，编译会话释放后仍有效；查询不重新解析、推断或执行。原生声明的查询来源不产生可执行initializer。失败的私有、别名或未准入成员查找不发布成功绑定；资源失败不发布Checked或快照。查询中的core len记录其稳定身份，未知源码来源保持未知。

源码调用观察额外拥有规范实参推导及转换完成后的直接调用显示签名：实际替换的参数向量、真实接收者前缀和结果类型。残留类型参数保留调用方声明owner及真实参数名；有序名称向量独立拥有，不从序号合成。附件校验声明参数数、接收者身份和类型表达式，深复制到接收快照，失败原子回滚且不重置原资源账本。签名查询结合这些观察、声明名称及参数模式，不重复推导。间接或尚未准入的原生调用观察保持未知。这些显示事实不构造可执行调用，也不授予Final或效果权威。

已准入的Array调用还保存实际实例化owner、检查及转换后的显式参数类型、结果和原生声明的optional/variadic标记；不为原生值操作虚构receiver参数。参数名来自受治理的原生声明，附件独立核对原生owner/member身份、名称、源码路径、内容指纹、位置及参数数，不能仅凭显示标签或同名用户类型绑定。查询消费者按真实variadic末参数选择活动参数，跨入口合并还核对声明来源；原生来源不虚构编辑器文档版本或跳转URI。

原生声明的开放Array<T> schema只属于拥有式查询类型池。成功Checked后，查询投影保留全部可执行类型ID前缀，并复用已有规范开放节点或追加独立查询节点；不把声明schema插入可执行类型池。Array recipe中的临时存储保留已检查receiver元素的声明类型界限，不作为新的用户类型推断变量。此边界不授予执行、构造、Final或效果权限。

assert、assertEqual及assertPanics的已检查调用观察保留INTRINSIC声明族，不伪装普通函数。附件接收这些已知签名前，核对治理的稳定ID、名称、参数数、Unit结果及泛型参数数、真实名称位置，以及唯一内建源码的memory模块身份和带域及长度边界的内容指纹。来源检查复用模块身份和指纹算法，资源失败保持附件未发布，不重置接收账本。查询事实不建立内建执行绑定，也不为memory来源虚构文件URI。

源码声明显示事实还独立拥有定义作用域中的真实有序泛型名称，包括方法和闭包的实际外层前缀；缺失名称保持明确不可用，不从类型参数序号合成名称。接收端校验名称向量、参数数与声明族，并深复制全部字符串，附件失败保持原快照和资源账本。只有带初始化器且没有显式类型注解的变量或常量声明可带推导绑定标记。只读类型提示使用该标记、Checked 类型及真实名称位置，按严格 UTF-16 的半开区间筛选，拥有完整未截断标签；它不重新推导，也不建立函数效果证明或宣告公开 inlay handler 的完整资格。

参数提示的语法输入独立拥有最终 AST 中可达的已完成调用及完整实参 token 范围，包含括号、显式访问标记和多行 token；恢复解析中丢弃的调用不发布。数值位置、真实变量选择、URI、版本和规范内容指纹在原账本上拥有，语法会话销毁后仍有效。只读查询核对同一账本和精确文档身份，再从已检查的调用目标、真实声明参数及模式构造完整名称标签；不从显示签名反向解析或重推导。原生参数可来自治理声明而无独立 token 位置，内建 memory 来源不虚构文件路径或编辑器 URI。显示结果拥有目标声明族、原生身份、模块身份、路径、内容指纹及真实名称范围，不能仅凭同名标签跨根合并。没有确定调用目标或真实参数事实时明确不可用；这不授予合法 MOVE 正向、一般 Final、完整效果或公开 inlay 过程资格。

多根参数提示必须比较真实目标来源，包括可用时的声明编辑器 URI、版本与严格 UTF-16 选择范围，以及规范模块身份、内容指纹、路径、声明族、原生身份和实际名称范围；不同根中的局部模块序号不构成身份。只有包含调用文档的根参加比较，任一来源冲突均原子拒绝，空结果仍参加一致性判断。跨账本根在访问其事实前拒绝。拥有型参数请求捕获 range、开放文本和参数名称配置，在线程工作开始前即可销毁所有生产者；配置关闭仍校验 UTF-16 坐标。结果只在原请求身份、版本和取消状态仍有效时发布，不写入语义 token 缓存。准备中的参数请求不替代公开 inlay 对类型和效果事实的完整要求。

类型提示另外拥有不依赖局部类型或声明序号的显示身份。编码观察已检查的 builtin、真实泛型 owner、复合类型节点、callable flags/modes、实参及字段类型，名义类型附规范模块身份、来源指纹、真实声明及编辑器版本；循环图以有限活动路径回边表示，不重推导。多根类型 JSON 在任何提示产生前核对完整请求文档内容和版本，再比较标签、位置和实际类型身份；空区域也不得放过文档版本冲突。准备中的同一绑定提示请求同时捕获类型与参数开关，在原账本内生成独立 JSON，并以有界稳定归并排序按位置和提示种类发布；任一步失败释放两域准备而不发布部分结果。公开 inlay 对完整效果证明的要求保持。



此子集的Windows源码VM、native、混合条目及Checked重载按独立预期验证两模块字符串程序，输出为`red\nblue\n2\ngreen\nblue\ngreen\n3\n`；实例隔离、结果寿命、初始化越界粘滞与分配失败物理释放另有断言。输出golden不替代OOM、retain、工作预算或全量sanitizer门。完整批次资格仍要求受影响目标重建、回归、合同和sanitizer门；本节不声明这些完整门或macOS已通过。

其余13个Array成员以及尚未接通的capacity、切片、ptr/mutPtr和iterator方法族仍须分别准入；不因已有recipe的冻结而自动完成。完整move、用户结构体族、跨Program结构导入、stdlib Checked/native包发布及旧链最终删除不由本节完成。源码Array for-in沿既有拥有式快照合同，不能视为iterator API资格。唯一现行协议仍由§17.6的实现常量定义，无旧reader或兼容接口；本节合同同步不宣称完整安全或全回归通过。

### 17.27 浮点四则与 typed 输出

ADD/SUB/MUL/DIV_FLOAT 在历史引入时编号70–73、OP_COUNT为74；现行opcode编号以唯一实现表为准。stage mask为7，两个输入及结果为同一具体f32/f64，其他字段为零。唯一Checked语义、schema及值/调用/Program版本由§17.6的实现常量定义；新增准入规则拒绝旧语义包，既有值与调用布局不变。普通泛型必须在定义处取得具体数值证明，特化与复验不授予额外权限。源码四则和复合赋值沿既有求值/提交顺序，f32/f64混合先精确宽化，typed整数与浮点混合、浮点余数和位运算拒绝。

现役 F64 的 LIR→C 直接生成 double 四则、比较和负号，寄存器 VM 执行同样的硬件运算；两端禁止 FMA 或重排，程序入口须为 nearest-even 且保留次正规数。执行器不主动改舍入/FTZ/DAZ 控制，不逐运算保存或恢复异常标志，也不逐运算规范化 NaN。有限结果、subnormal、负零和溢出无穷按原精度舍入；零除零、无穷除无穷、零乘无穷、异号无穷相加和 NaN 输入产生 NaN，但其符号和载荷未指定。有限非零数除零为带符号无穷，不是整数除零 fault。CTFE 在硬件浮点合同之外继续使用整数位内核，保留其 canonical NaN 黄金数据；这不恢复运行热路的软件运算。

PRINT/OUTPUT按§17.24接受合法运行f32/f64值，包括全部f64 NaN payload；所有NaN文本仍为`nan`，不会修改输入位型。有限非零数使用原精度最少有效数字往返十进制：同长度候选选最接近者，精确中点取末位偶数，不通过先宽化f32决定格式。最短系数无尾零；十进制指数k在[-4,16)时用普通形式，整数结果加`.0`；其他值用一位整数部分、小写`e`、显式指数正负号且无冗余指数零。特殊值固定`nan`、`inf`、`-inf`、`0.0`、`-0.0`。全部ASCII、固定整数空间、无堆分配；单值32字节缓冲包含终止符足够。宿主locale、舍入模式及异常标志不影响结果。

输出仍先完成所有参数求值，再验证预算、渲染整组并一次发布；失败不发布半组，沿用OUTPUT_ERROR和清理责任。上述合同不代表完整源码、默认产品、安全或跨平台资格已通过；这些必须由重建后的独立VM/native/包消费者/混合程序、所有权与物理释放、失败注入和批次门逐项证明。

### 17.28 Class 字段定义证明与 Unit 模块槽

普通 class 的 T 字段在真实声明 owner 下按既有可复制/保存前提检查，不增加 Scalar、Copyable 或 Sendable 条件。内联与 where 条件保留为同一条件表示；定义处符号字段留在 Checked，实例替换完整有序实参、复验来源后再 Lowered。闭合载体能力与泛型证明分开，未实现载体不伪装成约束失败。显式 final 根 class 的构造、private/const、must/may 和 no_suspend 规则继续适用。class 是身份复制边界，字段 GET 产生拥有式逻辑快照，整体 SET 为所有相同身份的引用可见。

Unit 模块声明有真实 owner、slot ordinal、known 类型、mutability 和发布位。Unit INIT/STORE 的唯一编码有零 value operand，两 args 都为零；LOAD 仍执行发布与权限检查，不产生 payload SSA/frame。RHS 效应、yield、throw 与清理执行一次，成功才发布；const initializer 一次规则、mutable root 规则、失败粘滞和逆序回收不变。推断的 `const x = Coro.yield()`、显式 `const x:()` 和默认 `var x:()`在本族准入，`const x:i64 = Coro.yield()`拒绝。Unit marker 的 Sendable 证明不顺带开放普通参数或泛型保存。

### 17.29 有限内联 class 字段与物理所有权

本族仅准入无循环的 inline struct/enum 字段图，叶子为现有数值/bool/string 和 Array<i64>/Array<string>。闭合字段图通过同一有界能力遍历；Source 完整收集字段后检查，真实临时 scratch 退款，work 累计扣减。普通 T 的合法语言域不缩减；未 reify 的泛型 inline 字段、nested Array、callable/Cell/Error、class 引用图、资源和视图仍是明确的未实现边界。

GET 的唯一四参数 runtime 接口显式接收实际 arena、work/scratch 和可选分配域。scalar/string/Array handle 纯读不分配，保留的 metadata 可在 Program/Instance 销毁后使用；inline 快照物化需要调用方 live domain，新字节记在该域，已有叶子仍向原 backing owner 退款，不授执行权限。SET 使用同一拥有式事务准备机制，完成所有可失败步骤后，在无可观察中间态的提交区释放旧字节并发布新值；失败保留字段、别名和旧快照。NEW 不发布部分 this。对象创建时预留释放帧，drop 对实际活动 enum payload 迭代释放、零新分配，退款至真实 owner。该无环子集不证明完整 L0/weak/L2 残余图回收。

唯一当前协议由§17.6实现常量定义；旧 value target、旧有效摘要 Checked 包及同 Program 的旧 embedded proof 必须由实际 seal/read 拒绝，不保留旧 GET、别名或第二 reader。独立 VM/native/packet/mixed 预期、真实旧缓存、逐 OOM、拥有结果寿命、物理释放和完整适用安全须分别验证；本节不声明完整语言、stdlib 同源配对发布、默认产品或跨平台资格通过。

### 17.30 无入口 Checked Library 与真实导入

编译期 Module 显式携带 PROGRAM/LIBRARY kind，不能从 entry 哨兵推断权限。Library 保留真实声明、初始化函数、imports 和定义处约束检查，从 inventory 起不分配用户 entry；它可以拥有式检查、复验、序列化和读入，但不得直接特化为可执行 Program、Lowered 或 seal。链接后的 PROGRAM 必须有真实合法 root/entry，普通实例化仍在 Checked 上完成并复验、在不可变 Program 封存前结束。每个 wire module（包括 provenance）编码实际 kind，未知 kind、Library 假 entry、Program 缺 entry 和旧格式全部拒绝；不保留第二 reader 或 fake entry。

编译器借用的 opaque catalog 独立拥有已检查库体，完整包摘要、真实 resolver authority、canonical/logical 身份和 source locator 必须匹配。表示在图节点发现时绑定一次，已存在 SOURCE 不能因导入被改成 CHECKED_LIBRARY；匹配的坏库不得回退 AST。未匹配导入继续普通 Source 解析。查询导出事实不授调用权限；私有调用仍按真实声明 owner 拒绝。最终首次 owned Checked 深复制全部所需事实，原 SourceResult/Session/graph/catalog 销毁后仍可复验并执行，不允许用重新解析库源码补能力。

唯一 remapper 先预留全部已使用的目标身份，再复制 body 并重定位 CALL；真实 initializer 可位于输入函数数组任意位置。临时映射按实际 scratch 预留，成功、OOM、work 耗尽或 copy 失败均释放退款；每元素累计 work，永久 body/name 按 metadata 收费。唯一 reader 的 header、摘要、payload 解码和普通复验共同消耗累计 work，连续读取或恶意有效摘要前缀失败也不得重置余额；owned metadata 按唯一发布表示收费，临时 scratch 退出退款。此 reader 合同不声明 Source 所有阶段预算已经统一。

Source 构建上下文的 metadata_bytes 是唯一真实剩余余额：SourceMemory 的完整 header/payload、保留的声明 manifest、Library/implementation 复验及 query 快照复制使用同一余额；成功拥有存储即扣减，不再以另一累计 allocated 计数相减。失败不得用无符号下溢恢复额度或继续越额分配。临时 Source arena 提前释放不返还累计 metadata 费用；已有 scratch 临时映射退款政策不变。最终 Built→Checked 检查仍采用独立阶段预算，整个 Source 多阶段累计预算尚未完成，不以此修复宣称统一。

首个库导入实现边界为同目录 file-backed script authority、单模块、零参数 Unit/i64 和 CONST_INT/ADD_INT/CALL/RETURN；尚未接线的表明确拒绝，不收窄语言的合法泛型、nominal、接口、默认参数或 export const。完整 canonical remap、声明/default helper 事实、公开 const 权限、包认证、stdlib 同源 Checked/native 配对及缓存命中/miss仍须同一管线实现和独立验证。有限导入闭环的 Source/packet/native/mixed、实例、逐 OOM、物理释放及真实旧身份拒绝，不代替完整语言、安全或产品资格。


### 17.31 参数默认值的Checked目的关系

参数默认值在原始Built/Checked的唯一拥有式DefaultTable中记录真实owner、完整形参序数和helper身份；不从名字、Source私有ID数组、query或导出顺序推断。所有记录和未调用默认体在声明作用域检查。helper零runtime参数、非export/entry/init/cleanup，持有owner同构的完整nominal-parent加method-own参数/约束和精确形参结果类型；作用域可引用声明方私有名称，不能继承构造/清理或body效应承诺。helper内部合法defer子函数仍遵守普通清理来源。

Built/Checked的CALL_DEFAULT和INVOKE_DEFAULT先检查caller对owner的完整约束、模块/成员及构造权限，再按owner/ordinal从表解析helper；普通CALL/INVOKE/FUNCTION_REF不能直接获得helper权限。存在局部错误处理时，默认计算使用INVOKE_DEFAULT及普通成功/错误continuation、结果/错误投影和拥有式清理；错误不得绕过catch，也不能因调用owner成功而被吞掉。CALL_DEFAULT的targets保存owner/ordinal，INVOKE_DEFAULT的args保存同一声明元数据、targets保存真实CFG边；元数据不是SSA操作数。两者均无runtime实参、immediate为0，保留完整泛型向量及精确形参结果类型。所有现有本地自由函数、static、READ、构造器及泛型默认族原子迁移，导入首族的有限接受域不降低本地语言合同。

特化使用现有Checked实例收集及逐指令Origin来源，将CALL_DEFAULT仅变为普通CALL、INVOKE_DEFAULT仅变为普通INVOKE，清除目的元数据并独立复验；错误边及投影身份保持不变。特化Checked/Lowered不保留第二实例默认表，唯一原表深拥有于provenance.source；按相同caller/instruction位置重算owner/ordinal/helper和完整参数向量，精确验证对应操作和CFG边，不接受同签名替代、角色标签或存在任意provenance的权限豁免。局部catch沿错误continuation推导，不能按普通CALL直接逃逸汇总。全显式调用的generic owner不为表存在强制实例化未使用helper。原始有defaults的闭合模块也走同一特化管线；Lowered拒绝残留目的操作，runtime没有另一默认值解释器。

表、wire、clone、来源和canonical remap统一计实际metadata/scratch/work并在失败不发布；只在Program封存前完成普通实例化。新格式包含每个module及嵌套来源的默认记录，旧格式拒绝。实际单一schema/semantic及runtime ABI由§17.6所述实现常量承担；新增编译期表或操作不机械增加公开runtime ABI，但同ABI旧mandatory proof仍须在真实消费者拒绝。完整能力只有新鲜VM/native独立预期、来源销毁后寿命、每个真实故障点/物理释放和批次资格通过才成立。

### 17.32 多输入 Checked Catalog 与库字符串

有限库导入沿§17.30的同一Catalog、reader和Source remapper扩展，不能建立第二链接或运行路径。唯一构造接口为xr_xir_compile_library_catalog_new(context,inputs,size_t count,output)，替换旧单输入签名；唯一资源视图为xr_xir_compile_library_catalog_resources(catalog,size_t *count)，删除旧单资源接口。构造要求output、非NULL inputs及count>0，失败保持output；没有库由SourceRequest的NULL catalog表示，不分配空拥有对象。视图要求非NULL count，先写0；NULL catalog返回NULL，成功借用真实连续只读数组至catalog_free。count=NULL返回NULL。Catalog独立拥有每个Checked artifact和全部身份字符串，不借输入包、输入结构或调用方文本；资源数组和artifact owner数组分别零初始化并按真实存储收费，任何部分前缀失败均完整销毁，全部成功后只发布一次。

每个input仍是独立无依赖的单模块SCRIPT Library和单leaf逻辑路径。真实authority、完整包SHA、既有canonical身份算法及声明身份必须一致；相同canonical无论内容相同或不同、authority或physical root相同或不同均BAD_STRUCTURE，不去重、不选择首尾、不另造(canonical,root)键。不同canonical可共享authority，实际resolver仍逐次验证精确authority，匹配坏库不回退AST。多个input不表示已实现Library间依赖、包认证、泛型或完整声明链接。

构造只建立一次实际remaining预算。count存储的乘法/加法溢出、metadata容量及count<=remaining.work先于任何input解引用；container、两个数组、真实文本、每input hash、read_remaining、shape和重复检测累计消费同一余额，不逐项重置或双扣reader拥有存储。每input访问和每重复候选比较至少收费1；实际所比较的字节另按字节收费，允许有界pairwise扫描但不得有无收费二次循环。临时scratch所有出口释放退款，累计work/metadata不退款。成功输出是全体原子发布，不存在部分Catalog。

有限Catalog准入STRING与现有i64形参、Unit/i64/STRING结果，在原CONST_INT/ADD_INT/CALL/CALL_DEFAULT/RETURN集合中仅增加既有CONST_STRING/CONCAT_STRING。Unit形参、构造类型、泛型、slots、implementation、provenance和依赖仍属于未接线域；本片不顺带准入INVOKE_DEFAULT或错误CFG，也不收窄语言的完整合法集合。所有定义、未使用literal、私有/default helper仍由普通Checked验证器检查；普通调用与默认目的权限保持§17.31。既有literal长度wire、STRING指令和runtime语义不变，没有新增proof权限事实或runtime载荷；保持唯一Checked21/53与Program25/Value15/Call19。若实现暴露真实语义或布局变更，须先重新分析并冻结，不能机械沿用该结论。

Source用唯一不发recipe的source_literal_append(ctx,node,bytes,length,&id)管理既有literal表；本地AST和已经拥有的enum文字保持原借用寿命，原source_string_literal仅append后发原CONST_STRING。非法长度、count、非空NULL及增长溢出先拒绝；合法append收费1，vector增长搬运按实际旧count收费，容量保持首次16/其后倍增；失败不发布count或ID。导入每个非空literal先按精确length在SourceMemory拥有并按length计copy work，再append；空literal为NULL/0，不分配payload，不使用strlen、终止符或内容去重。metadata经§17.30真实余额扣完整header/payload，不恢复allocated影子账本；Source提前释放不退累计metadata，Query无runtime literal表也不新增权限接口。

同一SourceLibraryMap记录literal_begin/count，按原库顺序追加无去重区间。CONST_STRING原ID须非负且先小于该库自己的count，再经溢出检查加入目标begin；最终merged表中的合法位置不能挽救原库越界ID。CONCAT_STRING仍使用SSA操作数，CALL_DEFAULT沿唯一function/default映射。原函数scratch map全部出口退款，next_function只在整库复制成功后提交，部分builder不得发布Checked；普通语义失败的query snapshot遵守既有complete合同，不能笼统要求全部snapshot为NULL。

资格须包含两个真实库各自literal0且字节不同、反转Catalog输入顺序后的固定结果、默认与显式STRING、私有helper拒绝、原OwnedChecked在所有producer销毁后执行、Source/独立packet VM/真实native/mixed、双Instance、Program销毁后按length读取拥有结果及最终physical0。低层空、UTF8与a\0b三字节literal须四消费者保真，源码parser的NUL拒绝保持原规则，不能当新源码语法。独立手工包与双层有效重hash攻击覆盖原ID越界但merged合法、unused坏UTF8、长度/计数溢出、身份/authority/摘要及重复canonical；逐新真实OOM、第二库失败释放首库、累计预算exact/minus1及scratch退款均验证。保留既有全部默认/来源/预算/故障测试。本有限增量不替代可变库状态隔离、stdlib配对cache命中/miss、完整产品安全或最终旧链删除。

### 17.33 有限 typed 值相等

唯一 Checked57/wire22 承载本有限域；完整相等声明族及公开CLI迁移仍未完成。Equal 使用已有
marker:u32 的 bit4，ordinary TYPE 的定义处证明、inline/where 合取及来源复验均适用。
首域仅 bool、八整数、f32/f64、string 和递归 Array<D>；其余域继续明确拒绝且目标保持OPEN。
同T的 ==、!= 与真实 Core assertEqual<T: Equal> 使用同一 typed 关系。EQUAL=117、
OP_COUNT=118、stage mask7、两个 VALUE 操作数及 BOOL 结果；immediate仅0(EQ)/1(NE)，
其它闲置字段为零。NE 仅在成功比较后反转同一结果。旧56及更早重hash包在body分配前拒绝。

FLOAT保持IEEE NaN不等与正负零相等；STRING比较完整length/bytes；Array按length/索引
逐叶比较，相同指针或共享backing不能绕过NaN。比较用有预算显式DFS，无C递归或深度截断false。
唯一 typed helper 由 VM/native 共同消费，borrowed输入不copy/drop，只有OK才发布bool；
BAD_ARGUMENT/OOM/LIMIT保持output和输入owner，所有出口归还真实scratch/domain分配。
STRING字节、Array元素和扩容工作累计计费，超限不能当作不等或assertPanics成功。

Source/Owned query/clone、默认helper、Library、writer/reader、Checked特化与Lowered复验
携带同一约束身份。不得借旧Equatable、boxed值adapter、名字白名单或第二executor准入。
本族不增加公开Value/Program字段；当前Value16/Call21/Program26由§17.6与§17.34定义，仍须真实fresh布局/provider拒绝和生成C验证。
资格须含独立完整包与valid-rehash、无约束未调用定义、同名用户接口、NaN共享backing、
NUL/深度257、逐实际OOM与exact/minus1、producer销毁/双Instance/physical退款、VM/native/mixed
分别固定预期及中央默认/ASan。原完整断言/容器/CLI、stdlib配对发布与完整安全保持OPEN。

### 17.34 Typed output与显式配置初始化

唯一XrXirOutputStatus为OK=0、OOM=1、LIMIT=2、OUTPUT_ERROR=3、BAD_ARGUMENT=4、BAD_ABI=5；renderer、byte sink及group provider返回同一封闭状态。完整group准备失败不得调用sink；成功最多调用一次，按真实length保留embedded NUL、UTF8、空print换行及长字符串。IO已写出的bytes不承诺回滚。未知status归为BAD_ARGUMENT，不允许bool转换丢失资源失败。

PRINT失败保留准确Call状态。WRITE_STREAM在合法已配置provider下将OK映为true、OUTPUT_ERROR映为false；缺provider仍为Call OUTPUT_ERROR，OOM/LIMIT/BAD_ARGUMENT/BAD_ABI不得映为false。取消保持既有优先级。资源失败不成为panic，不能被assertPanics消费为成功。

当前 Call ABI 只由 §17.6 的实现常量定义。Provider/Sink 先检查该 ABI 与 reserved=0；无 callback 只接受 canonical 全零。CallConfig/InstanceConfig 先检查现行 abi_version 和 exact struct_size，再读取其余字段。唯一 xr_xir_call_config_init(config,size) 与 xr_xir_instance_config_init(config,size) 返回 CallStatus，失败保留全部 output bytes。CallConfig 的 TimeProvider 由宿主借出，context 必须活到全部接收 Call/Instance 退休；Task 子 Call 从真实 parent 或 root 继承同一 provider。实际 SDK 的目标探针核对布局，单个 Windows 布局不能授予其它 target 资格。旧 entry 在 callback 前拒绝，退休 embedding 符号保持链接拒绝；重编旧对象不构成历史二进制证据。

Checked22/57、Value16和Program26保持各自实际合同；输出接口迁移不授Source/Target/SDK权限，不证明完整安全、默认stdlib缓存或最终旧链删除。VM/native独立预期、每个真实分配失败、准确状态、旧对象拒绝、producer寿命及物理释放分别验证。

### 17.35 平坦 Tuple 解构与模块整组发布

平坦 `var` / `const` 模式接受名字或 `_`、精确有序 arity、Unit 与 `(x,)` singleton；RHS 一次求值，全部字段投影和可变 Cell 准备完成后再发布局部名字，闭包捕获沿原 Cell/拥有合同。空模式只接受 Unit；全 discard 不产生绑定或 module group。字段类型和 Sendable/visibility/构造/执行资格沿真实类型与 Checked 定义处约束及特化复验，不能借 Tuple 扩大泛型 Unit 或被包装资源权限。嵌套/rest、数组/对象模式、spread、match 和叶注解在当前入口具体拒绝，继续承接原合法语言目标。

唯一新增操作 SLOT_GROUP_INIT 追加 ordinal145，当前 OP_COUNT146，旧 ordinal 不变。type=Unit；args0 为 operands 表 offset，args1=m 为非Unit payload数；immediate 高u32为 first_slot，低u32为 n 个连续实际bindings。n>0、整区间属于同模块、实际initializer、未发布、精确 n/m、类型与权限全部预验；unused字段为零，Unit项不占SSA/payload，也不准用伪值ID占位。outgoing layout 为 m。全部阶段使用同一操作，VM 与生成C调用唯一 xr_xir_instance_slot_group_init(view,first,n,compact_values,m)。

真实 Call allocation domain、scratch、值上限和有界work承担整组准备：私有owned表先取得全部准入/复制/持有与清理资源，再核 execution_status。任一失败或提交前取消释放全部准备且不产生 published slot或trace。不可失败的commit先写完整slots、flags/count/order，再开始trace；trace重入可见整组，首trace取消不回滚已提交绑定。清理不临时分配，按真实backing owner返还物理存储；初始化失败继续粘滞。

此操作的 Checked semantic 为65，wire25与 Value21/Call26/Program29结构未变；现行版本仍只由 §17.6 实现常量定义。旧完整25/64包必须header早拒且零分配，当前包由各族独立固定角色构造，旧64完整前像保留为历史拒例，不能以writer输出刷新oracle。新SDK helper须在同源165项（160源+5archive）recipe及真实五archive消费者复验，原345 ABI表达式和139对象职责不减少。完整资格保留 Checked forged-shape、独立VM/native/mixed预期、全部真实OOM/三轴、retain饱和、取消、producer/Program/Instance先drop与最终physical0；平坦子片不代替完整产品默认门、完整安全或最后旧链删除。

### 17.36 Checked Library 普通泛型导入

本节冻结下一导入族，实施与资格尚未完成。沿§17.30–17.32的唯一Catalog、reader和Source remapper接入普通自由泛型函数及私有函数闭包。库自身为单模块、无依赖，TYPE binder只使用现有内建marker约束（无接口见证）；形参/结果为已准入i64/string/bool、Unit结果或该函数binder，操作仍为Catalog已准入集合。无约束参数、显式/推断/转发、所有未使用定义均由普通定义处检查；Sendable不授算术、成员或构造能力。调用方的合法新用户类型可经其接收Checked类型池实例化，不能因库自身没有nominal表而仅允许标量实参。RESULT binder、库自身constructed/nominal、slots、implementation、provenance和依赖仍待实际映射，不开放未接线表或新操作。

真实initializer、普通/私有function先保留目标ID，再用同一SourceLibraryMap重定位CALL、CALL_DEFAULT和literal。每函数Generic的constraints、arguments、parameter_kinds及计数在接收账本深拥有；binder BASE+p保持声明局部序数，指令type_arguments范围归其接收function。块/SSA属于函数局部。SourceContext.has_generics、SourceFunction.generic_owner和query声明的generic count/constraints/kinds对应接收身份；自由函数没有generic_parent，查询不免检查或授访问权限。全部生产者销毁后仍须使用原owned Checked完成特化/复验→Lowered→Program封存，不补AST或运行时实例化。复制计实际metadata/work，所有scratch出口退款、整库成功才发布。实际wire/Checked结构语义或runtime ABI未变不机械涨版本；若暴露真实变更须先冻结并补独立拒例。

准入验收须含private generic helper、两个库binder0/function0、反转输入顺序及改变接收ordinal、显式/推断/转发、新用户类型、未使用坏定义和private外部调用拒绝，销毁producer后的VM/独立packet/真native及双Instance与owned结果。保留原library/string/output门及全部新真实OOM、三轴exact/minus1、取消、物理释放和适用安全。此有限族不宣称完整库状态/依赖、native缓存配对、安装分发或全产品完成。

### 17.37 Checked 标准库出版与普通执行

标准库只提供一份 Checked XIR 语义输入，包含声明、泛型定义、私有实现闭包、模块初始化、效果和所有权事实。当前出版族为 io/output 与 time，不代表其余标准库族已获资格。库模板是经过验证的输入，不是可执行 Program 授权。Catalog 在调用方累计资源账本下验证完整 Checked body、规范模块身份和依赖；字节摘要不能代替语义复验。Catalog 深拥有物理根，输入和 Source 生产者销毁后仍有效。缺失或畸形的 advertised 输入拒绝，不回退到 Source。

Checked producer 只进行 Source 检查与 Checked 编码，不依赖 CGen、native 编译、object 清单或 runtime SDK；构建 producer 可执行文件本身仍需要支持的宿主 C 工具链。嵌入的不可变 Checked 字节和独立组件 manifest 不包含机器码回调。CLI、LSP、VM、AOT 独立于 native 代码取得同一 Catalog 输入。VM 对可达实例特化、复验、Lower 后按普通不可变 Program seal 接收，不查找或替换标准库函数为 cached native entries，执行期不需要 C 编译器。AOT 将库与用户 XIR 共同交给普通 C backend 编译。

删除标准库 native registry、matching factory、cache lease、配对 build identity、object/C 镜像及缓存专用 seal API；不保留兼容 flag、空缓存或第二执行路径。普通 native 函数、双向 VM/native mixed、共同 Value/Call/Program/Instance、可恢复 ABI、CGen、必要平台 host 和独立验证的 runtime SDK 保留。SDK 的实际 target/profile/ABI 及生成 native 代码准入仍有各自拒绝边界。

Core 只安装 Checked 组件及精确 module/length/digest manifest。SDK 组件独立验证 target、ABI、Source 和 archive manifest；SDK-only 安装不要求标准库配对。组件及规范相对路径在出版前拒绝畸形输入；验证失败保全已有 manifest。真实 Core/SDK/full 安装、搬移、无源码 VM/AOT、用户新泛型类型及缺失/损坏组件需要独立测试。完整标准库交付与删除当前已支持族的缓存是不同完成责任。

保留独立输出预期：stdout 为 out\0 后接 U+4E2D 的七个字节，stderr 为 err! 四个字节及空输入；保留两 Instance、四种 provider 结果、导入 leaf 与用户 wrapper、同名用户声明、producer death、escaped Function/result 寿命和物理释放。只退役 cache match/lease/object-pair 断言。每个实际 preparation、bind/seal 分配故障，资源三轴 exact/minus1、不补账本的 retry、失败保全 take 和零分配 cleanup 仍由普通路径覆盖。W1–W4、可移植 C11、适用 provider/sanitizer 门及既有 generic/library/output 责任全部保留。

当前出版保存io/output的私有路由函数，以及time的三项私有缩放常量、全部八项公开函数和真实initializer。CLOCK_NANOS、UTC_OFFSET_AT与TIMER_AFTER_MS沿普通已验证操作导入，保留时钟种类、计时器悬挂效果和模块槽重定位；不引入本机回调缓存。bare `import time`先按精确authority及logical path选Catalog，源文件损坏或不存在不改变该闭包。源码私有var禁令与322 P1–P3完整退出要求不变。codegen的优化屏障身份尚未由此发布。

Checked安装清单唯一采用schema2：每个components条目含role、path、module_identity、length、sha256。各条目的身份和相对路径唯一，旧schema1、空清单、非canonical身份、重复条目、缺文件及错误摘要拒绝；清单最后原子发布。多组件构造共享累计资源账本，临时数组与已接收产物在失败时释放，既有输出保全。

### 17.38 共同根执行流事实与原因查询

在已完整验证的Checked/Lowered上，同一owned XrXirEffects推导每函数独立的requires_root与unresolved。两项可同时为真；缺字段、推导失败或空初始化不是NONE证明。mutable模块槽读写/PLACE及真实module initializer产生根要求；const读/PLACE在真实定义上下文证明Sendable，不满足产生根要求，OOM/预算失败原样拒绝。初始化group的first slot按既有high32编码读取。库var和库非Sendable const当前禁令保留。

复用唯一反向执行图传播CALL/INVOKE、真实default helper及已注册cleanup，cleanup只传播根事实而不改变既有控制效果规则。间接/requirement调用读取真实callable闭合上界，NO_SUSPEND与根权限完全独立。FUNCTION_REF不执行目标body；局部var/cell不因可变自动产生根要求。GO child不是父方普通调用边，父方实参准备的真实普通执行仍计入父方。未分类执行op拒绝；普通运行期路径取保守并集，不依赖优化删除。

查询返回同summary拥有的事实和两条独立最短numeric原因链；生产artifact死亡后仍有效，直到summary释放。局部原因distance0，CALL/cleanup步的callee distance严格下降；等距按真实instruction/callee/cause/slot身份排序，不靠邻接顺序。全部求解/原因/类型证明共享累计资源账本，失败不发布半摘要，occupied输出不覆盖。无参数化布尔图为O(I+F+C)，类型证明和高阶变量成本另外计费。本查询合同不改变wire/opcode/ABI，不代表GO消费者、函数值参数上界、执行身份或库var保护已完成。

GO消费者从同一summary的已闭合root事实取得权限，不再逐槽或按indirect种类重复推导；known root或unresolved均拒绝，二者并存时诊断优先known root且不丢两条原因。当前SLOT_PLACE借用形状限制独立传播，Sendable const的root NONE不解除该尚未资格的限制；其失败不得伪报root/unknown。角色、参数/结果及捕获Sendable、Task错误和所有类型/所有权/可见性规则保持独立，GO父实参准备仍在父方执行。Source区分需要当前实例根执行流与缺少worker效果证明；本片只保留既有函数层定位，完整用户函数/变量原因载荷与精确GO表达式位置继续未完成。

拥有式原因链复制接口从同一效果owner复制known与unresolved两条有限numeric链；facts与steps只借用独立trace自身，效果summary、Checked/Lowered产物及原生产者释放后仍可读取。有效NONE可得到拥有式空链。copy要求相同实际资源owner和空输出，先拒非法参数，累计预算预准入后原子发布；OOM/预算失败清理临时owner且保留已收费。free不再分配或格式化，最后实际资源引用与物理计数归零。该接口不增加wire或runtime ABI，不是完整Source名称、来源与GO位置诊断。

闭合callable沿现有u32 flags保存根效果上界：NO_SUSPEND=1、ROOT_NONE=2、ROOT_REQUIRED=4、ROOT_UNRESOLVED=8；根mask仅2/4/8/12合法，12保留requires_root与unresolved两事实。旧0/1、NONE与其它根位组合、未知位拒绝。普通显式fn默认UNKNOWN，不把NO_SUSPEND当NONE。身份包括完整flags及全部嵌套签名；仅最外层允许弱化，参数类型/模式、result与嵌套身份不变。NONE可进入NONE/ROOT/UNKNOWN/mixed，ROOT可进入ROOT/UNKNOWN/mixed，UNKNOWN或mixed仅可进入UNKNOWN/mixed。NO_SUSPEND只能保留或丢弃。失精度后不根据目标地址恢复权限。join独立并集两根事实、NONE中性，只有两边都有NO_SUSPEND才保留该位。

FUNCTION_REF构造不执行body，但其广告上界必须覆盖目标的同owner真实body事实；未使用的ref同样验真。每个真实interface implementation body也必须满足原requirement上界，不能靠接收上下文授予承诺。共同Checker在完整结构/类型/约束/访问验证后使用同一execution图验root上界及GO义务。ordinary refs的精准producer后继使用不可发布的owned prepared owner，精确绑定已验证Module及拥有式INFERRED/FIXED value-flow；固定显式fn边界不能被猜目标精化，未知依赖保守UNKNOWN。有限worklist闭合并重新普通复验前，prepared状态不构成Checked或NONE证明；没有skip_go、unchecked公共入口或第二产品管线。Source recipe/AST死亡后不能借用其指针。

这一flags语义采用唯一Checked semantic70，schema25的既有u32字段形状不变；公开Value22/Call28/Program29字段和布局不变。旧semantic69及旧0/1callable拒绝，不双读。SDK source fingerprint、独立stdlib Checked组件和消费者向量必须按真实资格更新。这里只冻结closed上界基础；Source精准refs、sealed Program真实entry上界准入、实际child indirect执行、有限参数公式、完整library types映射、用户完整原因链与library状态保护分别仍须实现验证。

普通引用准备与闭合：Source 在 region recipes 释放前拥有式记录 INFERRED/FIXED 值流身份。普通 direct ref 与 closure 在既有 Effects owner 上按真实目标闭合；显式 callable 参数、注解、结果及转换上下文保持固定上界。暂态 UNKNOWN 相等不能消除边界：私有 COPY 保留身份，闭合后有差异时转为唯一 FUNCTION_WEAKEN。私有结构/SSA/约束/可见性准备不产生 Checked，闭合后共同完整 Checker 对源与独立拥有式副本执行全部效果及权限义务，只发布该副本。

COPY/PHI/local Cell、闭合 capture、Nullable 包装、只读 Tuple/Array 构造和投影同步身份。PHI 和同元素 Array 的外层 callable 输入按唯一弱化规则归一化，根两事实分别求闭合。固定复合的嵌套身份不能协变；无法表达嵌套弱化的共享、元素变更或 Nullable 分支合流保守保留上界或拒绝，有限高阶依赖及容器别名流后继仍未完成。NO_SUSPEND、GO 借用形状、错误和 Sendable 义务独立保留。准备、闭合及查询复制共用原有限资源账本，不增加 wire 字段、schema、semantic 或公开 ABI。这一实现候选仍须鲜编和两配置资源、安全资格；runtime 许可与 VM/native 执行资格未由此取得。

callable 的真实目标与 opaque 广告可同时存在；opaque 仅在实际来源穷尽时可从 Error unknown 中消除。有限证据的来源义务包括全部实参、复制/PHI 输入、局部写入、完整调用 key 对应的全部目标，以及每个真实 RETURN 出口；每项正依赖的 rank 严格下降，未扎根循环和删除全部完备事实均拒绝。声明根形参仍表示外部来源，固定边界或 FUNCTION_WEAKEN 不授予精确身份。接收方从当前拥有式 Input 与同一有限关系检查闭包和正支持，不从旧 coverage rank 恢复权限。返回值与形参的旧持久 coverage 字段、独立 rank 求解及接收重放均已删除；Error 的来源穷尽查询直接消费同一有限关系，最后回调后仍完整验证该关系。捕获 callable 的每一列包含独立的完备性事实，空列也必须证明全部来源，不能把空描述符当成没有隐藏环境；callee 身份不能替代列证明。返回闭包保留实际嵌套列，并以该列自己的声明形参检查类型。未发布构造区从同一有限 Error 事实的当前几何读取 Error 行、throws 与 Task Error 权限候选；最后回调后，独立接收谓词验证完整闭包、正支持及全部投影对应后才发布。已发布 effects 不再取得构造写能力。producer 发现记录只归 Workspace，在有限证据接收前实际释放；Final 不保留旧 producer 表，发布后返回来源与捕获列从同一有限关系读取，读者不能恢复构造能力。Class 发现行及其返回 mask/rank 也仅归 Workspace，在有限关系构造后、封存投影前实际释放；Final 不保留旧 Class 库存。编译与运行时 Class 查询从同一有限关系读取，Cell 终端仍检查真实 ROOT 贡献及对应 witness，不能因删除旧 Class 重放而删除终端验证。primitive ROOT 贡献和终端 witness 共同从当前 owned Input 读取；Input 与 Final 不保存预计算的局部 ROOT seed 行，构造发现期暂存只属于 Workspace，在有限证明构造前清空并释放。封存读者不再重算 callable 来源固定点或返回来源重放；Error 与 deferred 对应检查直接投影同一有限关系到当次 scratch，且不保存或查询 constructor certified 身份位。Class/Cell 终端仅借当前 head、basis 与共同 Cell 证据。scratch 分配前只计算有界尺寸，分配后重新核实际 Input、key、命名空间计数与数组几何；当次视图不代替最后回调后的完整语义验证。完整来源构造仅在同一无回调区间借用当前 Input 与 head；可能增长事实关系前丢弃视图，之后重新验证实际 Input 与 Final 的几何，调用结束不保留栈地址。局部 Control 种子不缓存到 Input。构造与接收共用当前 opcode 与实际 callable 签名的只读原语；构造在完整 canonical run 遍历中写入私有结果行，接收逐条检查真实种子、调用边与有限支撑。Source 与 Input 的完整物理对应仍是必要条件，但两者一致不能替代 Final 的独立效果证据。有限 Error 方程构造与接收在同一无回调区间借用当前 Input 几何，不保存语义结论。事实缓冲区满时先完整退出方程遍历，再使视图失效并增长；分配后重新核对当前范围，释放旧事实前清空构造字段，释放回调后重新核对范围并在后续遍历打开新视图。全部闭包方程和严格下降的有限支撑检查仍适用。完整高阶/泛型族、全部效果验证与旧求解器退役仍未完成。

ROOT primitive 对不可变 constructed slot 的标记查询使用当次只增容量 scratch。类型、泛型约束、接口闭包、投影字段和 Sendable 仍由原完整谓词检查。尝试期间只能认领或逻辑释放已有 buffer，不触发 allocator/release 回调；缺容量时完整退出全部 head/run/descriptor 借用，再增长并重新核当前 Input 及函数 namespace，重试从空证明状态开始。容量不保存 domain 指针或语义判定，失败不写输出且费用不退。真实释放之后仍须核当前几何；这不代替最后释放回调后的完整语义 ROOT RHS、一般 V 或 typed allocation identity 证明，这些责任仍未完成。

### 17.39 有界 CTFE 的标量局部存储与短路

编译期执行以完整复验的 Lowered 为输入；bool/integer 普通函数的整个可达直接调用闭包先准入，再执行。SCALAR_LOCAL_NEW、SCALAR_LOCAL_READ 和 SCALAR_LOCAL_WRITE 使用与 VM 相同的 scalar step 和目标帧偏移；写操作产生 Unit 并继续顺序执行，不是控制流终结。读/写按实际帧访问收费，原 steps、全栈 depth/frame bytes、output bytes 和编译作业累计账本保持；callee 不重置预算，失败不退款并保全规范 Unit 输出。

Source 的 &&/|| 在该局部存储上保留短路语义，经原 Checked→特化复验→Lowered CTFE 求值，再独立重放完整 Source 并检查普通常量 recipe。未执行的纯算术错误分支可以跳过；未执行分支中可达 I/O 仍使整个闭包不准入。根权限或 effect=NONE 不授予确定性。

本节不准入普通 var 生成的拥有型 Cell、owned/path 操作、聚合/字符串导出、未知函数值或 native/Instance 执行；它们需要各自实际类型、生命周期与费用接口及独立资格，不从栈内标量存储外推。

### 17.40 CTFE有界CFG回边与声明身份接收

leaf CTFE接受经过完整Lowered复验的标量CFG回边；PHI在共同scalar edge核中按前驱选择并行复制。整个执行共享原steps/watchdog和编译账本：回边不重置或退还费用，非终结循环在有限steps耗尽时拒绝并保全规范Unit输出。实际Phi前驱、target、offset和签名仍由完整复验检查，执行器不按block ordinal推断可终结性。

CTFE要求实际普通函数声明身份。结构合法但没有declarations/functions表的Lowered不能授予执行资格；leaf/direct-call入口分别拒绝为NOT_LEAF/NOT_SUPPORTED，并保留输出和已消费费用。Module initializer、nominal/cleanup owner、实际不支持的操作及可达I/O仍逐项拒绝，root或effect标志不授予确定性。leaf保持无CALL边界，有限调用使用独立全闭包接收入口。

### 17.41 CTFE的规范Unit返回与普通Source重放

没有值参数的普通Unit结果函数可进入CTFE的实际闭包准入；其Unit RETURN保留零type/reserved/payload，目标逻辑输出大小为零。Unit返回没有SSA存储槽，子调用返回不得向该槽写入；调用者的标量参数与已活跃值保持。Unit不作为普通值参数开放，入口仍按实际类型和完整Lowered身份复验。

Source的Unit comptime结果经同一有限CTFE管线接收，再独立重放为普通Unit表达式，保留站点匹配、覆盖和规范结果验证。空块或末尾为普通语句的块产生Unit，拥有型局部状态继续依赖实际值域接点；comptime块不授予从外围函数非局部return的许可。I/O、非终结循环及不可接收的实际操作仍分别按闭包准入或预算规则拒绝，失败输出和原编译账本保持。

### 17.42 有界CTFE的Rune值与普通Source常量

Rune与bool/integer共同进入实际标量参数、返回、局部存储和直接调用闭包准入。CONST_RUNE、INTEGER_TO_RUNE、RUNE_TO_INTEGER使用已有共同执行核；Rune相等比较验证两边完整Unicode标量后比较码点，不把Rune解释为整数类型或宿主字符。合法范围为0..0x10ffff，排除0xd800..0xdfff；非法Rune输入拒绝为BAD_ARGUMENT，整数转Rune越界拒绝为NUMERIC_RANGE，失败保留规范Unit输出。CONVERT_NUMBER仍只准入整数之间转换，不由Rune开放浮点。

导出大小由规范目标layout确定，Rune为4字节，output_bytes=3拒绝；不使用宿主载体sizeof或UTF-8长度决定预算。Source通过实际Checked/特化复验/Lowered计算后，在独立完整重放中写入普通CONST_RUNE recipe，保持完整站点、类型、规范值和覆盖验证。嵌套comptime和普通Rune调用不绕过闭包准入；原steps/depth/frame/output上限、同一累计编译账本、真实物理OOM和最后owner释放责任不变。本族不授予managed聚合、字符串、未知函数值或运行期fallback资格。

### 17.43 原编译账本上的私有Cell执行与Unit尾赋值

CTFE在整个实际调用闭包准入后，允许函数帧内的Cell<Unit/bool/integer/Rune>。普通var的CELL_NEW/READ/WRITE、懒构造CELL_LOCAL_WRITE和LOCAL_UNINIT使用既有真实Value操作；类型元数据独立复制进编译TypeArena，值存储经原XrCompileResources支持的Domain分配。所有分配、复制、遍历与Domain work保持同一累计账本和真实物理FI；局部接收fuel只限制一次标量检查，不复制、重置或返还编译预算。无Cell操作的原标量入口不创建该Domain/arena。

实际owned offsets在正常返回、子帧返回、步数/预算/OOM/算术失败中全部释放。帧建立预付其清理offset扫描费用；清理不依赖剩余执行预算，也不分配。每次Cell访问验证同一私有Domain，参数仍限bool/integer/Rune，导出仍限规范Unit/bool/integer/Rune结果，不接收外部Cell、ref借用、模块状态或任意拥有值。类型、前驱/PHI、target、身份、签名、可达I/O、depth/steps/activation bytes及原输出上限继续全量复验，不从root/effect标志授予纯度，不调用Instance/native/fallback。

Unit块的最后赋值可带普通表达式的内部编号，但helper的Unit RETURN必须使用零编号，不构造Unit SSA槽或传递该编号。Source仍完整独立重放、核对站点与规范值并重新Checker接收；私有Cell执行只导出实际标量/Unit结果。本族不授予Cell/聚合/字符串导出、函数值、清理函数或挂起资格。

### 17.44 CTFE字符串拥有型导出与独立Source接收

String参数、结果及Cell<String>使用实际Value/TypeArena和原compiler Domain。外部字符串参数先按完整UTF-8字节复制为本编译账本上的独立快照；内部调用通过真实owned slot retain/copy/move，正常、子返回和所有失败释放全部slot。常量、拼接、拥有型局部复制、字符数len与相等比较使用既有Value语义，扫描/复制/比较span在执行前付原累计work，Domain分配/resize也接同ledger。不调用Instance/native/AST fallback，不因root或effect授纯度。

String输出大小是实际UTF-8字节数，不是宿主指针、carrier sizeof或字符数；空串在output_bytes=0可导出，超过调用者在17.61政策下选定的逻辑限额拒绝OUTPUT_LIMIT，失败输出保持Unit。发布前取得独立拥有引用，帧/Artifact/Source/ledger调用者死亡不使结果悬空；最后drop不分配、不退累计费用，仅退live。

Source每个原站点及重放站点分别持有真实结果；独立重放把完整字节复制到自己的普通literal/CONST_STRING recipe，再经完整Checker/query发布。内嵌NUL按长度保存，未知/重复/多余/类型错配站点仍拒绝。所有部分结果与第二次构造/费用/发布失败的结果均释放。目标/profile与原steps/depth/frame/output及编译三轴保持，未开放任意聚合/函数值/资源句柄导出。

### 17.45 有界CTFE的String比较和只读搜索

CTFE准入完整Lowered函数闭包中的String字节序比较（<、<=、>、>=）、contains、startsWith、endsWith、indexOf和lastIndexOf，调用既有Value操作确定语义，不引入native、Instance或AST求值路线。indexOf的start与两种索引结果都以Unicode标量计数，String长度也以标量计数；比较使用完整UTF-8字节序，嵌入NUL不截断。空模式、未找到的-1及start等于标量长度保持普通运行期规则；负start或超过标量长度返回NUMERIC_RANGE，Source给出value range violation诊断并保全输出。

可变扫描在调用Value操作前从原累计compiler ledger预付保守上界：字节比较跨度、每个候选字节的模式比较和循环责任、实际搜索算法需要的skip表初始化及模式访问、索引换算的UTF-8扫描均计入。所有加乘检查溢出；无法支付或溢出拒绝BUDGET，不开展无界宿主搜索。空模式与已判定的范围错误无需扫描。该预付不是新额度，不退款、不重置原128M work及64MiB allocated/8MiB live限制。

输入仍先复制到compiler Domain快照，异常、OOM、step或work拒绝释放全部帧拥有槽并保全调用者String。Source继续独立两次构造、普通常量recipe、完整Checker和查询发布；即使搜索条件使I/O分支不执行，实际可达闭包中的I/O仍拒绝。本族不授予任意聚合、函数值、资源或清理路径准入。

### 17.46 编译域内的不可变Tuple与独立常量接收

CTFE接收已经完整复验的类型池与普通函数闭包，迭代准入由Unit、bool、integer、Rune、String及这些类型组成的不可变Tuple。类型ID只在实际owner的描述池中有意义；循环描述、未闭合类型和含函数值/Cell/资源权限的字段拒绝，不从root或effect标志取得确定性。TUPLE_NEW按完整有序字段向量构造真实Value，Unit字段保留位置而无SSA槽；TUPLE_FIELD、内部Tuple参数/子返回、owned局部/并行PHI及私有Cell<Tuple>保持真实拥有引用和同compiler Domain。外部Tuple参数仍需有界跨arena接收接口，当前失败关闭拒绝。

类型描述DFS、摘要与所有实际元数据分配进入原ledger。嵌套接收费用按完整展开的类型形状预付，重复字段位置逐次计数，数据共享不退费；加乘溢出或无力支付拒绝BUDGET。构造参数向量按完整arity占真实activation字节，遍历scratch使用原剩余frame额度并计入resize新旧块同时存活的峰值。steps65536、depth128、frame65536、17.61规定的输出上限及原64MiB allocated/8MiB live/128M work保持，不重置或退款。

Tuple导出大小是按字段顺序递归相加的目标标量存储大小与String实际UTF-8字节，Unit贡献0；不计host指针、拥有头、type ID、carrier sizeof或填充。超原请求上限保全Unit输出。发布先取得独立拥有引用，类型arena、嵌套Tuple和String字段在Source/Artifact/ledger调用者死亡后仍有效；最后drop不分配，仅退live。

Source以实际类型结构跨owner匹配helper及重放结果，而非假定局部type ID相同。独立接收以迭代拥有帧保存字段引用，将每个字段写成普通常量和TUPLE_NEW recipe，并完整Checker/查询发布。NUL完整长度、Unit字段位置、闭合泛型和原站点/owner/expected覆盖保持；字段失败、OOM、预算、构造与发布失败均释放全部临时结果。当前准入不授予任意Array/struct/enum、Tuple相等、函数值或cleanup路径完整资格。

### 17.47 有界CTFE浮点位运算与目标常量

完整Lowered重验与整个直接调用闭包接收后，CTFE允许f32/f64参数、结果、普通局部、私有Cell与不可变Tuple字段。CONST_FLOAT、负号、加减乘除、比较及具体数值转换复用现有仅整数实现的IEEE位运算，不依赖宿主FPU、Instance、native或AST回退。次正规数、最近偶数舍入、规范NaN、无穷和有符号零沿用普通执行语义；浮点除零产生IEEE结果。浮点转整数越界、NaN和无穷返回NUMERIC_RANGE，失败保持Unit输出。

每条浮点操作在进入数值API前向原累计compiler ledger预付1024单位work。此保守固定上界覆盖64位格式的解码/打包、归一化、乘积进位扫描和长除法；这些循环只受固定格式位宽限制。预付不复制、重置或退还配额；未付清则先返回BUDGET。完整类型、身份、CFG、可达I/O及原steps/depth/frame/output/allocated/live/work上限继续生效。

f32和f64逻辑输出分别占四和八个目标字节，Tuple字段继续累加目标存储大小。f32输入必须没有高位且NaN编码规范；f64沿用普通Value接收规则。Source在独立重放中再次校验目标规范浮点payload，记录普通CONST_FLOAT配方并交完整Checker。外部Tuple、任意Array/struct/enum、函数值和cleanup路径资格仍未由此授予。

### 17.48 编译域内Nullable活跃分支与有界常量接收

完整Lowered重验和整个可达直接调用闭包接收后，Nullable可以包装已准入的基本值、String、不可变Tuple及合法嵌套Nullable。类型ID仍只属于实际不可变pool；迭代类型族接收拒绝环、非法element和带Cell/函数/资源权限的字段。NULLABLE_NONE/SOME、IS_SOME和UNWRAP调用真实Value操作，在原compiler Domain构造、观察或取得独立payload引用。内部参数/子返回、owned局部/并行PHI、Tuple字段和私有Cell<Nullable>保持完整拥有寿命。解包None返回独立NULL_UNWRAP状态，Source报告带位置的编译错误，失败保全Unit输出并释放所有帧。

逻辑导出从唯一TypeArena storage layout取得判别字节数，加上Some活跃payload的递归逻辑大小；None没有payload费用，不计算inactive存储、对齐填充、指针或owner头。当前canonical Nullable tag为一字节：None<i64>占一字节、Some<i8>占两字节，Some<i64>需九字节，按17.61规定的调用者逻辑输出上限检查。迭代导出scratch继续计入原frame额度及resize时新旧块峰值；目标标量大小、String UTF-8长度和Unit Tuple字段零字节规则不变。

完整有限类型形状在每次Value接收前预付原ledger，活跃分支不能借None免掉型别准入。Nullable相等仅接既有共同Value相等支持的Nullable链及基本/String叶；规范NaN、有符号零和完整NUL字节沿用同一个语义owner。固定数值work和活跃String扫描跨度在比较前支付原累计ledger，溢出或无力支付先返回BUDGET。没有另建语义解释器、配额、退款或Instance/native回退。

Source独立重放按真实跨owner类型结构匹配，持有真实分支和字段owner，迭代记录普通NULLABLE_NONE/SOME与payload常量/TUPLE_NEW配方，再交完整Checker和查询发布。原站点/owner/expected覆盖以及每个失败前缀释放保持。外部Nullable/其他复合参数仍需有界跨arena完整快照接收；当前明确拒绝。Array/struct/enum、函数值和cleanup完整资格不由本族授予，原所有预算与正式安全门继续生效。

### 17.49 有界编译Array、私有根修改与capacity接收

完整Lowered和整个实际直接调用闭包重验后，CTFE接真实ARRAY_NEW/REPEAT/GET/LEN、CAPACITY/WITH_CAPACITY/RESERVE、SET/PUSH及私有Array Cell的CELL_PLACE/PLACE_READ/WRITE。类型族接收允许基本/String叶、纯Array链、接收跨度静态可界定的Tuple/Nullable元素及合法外层Tuple/Nullable包装。编译域内参数、子返回、Cell、owned局部与PHI仍用原Value/TypeArena/Domain，不运行Instance/native或AST fallback。root/effect不证明确定性。只有真实当前私有Cell根的同步place可修改；module根、外部Cell/ref和未接通的field/index投影继续拒绝。

类型形状只报告费用和可变接收跨度，不是Value/执行授权。所有元数据、向量、复制、扫描、扩容和清理预付都进入原累计ledger。Array浅层长度可在有界header观察后取得；普通接收跨度按长度乘完整静态元素形状的保守上界在调用Value之前支付，检查加乘溢出。Tuple/Nullable包装中的可变Array跨度用迭代拥有访问定位并提前付清，不依靠宿主递归。scratch计入剩余原frame额度，导出stack与Value接收scratch的同时峰值一并计算。未付清先BUDGET；原预算、步数、深度和失败不退款规则不变。

现有array_get会先接收整个Array。若某元素又包含自身需遍历可变Array内容的接收边界，如Array<Array<Tuple<...>>>或Array<Array<i8?>>，调用前无法借现有API有界取得内部长度。该具体族当前fail closed，需Value owner提供在每次访问前付费的浅层子观察/完整接收接口；不改成另一Value表示、不先无预算扫描、不将该接口缺口描述为整个Array目标完成。纯Array<Array<i8>>无需这种深接收，可以执行。任意Array相等、其他Array方法与完整路径仍未由本节授予。

Array逻辑导出递归累加活跃元素的目标标量、String字节、Nullable判别和Tuple字段大小；空数组零字节，不计capacity、指针、owner头或inactive存储。实际capacity仍是普通语言可观察值，独立Source重放以WITH_CAPACITY、私有Cell、逐元素PUSH和CELL_READ配方精确保留它，不能把Array重新建成具有不同capacity的普通字面量。所有临时owner失败前缀均释放；导出类型、元素及账本在Source/Artifact/调用者死亡后仍有效，最后drop无分配且只退live。

真实COW修改保留旧快照。负长度/capacity返回NUMERIC_RANGE，索引越界返回追加的compiler-only BOUNDS状态；Source给带位置的编译错误。失败保全Unit输出及借用值。外部复合快照、有嵌套可变接收的元素、nominal/函数值/cleanup和正式共享/完整安全资格继续按原目标实施，不能从此有限开发资格推断完成。

### 17.50 原账本预付的共同Array/Nullable相等

在完整Lowered、实际类型族及整个可达调用闭包接收后，XR_EQUAL可比较已准入的Array/Nullable链与共同Value相等支持的基本/String叶。只由既有xr_xir_value_equal产生布尔结果；预付遍历不另写数值、String或容器相等规则。共享backing或地址相同不能证明自反性，NaN数组与自身仍不相等，正负零沿共同IEEE规则相等。capacity不参与内容相等，NUL保持完整String长度。Tuple/nominal或带执行/资源权限的比较族仍要求其真实owner支持，不能凭类型名字猜能力。

迭代拥有的成对预付遍历在每次header/型别/child访问前收费。浅层Array长度和Nullable活跃分支限定后续跨度；每次真实Array getter之前付清其完整接收跨度，String完整比较字节和各浮点叶的固定宽度费用在共同比较前支付原累计ledger。上界保守，溢出/无力支付先BUDGET，所有费用不重置、不退款。长度或None分支不需要未访问payload扫描；实际比较仍调用同一Value语义。没有unbounded host walker、Instance/native执行或AST回退。

预付stack使用原剩余frame限额，包括resize新旧块和getter接收scratch同时峰值；共同比较开始前释放该stack和所有临时引用，再独立约束共同Value scratch。任一物理OOM、work/step/frame失败都保全Unit输出、原借用值及累计收费，释放全部临时/帧owner。Nullable旧专用相等分支由此共同路径原子替换；Source仍两次构造、独立普通BOOL常量与完整Checker/query发布。原全部预算、安全门和更深变量接收的具体Value观察接口缺口继续生效，开发资格不等于完整P11。

### 17.51 私有Array索引路径的有界接收与写入

CTFE在完整Lowered及整个可达闭包准入后支持以真实私有Cell为根的INDEX_PLACE链。每个投影只保存类型和已计算索引；执行读写时重新解析当前根，不持有跨操作内部地址。索引链必须回到已准入、当前compiler Domain内的Cell；字段路径遵守17.53，私有Class对象根遵守17.60；模块根、外部Cell及投影Cell权限不会因此获得准入。完整类型族限制不变，尚无有界接收接口的更深变量Array仍明确拒绝。

路径计数与构造、每次类型/头观察、完整getter接收跨度、最终公共路径接收以及可能复制的每个祖先capacity字节，均在实际访问前预付原累计账本。push还预付叶Array可能增长的容量。溢出或无法预付先返回BUDGET。路径步骤本身占用原frame剩余额度；观察和最终Value操作的scratch只可使用扣除路径后的余额。所有临时观察owner在共同写入前释放，避免人为制造共享；唯一Value path read/write/push决定普通语义、COW及发布，不能另造CTFE写入算法。

嵌套set/push、PLACE_READ/WRITE及普通reserve读/构造/写回配方沿这条路径执行。现有普通Array方法配方可继续组合已准入操作，包括contains/indexOf、String join、clear/reverse/unshift/pop/shift/resize/fill/concat/entries；各自仍须通过实际opcode、类型和完整闭包检查。内部函数值回调遵守17.55，数值格式化遵守17.52。Source保留独立普通常量重放；路径结果导出仍按活跃逻辑字节与原output帽。

已有快照保持普通COW语义。任一物理OOM、越界或work/step/frame/output错误保全空输出并释放全部帧与临时owner，累计费用不退款。Source/Artifact及ledger调用者死亡后，最后拥有结果仍保留真实类型/Domain寿命，最终drop无分配。路径开发资格不替代完整P11、公共sanitizer、provider和其他原门。

### 17.52 共同标量文本与原账本的格式化费用

TO_STRING在完整Lowered及整个可达闭包准入后支持bool、整数、Rune和f32/f64。唯一`xr_xir_scalar_text`产生普通十进制整数、true/false、完整Rune UTF-8和最短往返浮点文本；CTFE不使用Instance输出或另一套转换器。浮点仍沿仅整数的共同IEEE格式化，正负零、subnormal、NaN/inf和指数记法不依赖宿主FPU或locale。NUL按长度传递。普通Array数值/bool/Rune join配方由相同TO_STRING接通；该准入不授予I/O、身份或外部状态权限。

每次格式化前先支付有界元数据观察，随后预付原累计账本的算法费用和原frame中的固定工作区。整数/bool/Rune使用256 work、512 frame字节；浮点零及非有限值使用1024 work、512 frame字节。有限非零浮点以正常数的无偏二进制指数、或subnormal最低可能指数的绝对值d，预付131072+(d+2)×2048 work和16384 frame字节，覆盖至多17位/每位9次减法、全部bigint复制和正规化；费用判定只观察位宽/指数，不决定文本语义。共同decimal workspace的sizeof≤1024由编译断言保持，扩大它必须重新证明费用和frame上界。剩余frame不足或无法预付先失败；不得先进入格式化再检查预算。String构造的真实复制、分配和所有权继续计入原Domain/ledger。

逻辑输出仍按完整UTF-8字节数遵守原17.61规定的输出上限；内部较长文本可用于比较，不能把内部长度误当导出权限。独立Source重放普通String/Bool常量并经过完整Checker/query。物理OOM、work/step/frame/output拒绝保全空输出与借用参数，费用不退款，释放全部帧/临时owner。真正格式化得到的最后String在Source/Artifact/ledger调用者死亡后保持有效，最终drop无分配。声明绑定nominal与内部函数值分别遵守17.53/17.55；cleanup、foreign接收及正式完整安全资格仍按原P11责任推进。

### 17.53 声明绑定的结构体、活动枚举与私有字段路径

CTFE在唯一完整Lowered及整个可达闭包准入之后执行已关闭的普通struct/enum。类型族逐字段检查、拒绝循环及未准入native类型；内部Class身份与实际图接收遵守17.60；声明owner的lexical准入见17.54；它不代替函数体、效果或权限检查，也不代表class实例。STRUCT_NEW/GET、ENUM_NEW/TAG/GET使用唯一Value构造、接收和拥有slot；普通方法与泛型特化仍经过既有Source/Checker和闭包准入。枚举仅观察实际活动variant，不执行失活payload。

FIELD_PLACE与INDEX_PLACE可以组合，但根必须是本次compiler Domain内真实私有Cell。STRUCT_SET和普通字段/Array写入、push沿同一Value path实现。每次观察及完整接收前预付原累计ledger费用，可能复制的struct字段向量和Array祖先capacity一并预付。路径、显式遍历栈和同时存在的接收scratch共享剩余frame；观察owner在共同变更前释放，保留正常COW和单次发布。类型形状只用于计费，不是另一种Value表示或权限证明。

拥有结果按活动字段递归计算目标标量与String字节、Array元素、Nullable标签和enum真实storage标签字节；空struct为0，单variant空enum可为0，多variant空分支仍计实际标签。padding、capacity、拥有头和指针不计输出。拥有结果不得先调用不适用的独立nominal storage布局查询再按指针大小放行；唯一TypeArena storage及逻辑遍历决定导出，原17.61规定的输出上限不变。

Source从同一不可变输入图独立重建普通STRUCT_NEW/ENUM_NEW配方；跨池接收核完整声明顺序/identity、字段权限/名称、variant范围、native指纹和关闭字段类型，不能只比较局部type ID。元数据和字节比较在访问前计入原账本，最终完整Checker及query继续决定权限与发布。外部nominal/Class参数仍不准入，内部Class执行遵守17.60；缺少有界观察接口的struct动态child和更深Array接收仍明确拒绝，不能无预算预扫描。外部私有拥有结果的物化权限与Unit字段Source前置尚需完整资格，不据内部方法成功宣称覆盖。

物理OOM及work/step/frame/output拒绝保全空输出和借用输入，全部临时/帧owner释放，费用不退款。真正struct/enum结果在Source、Artifact和ledger调用者死亡后仍有效，最后drop不分配。该范围开发证据不替代函数值/cleanup、foreign接收、P12以及原全部共享/provider/正式安全门，完整P11目标保持开放。

### 17.54 编译期helper的真实lexical声明权限

普通成员内的comptime helper与普通嵌套函数沿相同规则继承真实lexical nominal owner，并使用既有MEMBER_HELPER身份。它不捕获运行期参数/局部状态，不授予调用者其他声明的权限，也不因helper名或结果类型伪造owner。嵌套comptime继续继承实际外层helper的声明上下文；开放类型相关的comptime仍按17.71明确拒绝。

Checked特化及完整Lowered接收之后，helper查找须匹配模块、唯一名称、零参数、关闭结果类型、真实nominal owner及member kind，并拒绝cleanup身份变化，不能假定所有helper都是无owner的顶层函数。观察与比较先付原累计work，任何错配失败保全已有结果和临时owner。

声明owner本身不是class值或效果授权。纯class静态普通函数可在完整闭包准入下计算；内部临时Class与身份操作须满足17.60，Class身份导出及I/O/native/外部状态仍不获准。私有字段构造/调用只在真实声明owner中合法，独立Source重放保留该普通Checker权限。已经得到私有拥有值不授予外部函数私有构造权限；此类结果的完整物化机制仍属原目标，未实现处须拒绝，不能借反射/内存写入或runtime fallback绕过。

### 17.55 内部真实Function值与有界间接调用

CTFE在每次完整Lowered、identity/target/profile复验后，将实际direct CALL和全部FUNCTION_REF目标一并纳入本次可达闭包；尚未执行的回调目标也不能隐藏I/O或其他未准入操作。FUNCTION_REF、FUNCTION_WEAKEN及CALL_INDIRECT使用既有Value Function工厂、不可变capture向量、owned slot和同一有界activation机器。普通函数返回函数、高阶参数、PHI、Tuple/Nullable内部持有，以及已有Array map/filter/reduce普通配方可以组合已准入操作；不调用Instance/native/宿主函数体或AST解释器。

每个实际Function带本次执行私有lease，按原资源owner登记。接收时先在活跃登记表匹配owner，再核原Artifact、真实producer指令/type、原FUNCTION_REF entry/capture及本次可达集合，不能先解引用任意binding.owner。弱化必须通过既有callable weakening规则；新lease独立保存原producer事实，不借悬空父lease。capture由共同Value持有，最后释放仅摘链和释放原资源，不分配。外部Function参数在读取payload或调用其准入回调之前拒绝；Function及任何含Function的结果不能导出或写成Source常量。

按值capture保持共同Value所有权。可变capture只接受本次新推导的真实Cell provenance中OWNED_CAPTURE角色，且必须处于当前compiler Domain、无借用、非投影、非module storage；Function capture仍拒绝scoped/ref和cleanup角色；内部调用参数与静态cleanup另遵守17.56。每次私有Cell/path写入之前，迭代观察输入的真实Function capture与Cell快照，拒绝通向目标Cell的回边，保全旧值；无环共享和替换并不因此禁止。该检查不制造另一种值表示，也不读取私有对象头。内部动态struct按17.66接收；内部Array<Function>按17.64逐实际capture接收。

类型/签名、登记表扫描、capture向量、Cell元素形状、完整getter/复制和最终共同Value接收均先付原累计work；显式观察栈和同时接收scratch占原剩余frame。所有调用共享原steps/depth/frame，仍为steps65536、depth128、frame65536、17.61规定的输出上限及work128M/allocated64MiB/live8MiB。OOM、耗尽、非法闭包或循环写入保全空输出/借用值并释放每个activation、capture和lease，累计费用不退款或重置。内部Function准入不授予外部权限；静态cleanup/ref调用遵守17.56，P12和正式共享/provider/安全资格仍须独立验证。

### 17.56 静态cleanup frontier与真实编译期Cell借用

完整Lowered/identity/target/profile复验后，direct CALL、全部FUNCTION_REF与CLEANUP_REGISTER目标共同构成本次准入闭包；未执行的cleanup目标也不能藏I/O。CLEANUP_REGISTER激活既有不可变注册记录，CLEANUP_LEAVE沿实际frontier的祖先链按LIFO调用真实cleanup函数。只有该child正常返回后才退休注册记录；嵌套cleanup、作用域结束及循环continue/break沿同一规则执行。所有控制流边及并行PHI仍走共同scalar edge核，不另建表达式或Value解释器。

RETURN遇到活跃frontier时，先用共同Value保留实际返回快照，再退出到frontier0；cleanup改变私有Cell不能追溯改变已捕获的返回值。原拥有slot、COW和Value copy/drop决定寿命。最终结果按原目标逻辑大小导出；临时返回快照在失败或frame释放时也必须释放。预算/物理OOM等编译作业中止不发布部分结果，仍须在不分配、不退款的终态路径释放全部frame、快照、lease和loan。

内部Cell参数继续由本次新推导的真实provenance区分：Function capture只接受OWNED_CAPTURE；普通ref调用接受SCOPED_REF；cleanup参数接受LEXICAL_CLEANUP且必须匹配实际cleanup_owner和正在退出的直接父frame。callable的ref模式描述存储，不单独授予借用权限。实际Cell必须属于当前compiler Domain、非module storage；scoped projection另遵守17.57，拥有capture仍不得接projection。外部Cell参数仍在payload接收之前拒绝，cleanup声明也不能作为独立外部CTFE入口调用。

每个真实compiler activation使用私有身份、稳定frame及本次有限epoch构成既有CellAuthority。loan记录在进入前按全部Cell参数数量预留，计入原live frame；现有Cell loan prepare/commit/abort/release拥有唯一借用语义。只有直接活跃父authority可以重借；所有参数完成准备且后续发布费用可支付后才统一commit。任一失败逆序abort已准备前缀；正常或失败pop逆序release，精确恢复父loan。Cell读写及同步Array/字段路径使用既有authorized Value操作，不能凭type ID、持有引用或root标志绕过权限。借用期间不把scoped Cell伪装成拥有capture。

参数类型、元素形状、别名检查、frontier查找/迁移及所有可变接收先付原累计work；loan终态释放费用预付，scratch仍限原剩余frame。所有cleanup和ref调用共享原steps/depth/frame及原128M/64MiB/8MiB、17.61规定的输出上限限额。缺省declarations继续明确拒绝，入口guard不能先解引用缺省表。scoped projection遵守17.57；Error cleanup遵守17.58，panic handler/cleanup遵守17.59；外部有界接收及其他未准入族仍fail closed；内部ref/cleanup不授予P12、共享/provider或正式全安全资格。

### 17.57 有界scoped projection与当前根的真实借用

完整Lowered及整个direct/FUNCTION_REF/cleanup闭包准入后，CELL_PROJECT接既有Value工厂，为当前compiler Domain私有Cell的INDEX_PLACE/FIELD_PLACE链构造真实描述符。描述符拥有已求值selector和规范存储根，不缓存内部地址或叶快照。先完成receiver与全部实参求值，再由真实loan_prepare_path重验当前根、完整路径和父scope；所有准备成功且费用可支付后统一commit。借用期间通过既有authorized path read/write/push访问，空suffix表示当前借用scope本身；再投影扩展现有selector，只有真实父authority可以重借。既有provenance角色、别名拒绝、精确父loan恢复和静态cleanup规则继续适用，不授予外部Cell、module/object根或拥有capture权限。

只在闭包实际含CELL_PROJECT时，预扫描真实可达Cell创建点的Array/struct元素形状，元数据操作之前向原ledger支付最大形状的128倍。首次投影借用准备时，父authority仍可合法读取完整规范根；实际有界接收遍历的已付work与类型形状保存在该loan记录，临时根快照在借用准备之前释放。后继重借只从当前父loan继承费用上界；该数字不授予读取根或扩大scope的权限，真实Value loan仍独立复验。当前可准入动态根是元素接收跨度静态可界定的Array，其长度不能经严格后代loan改变；其他可准入根接收跨度静态可界定。尚无完整有界观察接口的更深变量族继续拒绝，不无预算探测私有头。

每次投影访问预付根接收work乘以4×(根形状+1)，覆盖公共path操作的前缀、suffix及完整接收。修改还先读真实Domain live统计，预付live_bytes×根形状×32，覆盖同一无环路径可能发生的祖先COW与保留；Array叶增长另按真实容量及元素storage付费。所有乘法先检溢出，费用不可支付时在Value访问/修改前BUDGET，累计账本从不退款或重置。观察快照在修改之前释放，保留既有COW副本；可变拥有结果可在Source/Artifact/ledger调用者死亡后继续持有，最后drop不分配。

临时selector、共同接收scratch和所有同时存活activation共享原frame；child分配后，参数接收和loan准备只能使用再扣除child字节的余额。Value的scratch不足可能沿既有LIMIT映射为BUDGET，显式frame检查仍返回FRAME_LIMIT；两者均保全空输出并释放已准备前缀，不能伪装为成功或放宽上限。所有step/depth/output与原128M/64MiB/8MiB及65536 frame不变。该族没有公共Value/Call/Instance/SourceContext或schema/opcode变更。Error cleanup遵守17.58，panic handler/cleanup遵守17.59；普通Source ref lambda遵守17.65；foreign/deep-variable接收、P12及完整共享/provider/安全资格仍为独立剩余责任。

### 17.58 内部Error、显式错误continuation与有界cleanup

每次完整Lowered/identity/target/profile复验后，CTFE把INVOKE与direct CALL、FUNCTION_REF和cleanup目标共同纳入实际可达闭包。INVOKE_INDIRECT仍只调用本次真实Function lease已经验证的目标；未执行的错误分支或cleanup也不能隐藏I/O、挂起或其他未准入操作。ERROR_ERASE/IS/NARROW直接使用共同Value的真实enum视图、精确声明身份与既有权限规则，不制造另一Error包装、Value表示或解释器。Error可在准入族内作内部参数/返回、Cell、owned局部、PHI及Tuple/Nullable/enum持有值；外部Error参数及Error或含Error的拥有常量导出继续拒绝，不能借Error擦除扩大类型/声明或执行权限。

真实可达enum创建点的完整形状，与投影所需的Cell根形状共同决定128倍浅层metadata预付上界。opaque Error先付该原ledger费用，再经公开error_borrow取得实际enum视图；完整有界接收另按实际活动字段、String/Array跨度、Function capture及Cell付费。Tuple getter和Nullable unwrap返回Error时也先付实际opaque元数据上界。内部Error类型只标记变量接收，不为其他拥有族绕过原类型限制；内部Array<Error>按17.64接收；内部动态struct按17.66接收；其他缺有界观察的深变量族继续明确拒绝。私有Cell写入前，Error内的Function/Cell图仍沿既有观察路径检查目标Cell回边；合法无环持有与替换允许，环不能由Error隐藏。

成功INVOKE沿真实正常边进入专属INVOKE_RESULT或INVOKE_DISCARD，Unit正常边不伪造值槽。错误先保留真实concrete enum快照，沿该frame的frontier执行LIFO cleanup；每个注册仍只在cleanup child正常返回后退休。跨普通CALL传播先结束child、逆序释放其loan、恢复真实父authority，再将保留错误交给父frame退出。对应INVOKE接收则沿专属INVOKE_ERROR边保留共同Error视图，原shared scalar edge负责真实predecessor与并行PHI；marker必须绑定实际callsite。当前frame的CLEANUP_ERROR保持已求值错误快照，在离开相应scope后沿原错误continuation继续，不能因为cleanup改变Cell而追溯改变抛出的String/Array值。

cleanup内部可有完整处理的try/catch与调用，但其定义仍须满足真实Source/Checker的不逃逸throw和不挂起规则；不能把NO_THROW或root标志当确定性证明。预算/OOM等编译作业失败从不进入语言catch，仍保全空输出并在不分配、不退款的终态路径释放全部frame、pending error、返回快照、lease与loan。未捕获语言错误在适用cleanup完成后返回compiler-only UNCAUGHT_ERROR，Source在原comptime站点报告编译错误；无限cleanup仍受原step/work/frame/depth上限而不能抢先发布未捕获错误。

所有metadata、接收、retention、continuation与清理迁移费用计原累计128M work/64MiB allocated/8MiB live；steps65536、depth128、frame65536、17.61规定的输出上限不变，错误槽和同时存活child/receiving scratch计原frame。Error不授予外部输入快照、Error常量导出或宿主执行。panic handler/cleanup遵守17.59；普通Source ref lambda遵守17.65；外部私有物化/Unit前置、有界foreign/deep-variable接收、P12及完整共享/provider/正式安全资格仍为独立责任。本族不改变公共Value/Call/Instance/SourceContext布局、schema或opcode。

### 17.59 有界panic handler、真实PanicInfo与cleanup传播

完整准入的Lowered闭包可含panic保护块、PANIC_CATCH/CODE/MESSAGE、ASSERT_CONDITION与MATCH_FAIL；所有handler、cleanup及Function目标仍须每次完整检查，未执行分支不能藏I/O或挂起。除零/余数零、数值范围、null解包、Array/投影路径越界、断言和不完整match沿既有共同numeric/Value语义产生panic。只有语言故障进入panic通道；原ledger耗尽、OOM、step/depth/frame/output上限、非法artifact或权限拒绝绝不成为可捕获panic，assertPanics也不能把这些失败当成功。

每个compiler activation独立拥有pending panic payload，并把该carrier计入原frame；pending返回值、Error和panic使用各自真实拥有状态。bounds原语返回的code/index/length在该次失败时立即保存，不重复求值索引、不重查cleanup变更后的长度。断言保留原已求值String快照与精确字节/长度，包括嵌入NUL；cleanup之后的Cell写入不能追溯更改message。PanicInfo使用共同不可变Value工厂，CODE/MESSAGE使用公开getter与唯一规范消息格式化器，不读取私有对象头，不创建第二种Value或宿主异常对象。固定metadata/work与格式化scratch先付原ledger/frame；内部PanicInfo形状按固定32 work单元计入复合接收上界，不能将其用作外部权限证明。

同frame故障按实际故障指令所在block选择panic handler，先沿frontier执行跨越的LIFO cleanup，再进入专属PANIC_CATCH marker；handler不伪造普通CFG predecessor。跨frame先完成child cleanup、释放真实loan、恢复直接父authority和剩余frame，再根据原真实callsite的保护块传播。INVOKE的Error边不能消费panic，panic handler也不捕获enum Error；普通成功、Error及panic仍是独立continuation。嵌套handler及handler再次panic使用各自当前位置的保护关系，不能错误复用上一次landing。

cleanup可在内部完整捕获panic，包括外层已持有返回/Error/panic时；每帧payload防止内层捕获覆盖外层正在展开的消息。panic逃逸cleanup时，CTFE在无分配终态释放本作业全部拥有值和loan，返回compiler-only CLEANUP_PANIC并在原comptime站点报告编译错误，绝不调用运行期fatal/进程终止接口，也不能交给外层语言handler消费。此编译边界不修改运行期cleanup逃逸panic的既有fatal规则。未捕获普通panic完成适用cleanup后返回相应编译失败；无限cleanup先受原step/work上限，不能提前发布未捕获panic。

真实PanicInfo可在已准入族内作内部参数/返回、Cell、PHI、Tuple、Nullable、Array、struct/enum和Function捕获，仍使用共同拥有/接收规则；它不是Sendable，不能由CTFE外部真实PanicInfo参数或含PanicInfo常量导出获得权限。普通Source独立recipe只接已准入可导出结果，不重放PanicInfo。原128M work/64MiB allocated/8MiB live、steps65536、depth128、frame65536及17.61规定的输出上限保持；失败输出为空，费用不退款/重置，最后拥有值释放不分配。外部私有物化/Unit前置、普通Source ref lambda遵守17.65；有界foreign/deep-variable接收、P12与完整共享/provider/正式安全资格仍独立。本族只追加compiler-only失败状态与私有执行状态，不改公共Value/Call/Instance/SourceContext布局、schema或opcode。

### 17.60 私有临时Class身份与有界实际字段图

在每次完整Lowered/identity/target/profile及整个可达闭包准入后，CLASS_NEW/GET/SET使用现有Class Value工厂与get/set，保持真实Checked声明、构造和字段权限。对象只由本次compiler Domain内可达工厂创建；没有Instance、宿主callback或第二Value表示。内部Class可经普通参数/返回、拥有局部、Cell、PHI、Tuple、Nullable、活动enum/Error和Function capture流动，仍须满足各族限制。外部真实Class输入、Class及包含Class身份的常量导出拒绝；身份句柄不是常量字节。

类型费用将Class句柄的固定header验证计32单元，不递归猜测可能递归的声明图。实际接收在原ledger上的显式拥有栈逐字段访问真实对象；只调用浅层公开class_get，先付根/字段metadata、实际Array接收span与同时存活scratch。它不读取私有对象头，也不先运行完整未付费receiver扫描。每次写入先观察完整当前receiver及输入图，拒绝通向实际目标Class的回边；句柄相同仅用于回边拒绝，真实Domain/arena、存储和借用仍由Value API认证。无环共享、别名可见字段修改和替换保留普通身份语义；不能把抛出的Class身份当不可变字段快照。

OBJECT_PLACE代表完整Class根，FIELD_PLACE才增加字段selector。经已求值selector的字段/Array路径先付接收与可能祖先复制，再使用真实帧authority prepare/commit短整对象loan，通过共同authorized path操作，所有终态allocation-free释放loan。路径不保存内部地址；若路径在首根之外跨另一Class身份，当前入口明确拒绝，须从实际子对象另建合法根。ref投影仍由唯一Cell projection工厂与真实父子loan管理。Class根的初始投影借用要求所有字段为可导出纯数据类型，或按17.63证明实际不可变包装中不存在活动子权限，拒绝窄loan期间不能观察的其他可变身份。scalar/String及受支持纯Array链可借用、重借用和cleanup写回；动态数据leaf的增长、替换和父借用接收上界遵守17.62，含活动子身份的Class根仍明确拒绝。

字段get返回真实拥有值；返回String快照不受随后Class字段替换影响，并在Source/Artifact/ledger调用者死亡后保持有效。普通返回、Error与panic的LIFO cleanup、真实父loan恢复和资源失败语义继续遵守17.56–17.59。完整物理FI包括构造、字段图接收、投影/cleanup、拥有String和回边拒绝的所有已观测分配点，失败后同一原owner重试，保持空输出及live归零。遍历栈/loan/路径与共同scratch计原frame；work耗尽后重试不能重置费用。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth和17.61规定的最大逻辑输出；其他限额不变。本族不改Value/Call/Instance/SourceContext ABI、schema或opcode。内部Array<Class>按17.64执行；内部动态struct按17.66接收；缺少有界观察的foreign/deep-variable接收、私有外部Source物化、完整P12后继消费及共享/provider/正式安全资格仍有独立未完成项；私有Class通过不代表完整P11或生产发布。

### 17.61 版本化8MiB逻辑输出政策与原预算保全

compiler-private输出政策版本为2，XR_XIR_CTFE_MAX_OUTPUT_BYTES固定为8388608字节（8MiB）。leaf、有限调用与Source独立重放使用同一上限和唯一既有evaluator；不保留旧硬帽开关、第二入口、分片或截断。调用者仍可请求0、7、8等更小逻辑上限，实际结果超过请求返回OUTPUT_LIMIT。大于8388608的请求在任何求值/账本消费前BAD_ARGUMENT，保持规范空输出；等于硬帽的请求合法，但不保证能在其他原资源限制内生成同样大小的结果。

逻辑大小继续由真实目标活动值决定：整数/Float/Rune/bool按目标存储宽度，String按完整UTF-8字节，Tuple按有序字段总和，Nullable/enum按真实活动标签与payload，Array逐活动元素计数，Unit为零。指针、宿主carrier、对齐padding、容量、对象头和失活字段都不计输出。十项Fibonacci [0,1,1,2,3,5,8,13,21,34] 的Array<i8>为10字节，(21,21)的(i64,i64)为16字节；显式8字节请求仍拒绝两者，10/16精确请求成功而9/15拒绝。Nullable<i64>、(i64,bool)及带单个i64活动payload的双variant enum均为逻辑9字节，不因存储对齐变成16；旧9字节String与11字节布尔join在新政策下按真实完整值接收。

原同一compiler ledger的128000000 work、64MiB累计分配、8MiB live、65536 steps/frame及128 depth不变；更大的逻辑上限不能增加、克隆、重置或退款任何费用。输出遍历、接收、独立Source普通recipe、完整Checker/query和所有失败前缀继续计原owner，临时栈及共同scratch继续计剩余frame。结果可能在达到逻辑硬帽前先耗尽work/heap/frame，保留对应原资源拒绝；不能把这种拒绝改成成功或推定OUTPUT_LIMIT。资源失败不进入语言catch，失败后同owner重试仍受累计消耗约束。

结果保留真实TypeArena、Domain与嵌套拥有字段；完整向量在Source/Artifact/ledger调用者死亡后有效，最后drop无分配并归零live。Source从同一不可变图独立重建完整Array/Tuple/String等普通配方，保留真实容量、类型与字节长度；没有CTFE指针写入Checker。版本2不授予Class/Function/Error/PanicInfo身份导出、foreign跨arena接收、私有构造权限或新副作用。完整闭包、target/profile/Checked摘要与已有准入表继续复验，不修改Value/Call/Instance ABI、schema或opcode。

政策版本2及硬帽属于compiler产物/未来持久CTFE缓存身份，不能只用公开签名或Checked函数摘要。任何持久结果键还必须包含完整私有依赖/准入/编译器与XIR身份、目标profile、授权、全部请求限制和原预算策略；较大预算成功不能变成较小预算的免费命中，失效失败不能由旧政策复用。当前evaluator与Source路径没有持久结果缓存；每次请求均完整验证、执行和计费，内部类型费用缓存只在单次执行内存活。该政策身份不宣称已实现缓存系统。局部Windows验证不等于完整P11、完整provider/sanitizer资格或生产发布。

### 17.62 纯数据Class根上的动态借用接收费用

在17.60的真实Class根、唯一Cell投影和原帧authority上，scoped ref可借用已准入的动态纯数据leaf，包括Array<静态Tuple/Nullable/enum>及含这些Array的Nullable/enum整体替换。整个Class根的每个字段须通过外部纯数据类型族检查或17.63的实际无活动子权限检查；Class/Function/Cell/Error/PanicInfo字段或尚无有界接收的深动态Array/struct不能借此获准。COW数据副本不会在窄loan外修改该根的变量接收span；其他Class身份仍是独立权限边界。

借用记录只保存根类型形状和保守接收费用上界，不保存根Value、内部地址或新的访问证明。初借在实际完整根上计费；重借用继承真实直接父loan的上界与变量标记。在投影CELL_WRITE/路径写入/Array push调用共同Value修改前，先按原ledger接收完整输入，并观察该次输入接收实际支付的work。静态复合Array单元素新增接收至多shape*32，其自身接收已付shape*16；整体替换已付完整新变量子树，外层固定metadata由原根形状覆盖。因此输入接收work的四倍是保守增量；原始标量Array的接收没有随长度增长的逐元素span。乘加溢出拒绝BUDGET。

写入前沿真实activation父链扫描所有live loan，逐帧/记录/owner比较先付费，仅对同一真实canonical owner单调增加接收上界；当前和全部父loan同时更新，子帧退出后再读、写或重借用不能恢复旧上界。随后先付扩大后的根接收费用，再执行唯一authorized Value写入。此数字仅决定后续收费，不授予访问或增加预算。失败写入可保留保守高估；费用与上界均不退款。原COW祖先复制、当前输入接收和共同Domain收费仍独立生效，资源失败不被语言catch。

普通返回、LIFO cleanup、caught Error/panic与reborrow保持17.56–17.59的真实父loan恢复。Class别名可见字段修改；先取得的Array或String数据快照保持COW/拥有语义。拥有结果在Source/Artifact/ledger调用者死亡后保持有效，最终drop无分配。完整FI逐实际物理分配点失败并在同一原有限job owner重试；不同故障场景可独立建job，不把整个故障矩阵累计到同一耗尽账本，也不分片每次求值。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及17.61的policy2输出保持。全部新增metadata遍历、真实输入接收与共同scratch仍计原资源。无新Value/Call/Instance/SourceContext布局、schema、opcode或替代evaluator；foreign接收、跨第二Class路径、含活动子身份的Class根、未准入深动态数据与完整共享/provider/正式安全仍保留独立原责任。

### 17.63 无活动子权限的Class字段借用

Class字段的声明类型含身份并不代表当前值存在子身份。初始投影在外部纯数据类型检查明确返回NOT_SUPPORTED时，先以真实Class getter付费读取当前字段，再复用唯一接收图遍历观察Tuple、Nullable和enum的实际活动字段。None或空variant可以证明该分支没有活动子权限；嵌套包装继续逐实际子值检查。静态纯数据子树仍走原完整接收；动态纯数据子树保留原接收与复制费用。活动Class、Cell、Function、Error、PanicInfo及尚无有界接收的struct不能借此获准；Array另按17.64观察实际空分支。OOM、预算与其他失败立即传播，不能当作类型不支持后继续观察。

借用leaf本身必须为可导出的纯数据类型，防止通过该loan把原空分支改成含身份。真实整根loan阻止别名在窄借用期间重绑兄弟字段；实际无子权限证明不创建访问权限、Value哨兵或第二loan协议。重借用、cleanup、动态leaf增长和父上界传播继续使用17.56–17.62的唯一实现。遍历栈与委托接收的同时scratch计入原frame额度，全部分配和访问付同一原有限owner；其他预算不变。

### 17.64 内部动态元素Array的真实接收

唯一CTFE路径可在内部执行Array<Class>、Array<Function>、Array<Error>以及它们在已准入Tuple、Nullable、enum或嵌套Array中的组合。类型shape只预付固定header和inline表示，不能代表变量子图。原显式拥有栈先认证当前Array并观察长度，按全部元素shape预付静态复制/验证跨度，再逐实际动态元素继续原Class字段、Function capture、Cell和Error活动值遍历。每次委托观察前预付receiver和元素完整浅层验证跨度；外层遍历栈与物化scratch同时占用原frame，长度、乘法和栈增长溢出拒绝。内部动态struct另按17.66接收。

共同Value层的xr_xir_array_observe只在已验证Array的精确arena/Domain上同步观察一个元素。调用者必须在同一原work owner预付所选类型的全部浅层验证与inline物化费用；接口先付固定header观察，再通过原storage_unpack取得拥有快照，不扫描无关后代。它不授予调用、成员或loan权限，普通完整接收仍独立检查；xr_xir_array_get保持原完整receiver准入。这是原Value表示上的内部观察接口，不是foreign深接收、替代值表示或可信来源标记。

Array创建/重复填充以及SET/PUSH/整体写入先接收真实输入图再调用共同Value工厂或authorized写入。写入canonical Cell时沿原Cell回边检查拒绝Function或包装值捕获目标；Class根路径沿原目标Class检查拒绝回边。无环共享允许，Array副本保持COW，元素Class保持身份别名，拥有String返回在后续cleanup替换元素后仍是原快照。失败不发布部分结果、保留原值，费用不退款；完整FI须逐实际物理点失败并在同一有限job owner重试。

Class根数据loan的实际无子权限证明也可观察Array包装：空Array或实际无活动身份的子分支可通过，活动Class/Function/Cell/Error/PanicInfo仍拒绝。leaf本身仍必须外部可导出的纯数据类型，真实整根loan防止窄借用期间兄弟重绑；此扩展不允许借用身份leaf或跨第二Class路径。外部含Class/Function/Error/PanicInfo的Array参数与常量导出继续拒绝。

数据Cell根上的严格后代投影仍要求根类型通过外部纯数据准入。Array内部可执行含身份元素，并不能证明窄loan期间子身份不会经其他别名增长；因此此类根的缓存接收上界未闭合，初始loan准备在取得完整根快照之前拒绝。直接canonical Array Cell的整根ref不依赖该后代投影缓存，仍可执行；完整身份根投影的预算和权限是独立未完成项。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出保持，类型/实际图/物化和独立Source重放都付原owner。没有公共Value/Call/Instance/SourceContext布局、schema、opcode或另一evaluator变化。固定提交的局部正例与FI不等于完整P11、完整类型组合、provider或正式安全资格。

### 17.65 普通ref闭包与真实捕获前缀

普通函数表达式、箭头闭包和局部嵌套函数可声明ref参数，完整callable上下文也可为省略模式的参数提供ref模式。参数标注和上下文的模式、类型及数量必须一致；READ与REF以外的参数模式、默认值、模式解构和rest仍不因本族开放。调用仍要求真实可变place和显式ref实参，不能用普通值或不可变绑定冒充借用。

闭包体的物理参数行先放真实捕获前缀，再放callable参数后缀。REF后缀的存储为Cell<元素>；共同验证器、Cell来源推导、effects调用边和Instance均按capture_count+p定位同一真实formal。拥有Cell捕获保持OWNED_CAPTURE来源，REF后缀保持SCOPED_REF来源；函数签名不授予捕获、拥有或访问权限。把scoped借用保存到拥有闭包仍拒绝，错配的前缀、后缀或实际捕获仍拒绝。

Source查询显示参数的逻辑元素类型、可变绑定和真实源码范围，callable查询参数同样显示元素类型；只有实际写出的ref token产生REF marker，上下文推导不能伪造token。查询、完整Checked及packet接收独立拥有所需事实，Source文本和parser/session死亡后仍可使用；特化、Lowered和Program/Instance继续共同完整复验，不保留Source借用地址。

CTFE复用同一Lowered执行和既有Function/Cell/loan协议，可执行真实ref闭包的直接、返回后调用、重借用、Array及投影place、cleanup和已准入panic组合。捕获同一可变Cell又传作ref实参仍须通过真实loan排他检查，签名合法不能消除运行权限冲突。拥有返回值保留求值快照及独立Source重放；没有第二evaluator、宿主Instance执行或保存的CTFE指针。

原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出保持，失败保留空输出和原owner累计费用。完整物理FI、原owner重试、exact/minus-one、最后拥有者释放与正式安全资格仍分别提供实测证据。此族不改变公共Value/Call/Instance/SourceContext布局、schema或opcode，也不补授foreign/deep-variable接收、身份根投影、私有Source物化或完整P11资格。

### 17.66 内部动态struct的真实字段接收

唯一CTFE路径可在内部执行含Class、Function、Error及已准入Array、Tuple、Nullable、enum和嵌套struct的值。类型shape只描述固定浅层跨度，动态子图仍逐实际字段、活动分支、Function capture及Cell观察；struct不再误用enum借用视图。所有字段类型、完整nominal身份与构造/访问权限仍由共同Checker复验，字段观察不授予私有构造或读取权限。

共同Value接口xr_xir_struct_observe只观察已验证struct在精确arena/Domain上的一个字段。调用者在同一原work owner预付完整浅层receiver与所选字段的验证跨度，接口再付固定header观察费用，返回真实拥有快照而不接收无关后代。普通struct_get保留完整receiver接收。CTFE接收栈在观察前支付真实类型/字段费用，外层栈与所有同时存活scratch继续计原frame；此接口没有另一种值表示或可信来源标记。

构造、整体替换和已授权写入先接收实际输入图。struct包装不能隐藏通向目标Cell或Class的回边；无环替换仍合法。struct副本保持值语义和COW，内部Class保持身份别名；返回的String快照不受cleanup整体替换原struct影响，最后释放不分配。Class根的真实整根loan也可通过struct字段证明实际无活动子权限，活动身份仍拒绝；借用leaf必须可导出纯数据。含身份的数据Cell严格后代投影仍因独立预算/权限义务未闭合而拒绝，直接canonical Cell的整根ref保持独立准入。

外部含身份struct参数或常量导出、未具备有界观察的foreign/deep-variable接收以及私有值Source重放的合法声明owner/函数库存仍未获准。原128M work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth和policy2/8MiB逻辑输出保持；失败保全空输出、原owner费用及全部已准备前缀。无公共布局、ABI、schema、opcode或替代evaluator变化；完整FI、同owner重试、资源/寿命、共同/provider/正式安全仍需各自真实资格，不能由本族正例替代。

### 17.67 私有固定数据物化与精确调用边

独立 Source 接收允许已经求值的封闭 struct/enum 常量含有私有字段。接收者不能因此取得字段权限。Source 在当前真实 nominal 声明库存下创建私有、零参数的 MATERIALIZER 函数，只重建该固定常量；函数结果和每条指令只含已准入的封闭数据，函数体为单个基本块，只允许字面量、数据构造、局部 Array 容量重建及到其他已绑定物化函数的直接调用。禁止用户计算调用、外部输入、身份值、函数引用、默认参数绑定、实现绑定和物化调用环。

拥有的 construction 目录保存每条边的实际 caller、instruction、function、nominal 坐标，按 caller/instruction 严格排序。完整普通 Checker 复验全部函数库存、每条实际使用、声明归属、数据类型、调用图及普通模块导入；只有匹配精确目录的直接 CALL 可调用未导出的物化函数。MATERIALIZER 角色或结果类型本身不构成权限。直接 CTFE/VM 入口及公开 Instance 调用不允许选择物化函数，普通函数中的已绑定内部调用仍可执行。

Source 先完成普通函数库存，再迭代生成尾部物化函数，避免改变两次普通构造中的函数及 comptime occurrence 身份。生成声明的父级和作用域来自当前真实 Source/Checked nominal 声明；没有 AST 的 Checked 声明也必须有完整的接收库存。常量快照只在同步构造期间拥有，最终产物仅保存普通字面量 recipe。Checked 重读、特化及 Lowered 接收分别拥有并复验目录；库导入按真实 caller/callee/nominal 映射重定位精确边，不复制旧编号作为权限。

封闭泛型 nominal 缺少派生字段缓存时，Source 只用当前声明的字段类型和真实泛型实参，经普通类型替换补齐缓存；求值 ValueArena 不提供 Source 字段或权限。替换可能扩容类型池，接收者必须按稳定 ID 重新获取节点。物化数据类型必须保留完整声明字段分母。目录边数不等同于函数数，坐标按实际模块/函数体复验，不拿已消耗后的剩余函数预算当作输入编号上界。

派生字段可能在接收时引入类型节点，因此后续 comptime occurrence 的期望类型必须在两个同步存活的真实 Source 类型池之间完整匹配，不能跨 owner 比较本地 type ID。期望上下文的标志、实际语法、模块、声明及函数库存仍逐项复验；类型池借用在同步 Source 构造结束前终止，不进入发布的 Artifact 或查询快照。

库内 comptime 由同一不可变源码图独立构造普通 Program，经过完整 Built/Checked/特化/Lowered 路径后使用唯一 CTFE 求值器。库模板不改标为可执行产物。结果按实际语法 occurrence、模块、声明祖先、期望上下文和完整跨池结果类型接收，再由独立 Library Source 构造复验。所有临时 Program、目录、快照和失败前缀使用原 ledger，不重置预算。

物化目录最初增加于 Checked schema29/contract74；当前协议由17.6实现常量统一定义，construction C接口单一由xr_xir_compile_construction_new_v4接收XrXirConstructionSpec及完整槽事实视图；旧无版本、v2和v3构造符号退休，不保留别名，旧编译对象必须链接失败，不误绑定新签名。旧 wire 同样拒绝。Value/Call/Instance 布局和 opcode 不变，Source 私有构造库存增加物化请求。原 work128M、累计分配64MiB、live8MiB、steps/frame65536、depth128及 policy2/8MiB 逻辑输出保持。完整 FI、同 owner 重试、资源/寿命与共同/provider/正式安全必须分别取得实际证据；此机制不授予 foreign/identity-bearing 输出或完整 P11 资格。

### 17.68 有限递归数据与按原拥有者观察

普通Array、Tuple及Nullable描述符只能引用池内前序构造类型；只有另经完整普通验证的nominal字段可闭合递归图。Array/Nullable的原始前向自环不能伪装成合法递归nominal。

CTFE的关闭数据族可包含经Array等真实有限storage handle形成的递归类型描述，例如Node含Array<Node>；这不授权循环对象图。原账本拥有的迭代DFS在灰色回边逐帧收费，拒绝没有有限存储的inline循环及没有终端准入查询的纯Array闭环。遇到允许的类型回边后仍检查每个其余字段；Class、Function、Cell、Error和PanicInfo不能因回边而成为外部常量字段。类型shape仅描述浅层费用并标记动态子图，不能充当递归深度或完整实际值费用的上界。私有materializer类型接收采用同一有限存储边界；materializer实际调用图仍须无环。

Array含拥有结构、结构含动态Array及有限递归数据均按实际活动值逐节点接收。Source只在同步观察中借用Value的真实Domain：调用者保持Value存活，预付完整浅层header校验，接口先收64 work，再检查精确TypeArena及原compiler ledger。失败保全空输出，成功不增加引用、不授予构造、字段、调用或loan权限，不得drop或保存该借用Domain。Array长度/容量和选定元素、struct选定字段使用原arena/Domain的既有观察操作；每个变量子节点另付原拥有者费用，不建立替代Domain后对整个外部子图作无界getter。独立普通Source重放、完整Checked重读、特化复验和Lowered保持。

真实Cell投影的不可变selector数量只在精确arena/Domain上观察，接口先收64 work，失败保全输出；调用者保持Cell存活并预付完整浅层canonical-root header费用。实际prefix加本次suffix共同计费，每个loan保存其真实descriptor的保守selector跨度。递归类型不能假装静态路径深度上界。变量数据写入之前，完整incoming admission的实收费保守扩展同一canonical owner的所有活跃父loan储备；不同loan可具有不同的真实selector跨度，不因跨度不同拒绝合法重借用，也不共享权限。COW旧快照和父loan恢复保持。

所有操作仍使用原128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB逻辑输出。完整物理故障逐点覆盖实际分配分母；每个trial内失败与retry使用同一原拥有者。先独立测量完整操作需求，再按已消费前缀核剩余额度：足够则要求完整成功且费用一致，不足则要求BUDGET、空输出/live恢复和再次同owner拒绝，不为强求第二次成功复制账本、退款或调高额度。首末点、census和exact/minus-one不是完整FI资格。

本扩展不改变公共Value/Call/Instance/SourceContext布局、schema或opcode；没有新evaluator、宿主执行或持久缓存。外部关闭纯数据参数与foreign跨arena接收按17.70办理；活动身份字段常量导出仍拒绝，内部身份子图的data-Cell后代投影按17.69接收。完整资源、真实provider和正式安全门须绑定其实际输入取得证据，普通样本通过不构成整包或生产资格。

### 17.69 身份别名的有界接收储备与真实frame占用

内部Array/struct与Class根的后代ref可以包含实际Class、Function捕获及私有Cell。初始完整接收沿既有拥有型遍历观察真实可变Class/Cell句柄，按实际出现次数收集身份键。已准入carrier的相等性只标识同一对象，不授予字段、构造、调用或loan权限。登记表仅保留这些真实身份的拥有引用；不保存整个根Value快照、字段地址或隐含根访问。非活动Nullable/enum分支不制造身份，普通声明和所有实际可达函数仍独立准入。

本节的真实别名预算规则取代17.62–17.66对活动后代身份的初始投影拒绝限制；外部纯数据参数按17.70接收；外部身份实参、身份常量导出、模块状态和未知调用的拒绝继续生效。初始root接收费用与每个descriptor的真实selector跨度单独保存。实际路径使共同Value接收再次访问完整根时，先按其实际selector次数付费；类型图边数不能代替路径次数。子loan共享稳定的原始预算拥有记录，各descriptor与live接收费用仍独立检查。

每次Class、Cell或路径写入在共同Value变更之前完整接收incoming值，并收集它实际包含的身份及次数。先按目标canonical Class/Cell身份在所有真实活跃loan中查找已登记的出现次数；按该次数乘以incoming接收实收费的四倍，单调扩大相关接收储备。新的嵌套身份以同样出现次数加入原始登记表。只有该原始拥有记录维护身份表，父子loan不能重复登记同一拥有表。每次查找、扫描、复制、计数和扩容先付原账本work；算术溢出或无法支付立即拒绝，失败可留下保守储备但不退款或执行实际写入。

身份键持有实际lease，防止对象销毁后地址复用把新对象误当已登记别名；这些lease不改变Array的逻辑数据快照。临时incoming身份表只同步借用仍由调用者保持存活的输入，完成即释放。表扩容需要的旧加新存储及同时遍历scratch占同一剩余frame上限。所有活跃表字节与activation累计，正常返回、错误、panic及每个准备失败前缀均按原拥有者释放；最后drop不分配。稳定frame/loan地址与原始登记拥有者一起存活，不跨可增长向量保存元素指针。

写入仍运行原目标Cell/Class回边检查、真实prepare/commit/abort/release协议和完整Value接收；身份登记不替代权限、闭包、所有权或循环检查。新Class插入后的后续别名增长、同一Class在多个字段出现、真实捕获Cell、嵌套重借用、旧COW快照及错误/panic cleanup组合都由相同规则约束。完整步骤/深度/frame/output边界、同owner耗尽、物理故障逐点和最后拥有者寿命需要各自实际证据。

本机制保持128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB输出。公共Value/Call/Instance/SourceContext布局、schema和opcode不变；唯一Lowered evaluator、共同数值核及独立Source重放保持。局部参考通过不授予完整FI、provider、正式安全或P11整包资格。

### 17.70 外部关闭数据实参的独立有界接收

leaf/calls CTFE入口可以接收已经拥有真实Value和不可变TypeArena的关闭纯数据实参：标量、String、Tuple、Nullable、Array及struct/enum。顶层Unit仍不是实参。整个声明类型族必须获准，不能凭当前不活动的分支夹带Class、Function、Cell、Error、PanicInfo、Task、Atomic或其他身份/资源。所有可达函数、target、Checked身份和权限仍完整复验。本节取代前述各节对全部外部复合实参统一拒绝的临时限制，不扩张未获准值族。

接收者先按原compiler ledger支付64 work，只观察源carrier的真实固定header并同步借用它实际保活的TypeArena；这一步不扫描尚未付费的字段。随后完整检查关闭数据类型。不同池的本地type ID或nominal ordinal没有共同含义：接收按真实限定module/name、种类、泛型实参、所有字段的名称/权限标志/关闭类型、enum分支名称与范围、native身份及源码指纹逐项核对。暂存类型对的有界工作表在本次作业原ledger分配、查询和释放；递归类型引用不跳过剩余声明字段，也不把类型相等当构造或执行授权。普通特化匹配器要求共享nominal声明身份，不能把该前提移用于任意foreign池。

每个实际活动数据节点都复制到本次调用的真实compiler Domain和目标TypeArena。String按完整UTF-8字节复制；Array逐元素接收并保留capacity，不能把变量长度向量直接当固定frame字段数组。Nullable/enum仅复制当前活动载荷，同时保留完整类型准入；Tuple包含真实Unit字段。源Value在同步接收期间保持存活，返回metadata和字段借用不进入结果。源对象真实引用计数/寿命检查继续成立，临时保活的work和inline快照分配明确向当前接收者原ledger收费；源ledger即使已经耗尽也不被扣费或重置。最终快照不依赖源Domain、源Artifact或其调用者ledger引用存活。

执行前完成全部实参快照，再进入同一Lowered evaluator。类型复验与展开使用原compiler work/allocated/live额度；实际接收栈、固定bookkeeping、临时字段向量、扩容时新旧共存及Value观察scratch共同受原剩余frame约束。所有分配、扫描、复制、临时retain和实际节点访问先收费，失败保全空结果、原实参与全部可释放前缀，不退累计work/allocated。不同nominal或关闭类型不匹配返回BAD_ARGUMENT，未准入身份返回NOT_SUPPORTED；原预算、frame、step、output、OOM与Value限制的错误映射继续适用，不能通过语言catch或运行期fallback绕过。

这里是对既有拥有式数据的复制，不是从类型描述取得私有成员、构造、调用或loan权限。Source独立重放仍要求17.67的真实声明owner和精确materializer边；泛型源作用域中的闭合thunk按17.71办理。输出逻辑大小只计最终发布结果，输入接收仍支付原完整内存与work。保留128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth及policy2/8MiB输出；不改变Value/Call/Instance/SourceContext布局、schema、opcode或构造接口2，不新增evaluator、native执行或持久结果缓存。完整逐点FI、same-owner重试、所有边界/寿命、provider和正式安全资格仍须绑定实际固定输入取得；正常或首末点通过不能替代它们。

### 17.71 泛型lexical作用域中的关闭comptime thunk

外围函数或方法具有泛型参数，不再单凭这个事实拒绝comptime；外围已经发生普通泛型调用而拥有类型实参表，也不构成拒绝理由。thunk仍是无运行期实参的真实普通函数，经过完整Built检查、普通特化及复验、Lowered和同一个有界CTFE，再由独立Source owner重放完整检查。它只能引用已经关闭的类型和调用目标，例如在泛型函数中计算固定标量、拥有式Tuple/Array或显式关闭的普通泛型调用。

类型名继续沿实际外围lexical上下文解析，包括泛型参数对同名全局类型的遮蔽；不通过清空类型作用域把开放类型误解成另一声明。真实nominal owner和MEMBER_HELPER规则保持。thunk不继承外围运行期参数、局部变量或this；无权从类型描述、helper名称或关闭结果推导额外访问权限。封装后的真实指令类型和完整调用类型实参表逐项付原ledger work检查，含开放类型参数的条目在执行前拒绝；checker及完整可达闭包准入继续复验，不以该前置检查替代。

本节限定上下文无关的关闭thunk。依赖外围类型实参、在不同关闭T下产生Array<T>、T?或不同结果的Program表达式由17.78接回；一个语法站点的单一Value不能代表多个特化结果。普通泛型继续定义处按约束检查，不能在实例化时重解释AST、借宿主执行或保留运行期fallback。Library未来泛型实例及完整资格仍是未闭合责任，不得因这里的上下文无关正例宣称完成。

每次Source构造、关闭性扫描、CTFE及独立接收共同消费同一原compiler ledger；失败不退work/累计分配，输出和可释放前缀保持。原128000000 work、64MiB累计分配、8MiB live、65536 steps/frame、128 depth、policy2/8MiB输出和原错误映射不变。共同Value的scratch LIMIT仍沿既有映射报告CTFE BUDGET；frame直接拒绝可报告FRAME_LIMIT。正常、预算边界和首末故障控制不替代完整逐分配FI、provider、正式安全或整包资格；公共布局、schema、opcode及构造接口2保持。

### 17.72 保留真实泛型定义的关闭实例结果

编译器内部的关闭实例结果所有者接收真实Checked产物、函数序号、显式target及原有限CTFE限制。该函数必须具有普通特化产生的INSTANCE证据、真实原定义与完整非空类型替换，并且没有运行期参数；非泛型函数和需要运行期实参的函数不能借此入口取得实例结果。每次工厂调用都独立写出并接收完整Checked字节，再由同一原compiler ledger执行普通Lowered与唯一CTFE；不接收调用者提供的结果、PASS提示或另一个预算owner，也不缓存结果。

所有者同时保留独立拥有的关闭Checked、Lowered、真实原泛型定义/替换以及拥有式Value；它们可以长于原Source、packet、输入Artifact与ledger调用者的寿命。借用视图发布前完整验证当前拥有的两份产物，并重新写出当前Checked字节，与Lowered实际来源packet逐字对应。相同签名或结果类型、另一合法替换、摘要或先前验证成功都不能代替当前输入对应。观察仅标识真实来源，不授予构造、成员、私有调用、loan或指令改写权限；调用者必须在整个借用期间保活且排除修改。

所有准备、复制、完整复验与观察先付同一原ledger费用，失败保全空输出、不退work或累计分配；最终释放不分配。原work/allocated/live、steps/frame/depth/output上限、错误映射、Value/SourceContext布局、schema、opcode与构造接口保持。本入口只完成关闭实例执行结果的拥有和对应边界；公共Program逐实例Source接回另见17.78，Library未来泛型实例仍待完整实现。完整逐分配故障、原owner重试、精确边界、正式安全与provider资格必须分别绑定实际固定输入，不由小门或此接口的存在推导。

### 17.73 真实关闭实例结果的独立 Source 提供函数

编译器内部的实例常量接收入口从实际文件、文本或overlay完整构造Program Source，再执行普通特化。请求以原定义和本次真实收集实例的一对序号选择目标；完整INSTANCE来源、定义对应、实际非空类型替换和零运行期实参仍由原检查与17.72工厂验证，不能按裸名字、跨池类型ID或调用者提供的Value选择结果。每个请求独立执行唯一CTFE，显式target及原steps/frame/output/depth限制不变。

接收者在另一份SourceContext中对同一仍保活、不可变的真实模块图重新构造普通定义，仅将已执行结果通过原常量配方写成新的无运行期实参函数。原泛型AST只在各次普通Source构造中检查，不按每个关闭实例重解释。新函数的声明祖先、模块和lexical nominal owner来自当前真实原定义；不从结果类型或名字伪造来源。原泛型定义及其要求调用保留，经完整普通Checker、根效果推导、查询发布、packet接收及后续特化重新建立证据；不删除原关闭证据再把私有witness边当普通公开调用。

实际关闭类型实参按自己的已验证类型树复制并驻留到当前Source池，保留原替换深度128和原ledger费用。共享子树使用本次接收拥有的映射；活动inline依赖拒绝。nominal身份必须对应当前真实声明，字段缓存由当前声明和实际替换重新推导；外来字段缓存不授权限。这样可接收仅在特化后出现的构造类型，不要求其本地ID已存在于原Source池。同一接收可为不同实际替换生成不同Array、Nullable、Tuple和nominal结果，String保留完整显式字节长度，Unit不产生虚构值槽。

函数外的私有拥有式结果继续使用17.67的真实声明owner、literal-only materializer与精确调用绑定，不把数据观察升级为一般私有构造权。结果函数保持私有，获得其序号不授予运行期外部入口权限。所有Source、特化、工厂、类型接收、配方和发布共用原有限compiler ledger；失败保全空输出、全部前缀可释放，不退work/累计分配，最终释放不分配。公开SourceContext/Value/Call/Instance布局、schema、opcode、构造接口和预算不变。

该入口建立普通Program Source中真实关闭实例的结果接收与提供函数，不把提供函数自动接回某个comptime语法站点。目前含comptime站点的输入、Library模板后续绑定和无当前Source声明节点的定义仍拒绝；公共Program逐实例comptime由17.78另行接回，不由本手工选择入口获得。这些限制不是完整C0/C1完成定义的缩减。完整物理FI、原owner重试、精确边界、当前完整矩阵、正式安全和provider证据必须分别取得，不能由定向正例推导。

### 17.74 同步批次中的独立有界执行

编译器内部批次只在一次同步调用的完整动态范围内共享同一不可变Lowered的整体验证。每个零运行期实参根仍逐一建立当前完整可达闭包、类型/Cell/指令准入、显式target与Checked身份，并使用原唯一执行核和独立steps/frame/output/depth限制。每根拥有自己的执行状态与值所有权；重复根也重新执行，不共享可变运行状态。所有根、共享准备和结果共用输入的原有限compiler ledger，不续额、不退累计费用。

拥有型实例批次先完整核验所有真实INSTANCE定义与非空替换，将实际Checked独立写入并接收一次、普通Lowered一次，再执行全部选择。全部结果成功后才发布批次拥有者；任一根失败释放已产生值并保全空输出。一次视图借用完整重写当前Checked、验证当前Lowered并逐字对应其实际来源packet，再检查全部定义/结果后原子发布全部视图。不能保留准备令牌、布尔PASS、旧摘要或跨调用验证提示；后续调用必须重新验证当前输入。借用要求拥有者保活且输入不可变。

17.73的Source实例接收使用此批次拥有者，共享独立接收产物，仍为每个真实替换分别执行和写出常量配方，完整普通Checker、权限和泛型witness证据保持。公开ABI、schema、opcode、预算和未完成comptime语法/Library边界不变。实际物理分配减少后须重测完整新分母，保留旧固定输入证据；首末故障点不等于完整FI，原门与时限不缩减。

### 17.75 真实泛型 comptime 调用的内部执行接点

Source对依赖词法类型实参的comptime表达式生成真实普通泛型helper，继承原定义的符号binder、约束、模块及名义owner，并在真实调用上显式记录有序类型实参。完全关闭的helper仍不携带无用binder。符号结果只进入普通Built检查；只有普通特化关闭后的真实类型、完整可达闭包和限额通过后才能进入唯一CTFE，不按实例重解释AST。

内部执行入口自动收集本次Program图中实际形成的泛型comptime调用，无调用者函数序号、外池类型ID、Value或PASS。每项保留当前原定义/原调用指令与关闭caller/callee/指令坐标，经17.74拥有批次独立接收和执行。视图完整复验当前产物及实际来源packet，再逐项核真实调用和全部有序替换，最后原子发布。Checked与Lowered的类型ID各属自己的池；类型关系按完整结构检查，不能直接比较外池ordinal。结果与原定义在AST、session及生产者死亡后仍保活，最终释放不分配。

这些结果是编译器内部的站点执行数据，不发布含未绑定comptime的Source程序。公共Program入口的完整常量接回见17.78；Library未来实例与无当前Source节点的站点没有由本执行入口获得权限。全部收费来自原有限ledger，原steps/frame/output/depth和work/allocated/live不变。完整语法接回、规范站点/结果绑定、独立packet、完整FI与正式安全仍须各自完成，不以此准备接点关闭C0/C1。

### 17.76 泛型编译期调用的规范站点与关闭结果绑定

共同construction拥有真实Source caller/指令/helper站点和按站点、有序关闭类型向量排序的结果绑定。词法helper保留调用者的完整binder、约束、模块及nominal owner；调用上的完整符号实参必须逐项对应。绑定仅引用同词法owner下的私有、无运行期参数、无泛型参数的普通literal provider。共同Checker验证实际调用、全部关闭实参及原约束、完整结构结果类型、provider纯字面量边界和helper完整引用库存；同结构的重复键拒绝。名称、相同签名、裸类型ordinal、旧身份或PASS不构成对应。

普通特化只对真实当前调用及完整关闭替换选择provider，缺键编译失败。INSTANCE对应检查独立重做同一选择，保留原泛型Source、普通requirement/private witness以及其他body/effect验证；不在verifier执行CTFE，不抹除关闭来源。投影INSTANCE和Lowered不携带未解决站点，递归来源仍完整拥有原表。表、每项实参、wire读写、clone、清理及失败前缀均使用接收方原有限ledger；最后释放不分配，不退款或重置预算。

由于共同输入布局与Module编码实际增加站点和绑定计数及其字段，Checked协议使用17.6所列实现常量；construction C接口只提供xr_xir_compile_construction_new_v4并要求完整槽事实视图，旧无版本、v2和v3构造符号退休，旧wire拒绝，不保留shim。每个Module在物化目录后编码site_count与各caller/instruction/helper，再编码binding_count与各site/argument_count/arguments/provider；递归来源同样编码。Value24、Call29、Program30、opcode及全部既有预算不变。历史字节保留为拒绝向量，当前固定向量由独立完整字段模型推导。

本节贯通共同规范绑定依赖，无AST typed literal接收核见17.77。公共Program逐实例常量接回见17.78。Library规范站点、完整键与未来实例接回按17.81执行，不得丢弃表而保留运行期helper调用。完整Library资格、全FI与正式安全仍须分别取得，不能将本机制或定向验证视为P11/C0/C1完成。

### 17.77 无AST的拥有式实例字面量接收

内部typed literal接收核只接收17.74的真实拥有式CTFE批次、准确结果数及同一原有限编译context。每次先完整复验当前Checked、Lowered及其实际来源packet，然后借用实际原泛型定义、完整有序关闭替换和拥有值。调用者不能提供Value、外国类型ordinal、AST节点、声明名或PASS。所有语法生产者可以已经销毁；批次在整个同步借用期间保持存活且不可变。

接收方复制可变函数/类型描述头，以真实Checked声明建立库存，复用同一普通常量recipe writer，生成私有、零运行期参数、非泛型provider。关闭实参按完整结构复制并intern到接收池；专化后才出现的新类型无需原本就有本地ID，完整有序向量由返回结果独立拥有。原泛型函数、约束、requirement/private witness、模块/nominal身份和全部原TEMPLATE根效应契约保留；新增literal函数生成普通契约，完整共同Checker重新验证所有body/effect和构造绑定。不会把关闭INSTANCE伪装成无来源Built，也不清空原TEMPLATE来绕过验证。

Array、Nullable、Tuple、struct/enum、标量、String和Unit继续使用原配方语义。私有字段值在其实际声明库存中解析唯一模块及nominal owner，通过17.67同一literal materializer及精确调用绑定接收；不伪造AST/query声明，不由结果类型授予一般私有访问。既有materializer绑定和comptime表完整复制。最终Checked拥有全部函数、类型、字符串、契约及构造信息，批次和生产者死亡后仍可独立packet写读、普通特化、Lowered和唯一CTFE。知道私有provider ordinal仍不授外部运行期入口权限。

整个操作、当前复验、类型接收、配方、契约和最终检查计入原work128000000、累计分配64MiB、live8MiB；不重置、退款或提高steps/frame65536、depth128、policy2/8MiB输出及替换深度128。任一失败不发布部分结果，所有前缀可回收，最后析构不分配。公开布局、schema30/contract75、construction C3和opcode保持。本内部核只负责literal接收；公共Program组合流程见17.78，Library未来实例收集与重定位另见17.81。完整FI、原owner重试、当前全矩阵、正式安全/provider及原C0/C1退出门仍各需真实固定输入证据。

### 17.78 公共Program的完整逐实例comptime接回

文件、文本和overlay的公共Program Source入口接受依赖实际外围类型实参的comptime。源定义始终按真实约束、词法模块/nominal owner及完整TEMPLATE检查；不按实例重解释AST，不隐式捕获外围运行期参数、局部或this。初始Source是未发布的准备输入。自身关闭的表达式仍由唯一Lowered CTFE执行，再在另一真实Source owner中按普通recipe重建；开放helper保留真实符号调用，跨这两个Source库存的预期类型以完整有序binder恒等替换核对，不能把开放类型误当作零实参关闭匹配。

随后普通特化收集当前真正出现的关闭caller/callee及原定义/指令坐标。每项按原独立执行限额进入同一拥有式CTFE批次，完整复验后由17.77接收私有literal provider及必要materializer。当前实参向量属于接收类型池，按完整有序结构去重，站点及键规范排序。没有实际关闭实例时不伪造执行或Value，仍保留所有符号站点。混合关闭/开放、多站点、方法、跨模块私有witness、实例化中新生类型和嵌套comptime遵守同一规则。

最终construction拥有全部站点/当前键/provider绑定，全部原泛型、约束、原函数body、requirement/private witness和TEMPLATE保留。普通共同Checker重新完整验证body/effect/构造和规范对应，成功后才发布Checked及独立query/syntax/dependency快照；query类型池先接收最终新增类型头，已有语义类型ID保持原前缀，显示schema可在其后继续产生。所有函数、类型、契约、向量及字符串独立拥有，生产者和packet字节死亡后仍能独立读写、普通特化、Lowered及运行。

普通特化只在真实站点和完整关闭键下选择provider；缺当前键编译失败，不留下运行期helper替代comptime。嵌套外层literal可消除内层运行期调用，但原Source仍保留完整站点和实际收集键。根局部CTFE失败报告真实批次选择位置，再对应原语法站点；不通过重执行猜失败位置。批次准备前的全局失败不伪造根编号。错误、预算或OOM不发布部分Source，失败/重试使用同一原ledger，所有前缀可清理，最终释放不分配。

原work128000000、累计分配64MiB、live8MiB、steps/frame65536、depth128、policy2/8MiB输出、替换深度128和显式支持target保持。公开布局、schema30/contract75、construction C3及opcode不变。本节实现公共Program接回；Library规范站点搬移和未来键接回另见17.81，完整类型证明与资格须独立闭合。不得丢表后执行helper，也不以本流程或定向门替代完整C0/C1、全FI、原限额、VM/native/mixed、正式安全/provider及生产资格。

### 17.79 拥有式泛型comptime缺键观察

内部待求值接点只接受真实Checked Program Source。普通specializer按实际调用和关闭替换寻找第一个尚无规范绑定的站点；已存在绑定仍选择原provider，全部原泛型、约束、词法owner、requirement/private witness及完整TEMPLATE保留。没有实际缺键时成功返回空owner，不伪造执行或Value。缺键观察仅为编译器元数据，不是关闭INSTANCE、Lowered、Program或可执行资格。

接收方独立拥有完整Source、必要新增关闭类型和完整有序实参；类型ID原前缀保持，新生描述符随完整共同Checker重新检查。每次查询重新完整验证当前Source及其逐字packet对应，再重复真实普通专化发现并核对站点和完整有序类型结构。原生产者、session和packet字节死亡后仍可查询；修改当前body、类型、名称或实参不能凭缓存PASS获得视图。实参必须关闭并满足原helper的完整约束，不按实例解释AST，不清空规范表或TEMPLATE，不把已有绑定重新求值。

所有准备、复制、复验和重试共用原有限compiler ledger；预算或OOM原子失败，最后释放不分配。17.78的缺键普通特化拒绝保持。本观察接点不执行helper；17.80另行提供真实helper求值及Source键接回。Library表重定位由17.81接续，完整P11资格仍须独立取得。原schema30/contract75、construction接口3、Value24/Call29/Program30、opcode和所有预算保持。

### 17.80 编译器专用求值与无AST的Source规范键闭合

内部待求值专化入口从17.79的真实拥有观察构造完整关闭图。它复用普通specializer、完整原Source及TEMPLATE，保留真实Program entry、全部module initializer、原泛型/约束/requirement/private witness及已有绑定。已有键始终选原literal provider；当前缺键仅在编译器专用EVALUATION来源角色中展开真实helper body。共同Checker逐指令证明替换、调用/效果/私有权限与完整实例可达性，并证明固定caller/instruction/callee确属真实站点、关闭有序实参及尚无绑定的实际调用。目的标记仅选择语法，不能代替任何证明。

该角色不进入普通Checked/Library运输、普通再特化、VM绑定/运行/Program或native C发射。它经原完整Lowered流程进入唯一CTFE；原调用、函数值、cleanup、数据和所有执行准入仍生效，只有固定缺键helper可以作为执行根。生产者死亡后的拥有式批次和普通literal writer独立接收真实结果，保留原定义、词法owner、完整约束与全部模板契约，不按实例解释AST、不接收调用方Value或虚假初始化函数。非根选择及当前根、目的、body、来源或packet篡改必须拒绝。

编译器私有packet采用独立XRCEV语法和版本1，普通XRCHK仍严格为schema30/contract75且拒绝EVALUATION。私有头仍为64字节，payload先存little-endian caller/instruction/callee三个u32，再按共同模块遍历存储完整关闭图、EVALUATION来源及完整Source；Source递归的来源至多为普通TEMPLATE，禁止关闭或EVALUATION来源链。长度为完整payload，SHA256覆盖头前32字节与全部payload。独立私有读取完成EOF、所有权、类型、约束、body、可达性及根证明后才发布；Lowered身份绑定整个私有packet，并逐次核对固定根前缀。私有格式不能通过改magic/头、移除前缀或改变来源种类获得普通运输或运行权限。

内部Source接回入口只接受真实Checked Program Source，以原ledger独立接收输入，反复收集实际缺键、构造编译器专用关闭图、按原限额执行唯一CTFE，再由普通无AST literal核接收provider。新键以共同规范顺序插入原construction，有序类型向量完整拥有，原所有站点和已有键/provider意义保持。完整共同Checker复验新增Source后才继续收集；无实际缺键、未实例化或已由外层literal消除的内层调用不制造求值。已有provider可与当前helper body不同，甚至helper当前会陷阱，仍不得清表或重新求值已有键。最终Source仍保留原泛型和TEMPLATE，按普通packet、严格INSTANCE特化、Lowered及VM/AOT管线继续。

任意准备、接收、执行、重定位或预算/OOM失败均不发布部分Source，不退款或重置原账本。真实根局部CTFE失败报告原站点及实际状态，不执行重试猜位置；全局失败不虚构根索引。原work128M、allocated64MiB、live8MiB、steps/frame65536、depth128、policy2/output8MiB以及Value24/Call29/Program30、153opcodes保持；最后释放不分配。此入口实现无AST的Program Source缺键求值与接回，Library表重定位/公开接回另见17.81，本入口不授予全FI、VM/native/mixed或正式安全资格。

### 17.81 Library规范表重定位与公开未来键接回

Library Source保留开放泛型comptime的真实helper、符号调用、原泛型/约束/private witness及TEMPLATE，并将规范站点封入最终construction与独立query快照。Library本身不变为可执行Program。已有关闭表达式仍在原有限ledger上从同一不可变图独立构造真实Program、执行唯一CTFE并接收关闭值；开放预期/结果类型按完整有序binder身份对应，不以零实参关闭匹配误判。未来关闭类型不依赖Library AST、query或原session存活。

普通Checked packet/Catalog接收先完整检查当前产物及全部construction。导入按真实选中module视图映射全部函数，包括仅由规范绑定引用、没有普通CALL入边的provider；映射caller/helper/provider、module/nominal/interface owner、类型头与完整有序类型实参、private witness及精确materializer边。原instruction坐标保持；类型经共同结构intern而非算术偏移。builtin-only且无类型池的Library也拥有规范表接收者。越出实际选择闭包的helper/provider/owner拒绝，不能凭空添加初始化依赖。

导入表和本地开放站点共同按caller/instruction排序，既有绑定以映射后站点和完整有序键重新规范排序；冲突拒绝，不覆盖已有provider。construction独立拥有全部数据，完整普通Checker先证明当前表、类型、约束、body/效果和词法权限后才发布。开放泛型私有member helper须由真实规范站点或结果绑定对应；关闭comptime thunk没有泛型站点，只以私有、零运行参数、非泛型且无额外entry承诺的函数接收，普通词法/调用/效果验证保持，其余准入仍须独立满足。无泛型表的完整Library同样处理，不以空指针代替空泛型库存。只有当前完整construction已证明的规范provider或精确绑定materializer，且满足私有、无运行期参数/泛型/导出或root承诺的关闭纯数据字面配方，才可命名已描述的opaque替换类型；真实EVALUATION根的原站点和有序结果键必须先接入construction，再完整核验provider声明；无站点、错误目的/站点、已有键和只复制结果类型不取得该证明。当前完整body限定为普通literal opcode与精确materializer调用，完整类型约束、CFG、来源/效果及每个字段/构造权限仍须分别通过。不能把该命名规则授给普通调用、字段观察/写入、身份数据或公开入口。关闭实参中的普通数值/Rune类型不因不属于旧直接函数签名子集而被当作未知类型；类型实参不授予字段、方法或执行权限。

公开Program入口以17.80的同一缺键管线接回本地及导入的实际键，不再保留另一套开放调用结果收集路径。已知键保留原provider意义，当前helper body即使不同也不得重算；未实例化或被外层literal消除的内层站点不制造求值。关闭表达式的独立Source接收仍必须完整核验符号库存和最终query类型前缀。新增关闭类型的命名和词法证明必须在结果声明接回时闭合，不能靠公开私有类型、伪造依赖、清TEMPLATE或放宽字段访问绕过。任何失败均不发布部分Program，真实根失败保留原坐标与CTFE状态；没有Library AST时不能伪造语法位置。

所有重定位、排序、完整复验、执行、失败和重试计入原同一ledger；不重置或提高work128M、allocated64MiB、live8MiB、steps/frame65536、depth128、policy2/output8MiB或替换深度128。普通schema30/contract75、construction C3、Value24/Call29/Program30、153opcodes及私有XRCEV revision1保持。最后析构不分配。功能、当前完整类型证明、完整FI、原C0/C1、VM/native/mixed与正式安全/provider须各有固定证据，不能由定向接回推导完整P11资格。


### 17.82 Source 失败诊断与编辑器发布

Source失败诊断的原始line/column始终为一基字节位置，原诊断结构及SourceContext/Final布局不为编辑器坐标改变。可选失败输出使用独立拥有型XrXirSourceFailure：空输出在真实已定位失败时接收规范模块路径，parser来源和可用的零基UTF-16标量；该参数原子切换为此类型，没有旧路径输出签名别名。路径转移及清理不补做分配或work，显式free释放接收拥有权。

模块图在实际parser callback期间复制首个真实消息、模块及原始位置，并在当次文本仍有效时按原ledger投影UTF-16。CRLF是一个编辑器换行，独立CR遵守既有编译器字节列与编辑器行规则；非法边界不夹取、半UTF8/半CRLF不作为位置。Source corpus随后纳入模块的parse错误同样保留真实来源，资源失败不得改报为语言错误或部分成功。

LSP仅消费该失败事实：开放文本核对真实模块与投影并保留版本，关闭依赖使用规范路径编码URI及null版本，不重读已变化的磁盘，也不对入口文本转换依赖字节位置。选中编辑器的独立syntax诊断仍优先；未知来源或坐标保持失败，不生成虚构零位置或空成功。这些事实只有显示权威，不授类型、调用、效果或执行权限。


LSP文档打开、编辑与诊断使用既定64MiB累计分配、8MiB存活量和128000000 work额度，不借用CLI默认额度。发布校验Source文本快照的服务器修订和开放目标版本；真实关闭依赖保留null版本，不能仅因没有编辑器bucket就丢弃已有解析事实。

成功发布者拥有该URI的完整空诊断清除参数；该JSON独立拥有字符串，在文档Source替换时显式转移，不借用已死亡的源文本或ledger。相同URI被新的发布者接管后，原发布者不得再清除它。编辑后目标URI变化先清除旧接收者再发布新结果，两份JSON和序列化体均在首字节写出前准备；准备失败不花费发送拥有权，已被操作系统接受的字节不可回滚，写失败终止发送。

文档关闭清除自身和指向关闭编辑器的既有发布；清除全部诊断同时覆盖关闭依赖与开放文档。无法定位的新语言错误只撤销已过期的自有发布，不伪造当前文本的空成功。清理拥有权不再补做分配或资源work；显式清除准备与传输失败保持原拥有权或进入终止状态，不制造部分JSON帧。
### 17.50 已发布Source定义的历史接收

持续Source拥有者只向下一候选输入提供本拥有者已发布的真实Checked Program和实际注册绑定。历史输入使用独立于Catalog Library的内部模块表示；不重新解析或拼接旧Source，不修改Program的linkage，也不以查询名称构造函数、泛型或名义类型身份。接收复制并重定位完整Checked声明闭包，仍进入唯一Built→Checked→特化复验→Lowered管线。

词法作用域与模块出生身份独立：模块的`lexical_scope=0`表示独立作用域，非零值为同一作用域规范模块编号加一；引用必须在界内，不能指向自身或另一条引用。当前会话输入与准确接收的历史会话根共享词法作用域，普通导入模块继续独立。该关系只替代跨输入的模块私有可见性检查，不授予缺失依赖、私有成员、initializer调用或运行时存储权限。函数、名义类型、slot和初始化归属仍保留准确模块。

作用域关系由拥有式声明、Checked packet、特化来源匹配、效果快照和Program proof保留并核对；所有接收族共用当前权威协议版本，旧布局直接拒绝。普通历史函数、泛型与名义类型正控已通过检查并在VM返回42；这些无历史状态正控不证明旧slot/cell复用、历史初始化仅一次或REPL成对发布。相应运行时对应和完整故障/安全门仍须单独完成。

运行时接收须先把准备中的Source记录绑定到真实封装Program：普通编译器重新推导准确特化/Lowered证明，并核对已验证Program保存的证明摘要及目标。记录拥有接收时产生的模块、函数、slot和类型映射；Checked函数编号不直接作为特化后函数编号。随后同一Source拥有者保留首个实际运行域，只接受该域的后继Instance事务。Program相同不授权另一个运行域。

接收事务在运行域预算内拥有模块与slot路由，直接指向实际出生代；多代路由展平。仅实际出生模块已完成初始化时，接收代才继承其就绪状态并跳过旧initializer；不复制旧值或制造空initializer。读取须继续通过当前静态模块权限、实际出生槽发布状态和普通值准入，收到的槽不能再次发布。

实际Source接收映射与已封装Program证明共同确定准确存储类型根；只有这些根及其组成类型可接收已有类型身份。类型图检查核对这种真实对应，不以同名、相同外形或相同编号建立身份。接收类型池保留出生类型池，形成无环拥有链；共享或已使用的目标不能修改，失败不发布半成品。值及紧凑存储恢复保留对象的实际出生类型和类型池，不把旧句柄改标为当前类型。身份对应不授予Domain、模块发布、borrow、构造或调用权限。

Array的长度、容量、索引读取、reserve、索引写入与追加在接收身份核对后，使用实际数据拥有类型池中的元素类型和布局。只读ROOT_SLOT路径继续指向真实出生槽，并检查原发布状态。路径保存每条数据边的类型池，用准确身份核对静态container与实际container；紧凑叶的打包、解包、图扫描和释放均恢复真实对象头。已有Error抹除视图继续保留Error标签与实际enum拥有者，不能恢复成具体enum标签。接收类型池中新建的Array可以存入出生池的紧凑元素，共享子树的写入仍先复制，副本保持独立。上述类型坐标转换不改变对象头，也不代替Domain或借用权限。

函数深层准入回调使用实际函数对象的出生类型池，核验真实gate、Program、entry、完整声明上界及捕获角色；接收方上下文和原work账本不变，嵌套准入及失败返回均恢复接收方类型池。显式弱化先验证准确接收身份和完整签名上界。规范身份未改变时，新建的无producer印记carrier仍属于实际出生类型池，并保留真实出生gate、entry和捕获。上界改变时，只有普通编译器已证明对应的接收body才能创建接收carrier；不能按外形匹配或复制producer权限。

根执行流的间接调用从实际函数gate选择出生Program的entries、类型池、准入上下文和Cell角色，每个frame保留自己的元数据坐标。同一个Call继续使用原executor、帧栈、深度、resume、取消、cleanup和累计账本；实参准备失败及子frame退出恢复父元数据，不复制或重置work。VM调用实参、间接callee、RETURN及生成C的RETURN/THROW保留真实对象头，不能用接收方数字类型编号重建旧对象的值视图。worker跨Program调用仍要求独立封装的producer与invocation对应，缺失时拒绝，RootNone或Sendable不能代替该证明。

宿主调用旧函数仅为当次执行选择出生代。后续Source存储接收从准确的已发布代开始，不把最近执行的旧Program当作Source发布身份。pending候选、foreign Instance与stopped拥有者仍拒绝；逃逸函数在Source、Instance及调用者Program引用释放后仍保留实际出生Program和拥有的捕获，最终drop释放这些lease。本语义不宣称完整闭包族、额外函数/泛型类型根、完整G2/G3、REPL成对协调或完整资源/安全资格。

Cell读取与写入使用实际出生存储；跨池写入的身份查找在原工作量账本内有界计费，实际存储操作仍检查原Domain和借用权限。普通旧Cell副作用在后继候选失败后保留；只撤销候选的新绑定和拥有存储。I64/String与Cell<i64>历史、嵌套Cell/Array身份和写回已验证；真实Source的旧Cell读写也覆盖VM、native及两个混合方向。Class/Array全部操作、完整闭包/调用族、其他历史类型根与完整G2/G3、P14协调及全部资源/安全门仍未完成。

公共Source REPL拥有者一次性拥有真实Compiler、其Catalog与同一个累计Instance。完整MEMORY输入必须匹配构造时的namespace，经一次解析的真实AST进入同一Source成对事务；正常返回才发布，编译与运行失败不发布新声明，旧普通写入和已扣费用保留。poll/wait/resume/cancel共用真实运行驱动，输出回调期间的mutation返回BUSY。结果、读值与诊断拥有其真实数据，整个REPL及Compiler销毁后仍有效。若实际候选清理继续报告LIMIT/OOM，观察事件报告CLEANUP_FAILED并停止拥有者，同时保留原终态结果，不重新授予额度。

公共拥有者通过原有REPL解析规则接入共同Source检查器。真实类型推导后的非Unit尾表达式生成普通不可变声明、实际slot及typed reader，来源仍是调用者未经改写的AST节点。Program默认入口继续返回i64；协调者通过普通specialization与lowering对应启动该真实reader，初始化只求值一次。共享格式器从实际拥有的返回值准备完整显示，在同一累计输出额度内成功写出后才成对发布；宿主显示失败中止候选并停止拥有者，旧普通副作用保留。后续输入的it选择准确的已发布声明及出生代，Unit与失败候选不替换它；None不显示但发布实际可选值。顶层it声明保留，局部可遮蔽；历史函数继续绑定定义时的旧结果。函数显示采用既有规范文本 `<fn>`。普通与交互历史不能混用。完整CLI资格、原38项、额外代际用例、既有profile/TLS/scheduler行为、完整FI/安全及SDK/provider退出门仍须独立完成。

公共REPL的rooted文本要求真实绝对路径及空namespace，由原Compiler的Catalog、manifest限制和累计ledger发现最近project或SCRIPT authority、lockfile及普通相对导入；无效近层配置不退回SCRIPT。调用者路径和字节只借至begin返回，原AST拥有者的描述不改写；authority的逻辑路径另传共同Source内核，模块图拥有已准入authority和路径副本。交互代的新模块声明身份以真实会话namespace、输入序号和原canonical身份作长度分界；resolver身份与物理I/O根保持原值，历史Checked名字保持出生值。相同文件再次输入及同名同形类型仍有不同声明出生身份；名称和范围观察不能授权历史存储。真实FILE入口在原Compiler累计ledger上解析相对路径、准入最近authority并读取普通文件快照，同一次AST事务拥有字节；begin返回后路径和文件可改变，缺失或非普通文件不退回MEMORY。输入完整性观察在相同ledger上运行真实lexer，开放分隔符和未终止字面量需要续行，其他语法错误留给原parser；pending、重入及资源失败保持观察输出不变。CLI的repl --module-id接入该拥有者，保留十个交互命令，.load调用FILE入口，.vars读取真实绑定，.type使用普通非发布查询。历史Program的时钟/时区/计时器指令保原host语义与效果，不扩大普通库导入范围；yield与计时器只以真实epoch/wake恢复，Task subject观察不授予执行权限。原38项及其余完整退出门仍须迁移和验证。

结构体字段读取先由出生arena与序号经原精确接收表取得当前arena的本地类型，再执行原值准入。跨池查找计入当前work额度；不按形状授权、不重标记carrier、不把出生序号直接当接收池序号。无关的同形arena、缺失work及越界字段仍拒绝并保空输出。

可见REPL名字和类型显示事实在候选执行前由真实Source声明准备，只有成对发布后才替换公开观察；内部结果及函数值槽不进入用户声明计数，当前it另有明确标记。函数声明在根初始化中构造一次真实函数值并保存到普通不可变私有slot；读取经该slot的真实出生reader，不调用用户函数体。观察中的出生Source序号、名字及类型文字不能授予编译、构造或执行权限；没有已准入显示文字的类型以缺失观察表示，不能编造替代名字或因此拒绝合法输入。

.type接收一次解析的单个表达式，在共同Source检查器中求值并调用真实typeName逻辑，返回拥有的String。该临时候选只能中止，Source发布入口也拒绝发布它；旧普通副作用和累计费用保留，可见元数据与it不替换。赋值和Unit表达式同样按真实typeName语义处理，不拼接或渲染源码。CLI调用者已接入真实公共拥有者；原38项以及完整profile、生命周期、资源和安全资格仍须完成，公共观察与查询用例不替代这些退出门。


跨输入的可变Array push通过出生Program中的普通已检查操作函数修改其真实Cell；接收方只传已求值一次的精确元素值。这个函数在出生模块内执行SLOT_LOAD/CELL_PLACE/ARRAY_PUSH，不将Cell作为返回值泄出，不直接访问外模块slot，不复制另一个可变存储。普通只读Array访问调用真实出生reader，const写入仍拒绝。操作函数的序号和完整签名来自原Compiler拥有的语义记录及实际Checked接收表，并随其深拥有、收费及销毁；名称观察不授予权限。该接线不代表全部Array/结构路径/ref或额外可调用族已经完成。原REPL夹具迁到现行语法：类字段不写var、构造器写init；空结果由有准确Optional返回类型的匿名函数产生，独立保不显示、it存在及用户绑定为零的预期；无上下文null与旧字段修饰符继续拒绝。

公共C写入借用真实Value，通过最新已发布可变声明的普通出生writer执行。writer的准确Checked签名经特化与Lowered对应登记到同一Instance；名字只选择声明，实际参数类型、arena身份、出生权限和运行预算由普通Instance准入决定。不转换或重标记值，不隐式创建声明，不发布新输入或替换it；const、函数声明、缺失名字、错误类型及无关同形arena拒绝。pending与回调重入返回BUSY，写入共享原累计ledger并在返回前清理实际activation；失败清理停止拥有者。旧函数仍读取同一出生Cell，返回的拥有读值可在整个拥有者销毁后存活。原字典测试以显式类型声明为前置，保真实C写入/读取、覆盖数量不变及缺失输出为空；损坏真实Checked类型表或函数范围不能授权后续输入。

Class字段读取和即时贷款也保真实出生carrier：VM以当前已检查operand类型准入，值存储经原精确类型接收表回到真实owner arena，Class贷款、模块存储、worker和字段权限继续由原检查决定。历史Cell与Class的carrier序号不当作当前池序号，不重标记或按形状授予权限。

宿主产品共用本机Lowered目标和Instance默认配置；后者重置全部trace/provider上下文并安装真实系统时间provider，调用者随后显式设置输出与预算覆盖。Compiler保存已准入目标，REPL沿用同一值；目标/ABI观察与旧profile名字均不授予权限，真实Catalog、Checked、sealed Program与Instance仍决定准入。缺失目标或错误Value ABI在Compiler构造前拒绝且不扣资源，错误配置前缀保持输出不变。

公开交互调用总是选择显式拥有者，不按线程中最后创建的VM选择会话；多个拥有者各保Compiler账本、Domain、执行器、回调上下文及终态寿命。普通Array分配的同步根使用执行器内联的真实根Call，不创建子Task；go才在同一拥有者中建立真实子Task及FIFO。子Task的yield由共同执行器调度，根的真实对外yield才按观察到的epoch/wake恢复。一个拥有者销毁不改变另一个仍待执行的子Task；拥有读值和结果在两者销毁后仍有效。这些入口检查不代替完整worker/ref/Task、资源与安全资格。


### 17.51 公共 Task 的终态数据观察

公共拥有型 Task 可将已经完成的真实终态复制为独立拥有的 Result。观察成功返回 OK；调用者再读取 Result 的 RETURNED、THROWN、PANICKED、CANCELLED 或其他真实终态。终态自身的 LIMIT/OOM 不能与复制失败混淆：只有内核实际复制出的完整结果才可发布；复制或最后外壳分配失败保持空输出。读取和拷贝继续消耗原 Task Domain 与原 Compiler 的累计账本，不重置资源或访问已经死亡的 Compiler。

Pending 只返回 BAD_STATE，不分配结果外壳、不推进、等待、取消或取得 executor lease。重复观察与 alias 保同一真实终态；Task、Program、Compiler 和 Instance 可以在成功后释放，结果继续拥有准确类型、Error/Panic 与 UTF-8/NUL 字节。结果数据的拥有不授予 Task 执行、跨 Instance、Class 成员、借用或 callable 权限。Array 和名义成员的受信内核 getter 不能因存在而直接成为公共权限；完整访问与推进 lease 仍须实际 owner 的独立接收和验证。

### 17.52 公共 Source 的解析失败诊断

格式有效的宿主请求遇到源码语法错误时，file、text、AST 编译以及 REPL 输入和类型查询返回 INVALID。诊断接收实际解析器的首条消息、行列和失败模块路径；导入语法错误指向被导入文件，MEMORY 根没有物理路径时为 NULL。消息与路径由诊断拥有，调用者输入、AST、Compiler 或 REPL 销毁后仍有效。请求诊断与否不改变语法失败状态，拥有诊断消费者的解析不另向进程 stderr 打印错误。

坏宿主请求仍返回 BAD_ARGUMENT。解析或诊断接收中的真实 OOM/BUDGET/IO 保留资源失败，不映为语法错误。普通语法失败不发布 Program 或新 REPL 声明，且同一 Compiler/REPL 可继续接受合法输入；资源失败保持既有累计额度与粘滞状态。

### 17.53 公共 Source 的 NUL 字节拒绝

显式输入长度中的 NUL 和实际源文件中的 NUL 在解析前被拒绝，合法宿主请求返回 INVALID。诊断使用真实验证位置的一基行号和字节列、固定消息 `source text contains an embedded NUL` 以及拥有型失败文件路径；MEMORY 根路径为 NULL。导入错误指向该被导入文件。诊断可在源字节、路径、AST、Compiler 和 REPL 销毁后继续使用，同 owner 后续合法输入仍可成功。

NUL 验证具有独立的 SOURCE_INPUT 来源，不伪称 parser 回调。根文本、rooted overlay、真实文件和 AST/REPL 扫描继续使用各自原累计账本；诊断或路径接收失败保真实 OOM/BUDGET。不可表示的行列返回 BUDGET。失败不发布 Program、新声明或 authority，不回退 SCRIPT，不在清理时分配。run、check、check --syntax-only 和 REPL .load 报告实际失败位置；语法检查仍只检查被指定文件。

### 17.54 公共 Source 的拥有型 Program 接收

公共 Source/REPL 的 Program 构造消费真实 Lowered Input 与 Final 的共同拥有型接收者。内部转交只移动实际物理 owner，不保存语义验证结果、不授执行权限；外部 packet 只借用当前同步输入，由 reader 解码成同一种拥有型 Input。接收者在准备前和准备回调完成后独立验证当前语义、完整声明、body、layout 与实际描述符，成功才一起转交 Input、入口及参数表，失败保全调用者 owner 和空输出。Program 直接保活所接 Input 的规范声明，销毁和失败清理不申请新资源。

出生函数的 Source 对应关系通过真实特化映射及新 Lowered body/layout 与 Program 所拥有的 Input/Final 比对建立，不以 wire 摘要相同代替该接收证明。模块 lexical_scope、storage 和既有出生身份继续逐字段核验；函数、成员、ref、Task 的执行权限仍来自真实 Program/Instance/Call。

此接收布局使用 Program ABI33；Value24/Call29 和 Checked30/semantic76 不变。旧 Program32 及更早前缀拒绝，不保留借用 Proof/layout reader 或兼容别名。SDK 的 Packet/ProgramSpec 真实布局由独立声明模型和宿主 C11 核验；完整旧 SDK 向量继续保存为拒例。全部复制、深读、比对、失败与寿命继续使用原累计账本及既有首错状态。


共同Checked身份为wire32/semantic90：保留词法scope与module storage、CTFE稠密分母和materialization/site/binding，统一Map/Set/View、Generator/Iterator与全部十一条Channel操作。类型tag为Map9、Set10、Slice11、MutSlice12、Iterator13、Channel14；CELL_STRING_APPEND为153，Map/Set为154–175，View为176–183，Generator/Iterator为184–189，Channel为190–200。Value30/Call35/Program36绑定实际对象与借用回收、YIELDED及Channel等待/计时、拥有式Input和Generator接收协议；共同scalar仍为16字节，CallConfig含TimeProvider为168字节。SDK的SourceModule测量使用4600–4608，HashRequest使用4700–4708，独立自然布局模型共380字段。完整五方旧包在任何接收分配前拒绝，空及占用输出均保全；完整历史字节和独立字段模型保留，不能以生产writer输出更新golden。Final唯一拥有角色、捕获和条件根事实，不恢复已删除的第二清单。名义权限必须从当前canonical pool实例读取，声明序号不能替代泛型实参或pool身份。C11策略和SDK身份使用同一32/90边界；组合源码不自动取得各父输入的测试资格。

### 17.83 Iterator 与 Generator body 规范开发切片

Iterator使用唯一Type池中的元素描述符kind11。编号9/10属于固定Map/Set输入，不能表示Iterator；本独占输入在接收其治理实现前拒绝这两个编号。操作153–175保留给相同固定输入，缺少实现时没有任何准入stage；GENERATOR_YIELD为176。参数数组、result、flags及nominal字段均为空，parameter_span等于元素的真实span；元素可为Unit或已准入普通类型，内部Cell、未知类型及自身/前向边拒绝。同元素描述符不得重复。Checked沿现有kind/span/element字段编码，独立重读、克隆、定义上下文、普通泛型替换/推断、访问与Lowered验证仍检查真实元素。协议版本只由§17.6定义，本切片不增加公开Value/Call/Program字段或布局。

Source的Iterator<T>类型拼写绑定stdlib/types/iterator.xr及prelude唯一注册；共同生成器拥有完整声明、真实位置及源码指纹，不以同名用户声明或接收上下文制造原生权限。泛型元素没有额外Sendable要求；隐藏frame可能保存非Sendable环境，因此元素Sendable不构成Iterator的Sendable证明，Task<Iterator<T>>仍拒绝。

有真实yield的Iterator<T>函数按所属词法body标记Generator角色；不信任旧analyzer的is_generator，也不把嵌套函数的yield算入外层。角色保存在既有FunctionIdentity的独立GENERATOR位；NoSuspend义务只读取自己的位，不能把非零角色当作NoSuspend承诺。合成defer helper不继承外层Generator角色。规范GENERATOR_YIELD操作的指令类型为Unit，可选操作数必须匹配Iterator真实元素；Unit元素没有SSA载荷。声明结果仍为Iterator，generator body的正常RETURN完成类型为Unit，因此产值与EOS不同。当前可验证范围包括真实Source→Checked独立重读→特化/Lowered→VM及真实生成C的本机执行，含调度Coro.yield()与yield ()的区分。

Generator独立输入的认证拥有式Cell、nth消费及词法循环关闭以Checked89/Call34原子接收；当前五方组合使用wire32/semantic90及Value30/Call35/Program36，并保留当前独立元数据和共同Call/Instance布局约束；Iterator需求动作、四种内部等待和单消费者私有存储继续沿唯一协议。完整旧Value24/26 Domain前缀在访问新字段前拒绝；完整旧73/74/84/85/86/87/88包在头部拒绝且不分配。新Generator完整包从独立命名字段模型构造，正例与角色、元素、Unit载荷、ref参数及未知位拒例不得以product writer输出推导。generator入口必须具有封闭Iterator结果，产值经共同Call的拥有式YIELDED状态转移；正常完成返回Unit。取走产值恢复同一frame就绪，不分配wake；只有真实调度挂起产生wake。普通结果take、Task终态和resume都不能消费产值，取消须释放尚未取走的owner。

Source对真实generator声明的直接调用语法生成唯一GENERATOR_NEW177；普通CALL/FUNCTION_REF/GO操作仍不能执行body。创建在当前认证view下按封存Program的真实调用者/指令站点选择完整callee、结果和参数数；相同latent证书与独立provenance接收检查保留完整特化身份，创建不执行body，也不继承body的立即挂起/语言错误。每个Iterator在原Instance执行器和同一预算下拥有独立非移动Call frame；停驻producer不阻止普通root返回。最后一个外部owner释放只发布关闭信号，由共同FIFO执行器迭代取消并完成cleanup；Instance关闭先排空活动producer再退休代码，终态Iterator仅持有类型Arena和Domain存储。未启动producer的defer没有注册，关闭不得凭空执行。没有增加共同Call/Instance字段。

Source命名嵌套函数和匿名函数中的真实yield现在同样产生独立producer body；闭包值引用普通工厂，工厂仅以相同封存GENERATOR_NEW创建producer。闭包调用不执行producer body，命名闭包的自引用也指向工厂。拥有式常量String及Array逻辑快照可进入隐藏参数并跨挂起，普通泛型特化保留相同类型和capture对应关系；创建者修改原Array不改变已捕获的快照。词法函数清点为实际含yield的闭包独立保留工厂，不以旧analyzer标记授予角色。外部ref捕获仍精确拒绝；内部视图尚未接通。

可变捕获保留既定共享Cell身份，不能以值快照替代。GENERATOR_NEW沿真实操作数向producer参数传递拥有式来源；只有完整来源为OWNED且角色为OWNED_CAPTURE的Cell可进入隐藏frame。SCOPED、MODULE、UNKNOWN及混合来源均拒绝，未绑定的Cell参数也不能授予拥有式角色。Source直接ref参数与外部ref捕获继续拒绝；Program接收重新推导角色，真实Instance工厂从不可变权限表取resolver，frame准备再次检查Cell未借出且非模块存储。公开低层构造没有resolver时不能制造此权限。拥有式参数不建立跨挂起贷款，清理helper仍按原LEXICAL_CLEANUP协议借用父frame；代码退休前排空，逃逸产值保持自己的拥有权。

Source hasNext()/next()绑定完整治理声明的native身份8（6/7保留给固定Map/Set），分别生成ITERATOR_HAS_NEXT178/ITERATOR_NEXT179。两操作以Unit控制指令、一个真实Iterator操作数和独占正常/错误后继表示；正常值通过INVOKE_RESULT取得bool或元素，Unit没有SSA载荷。二者均MAY_SUSPEND；工厂值携带producer的延迟Error事实，消费错误后继读取该事实，不能使创建立即throw。普通copy/local/参数传递保留身份，同一个Iterator在同一时间只能有一个已绑定消费者，self/重入/第二驱动准确拒绝且不扰动原等待。

消费者通过现有Call等待槽保留拥有式lease，wake同时认证executor、activation、世代及ticket。hasNext保留已产出的缓存值，重复查询不推进producer；next只转移一次缓存owner。缺少缓存时只由共同FIFO执行器推进独立producer，不在回调内递归执行后端；Coro.yield只让出调度，不交付值或EOS。producer完成全部cleanup后再交付终态。正常耗尽/关闭的hasNext为false，next以既定E0432报告；真实producer Error/panic保留供后续消费准确观察。消费者取消解绑并请求producer关闭，最后外部drop和Instance关闭仍由同一执行器排空。

宿主wake选择属于当前root operation，即使实际外部请求来自独立producer或Task。root取消成功立即撤销已选宿主票据；仍独立存活的Task等待在后续poll重选新票据，旧票据不能先于producer取消排空被再次接受。经过完整身份认证的自驱动是运行失败，沿原frame的结构化退出执行已登记cleanup；错误Domain/世代/身份仍按协议错误关闭。真实Source标准time.sleep、两级producer的Timer等待、正常/取消/stop/free/drop、伪票据、自驱动和循环第二消费者已有定向VM/native及两向mixed验证；这不代替完整外部事件、并发、FI和安全矩阵。

Source nth(index:i64)绑定相同治理声明并生成ITERATOR_NTH180，以Unit控制指令、Iterator与精确i64两个操作数及独占正常/错误后继表示。它丢弃当前位置起的index个产值，再转移一个产值；index为0等同next，负数在推进producer之前报告E0430，跳过期间耗尽报告E0432。每个被丢弃的owner立即释放，Unit仍是一个产值。消费全程保留同一消费者绑定，通过现有FIFO执行器逐项推进，不使用C递归；真实Timer仍按原请求等待。既有WaitRequest.after_ms仅在内部NTH等待中保存剩余丢弃数，每次递减使旧token失效；它不会成为宿主Timer时长。取消先解绑，再完成producer清理；错误与panic沿原后继传播，终态错误保持可重复观察。

Source对内建Iterator<T>的for-in只求值一次接收者，并通过相同hasNext/next规范操作逐次取得拥有式值；Unit绑定没有SSA载荷，循环变量保持只读且每次迭代闭包独立捕获该次值。进入循环前登记真实词法cleanup helper，continue保留登记，break、return、throw、panic和取消沿既有cleanup frontier关闭；Array快照和范围循环保留原路径，不登记Iterator helper。普通T泛型参数域不因Iterator<Unit>循环而扩大。

自定义值的for-in沿同一普通方法规则只调用一次iterator()，得到规范Iterator后复用上述词法循环。名义类型的READ方法与声明接口上的泛型见证保留可见性、完整参数/默认值、泛型证明、调用效果及真实Source引用；不是按方法名制造权限。ref receiver使用原可写路径和一次求值的选择器，普通factory返回后结束借用，不能从值副本恢复写权限；真正含yield的方法仍禁止保留外部ref参数。方法所属真实body的yield登记相同Generator角色；每个READ或静态生成器方法的公开身份是普通创建factory，原body成为私有Generator入口。直接调用、绑定方法值、静态方法值及声明接口见证均选择同一个公开factory；默认参数归属该factory，词法receiver与body局部仍归属原方法声明。factory只用GENERATOR_NEW创建停驻producer，不用普通CALL执行body。声明的函数自身no_suspend约束创建，不能误约束可能等待的producer；参数义务仍保持其真实声明类型。已验证的自定义入口包括普通/生成器方法、逃逸绑定值、泛型方法值、显式调用、声明接口见证与见证值、静态方法默认参数、工厂真实等待/抛Error和ref factory。prelude Iterable治理、其余receiver/callable捕获与worker上下文的完整适配、标签/tuple等循环头及其余合法协议仍未完整接通，不把普通用户接口改称已准入的内建Iterable。

内部ITERATOR_CLOSE181是一个Iterator操作数、Unit结果、独占正常/错误后继的生命周期控制；它不新增Source close()方法。关闭跳过普通producer body，仅由共同FIFO执行器完成已经登记且不抛语言Error、不发生语言挂起的cleanup，再恢复消费者。内部WAIT_ITERATOR_CLOSE7沿既有Call等待槽认证全部身份，取消期间保留该join，不重复入队或提前解除。它没有语言Error或挂起效应；这不是允许用户defer调用hasNext/next、time.sleep、Coro.yield或抛Error，E0387/E0392义务保留。已终态关闭返回Unit，不重新抛出sticky body Error；执行失败和panic仍沿共同退出协议传播。

普通闭包factory返回Iterator或Task时，唯一Error CFG分别保存调用逃逸Error与返回值携带的延迟Error，沿相同封存actual边求固定点。已知空集合不被物理类型改写为未识别Error，真实不安全或未知集合仍拒绝GO。Task activation创建但不消费producer时，不因body的ROOT需求提前拒绝；冷丢弃不执行body或未登记的defer。实际推进必须同时检查producer及消费者执行角色，在hasNext/next缺少缓存及nth每次中间丢弃后再次推进之前拒绝非法worker body；缓存/终态交付及内部关闭不执行普通body。已准入worker producer在实际frame准备完成后复验全部输入，并从相同封存GENERATOR_NEW latent边选择完整上下文，写入现有producer frame的invocation字段；名义worker资格不能代替该证明，Cell仍须OWNED_CAPTURE、同Domain、未借出且非模块存储。当前静态消费来源ROOT精度尚未完整闭合，运行防线不授静态资格。

认证Instance的普通Call若将较精确callable实参交给同形状的较弱物理形参，须先通过既有weakening关系与完整值/gate准入；只在真实活动caller view下为尚未发布的callee frame建立独立拥有式carrier。原实参、声明与效果分类不改；承诺加强、参数/结果/模式变化、损坏值及外Instance/Arena仍拒绝。失败在frame发布前回收部分拥有者，OOM/LIMIT保留原状态；宿主start和没有认证view的低层Call仍要求精确物理类型。这是值表示转换，不以较强实参替代callee执行权限；固定/opaque来源及潜伏worker资格继续沿同一actual proof复验。

认证Instance的weakening若输入已持有私有Fn创建站点身份，必须先以当前Program/Effects owner、真实站点、目标、完整capture binding与原站点类型到当前carrier类型的单向弱化关系重新认证，再保留同一来源；没有来源的公开构造不能据此制造站点。输出carrier仍使用目的广告类型，原输入不变。来源只用于核对真实环境，固定UNKNOWN/ROOT及全部原SSA当前输入仍由同一封存方程与执行边复验，不能从来源地址恢复较强权限。关系读取与身份检查消耗实际Call及Domain工作预算，失败不发布carrier/输出，保原OOM/LIMIT和代码owner回收。

绑定struct/Class方法值保留真实接收者环境；Class捕获沿同一调用方程图保存当前完整ROOT/UNKNOWN/KNOWN关系，执行接收同时核对真实对象的模块发布状态，不能用物理local擦掉UNKNOWN或选择历史较小环境。局部、直接创建且身份未逃逸的函数载荷Cell，将初始化及全部写入的真实生产者合并到同一SSA关系，独立接收重新验证每条下降来源；别名或逃逸Cell不由此获得精确来源。原opaque函数承诺仍保留，显式未决返回类型不因返回值真实来源被加强。已验证子集包含绑定struct/Class接收者、返回接收者后绑定、PHI与参数传递，以及Cell重新绑定后的冷创建；完整消费ROOT、其余隐藏环境与借用规则仍需独立闭合。

这些是规范类型、body、工厂、hasNext/next/nth与内建Iterator循环关闭的开发输入，不授完整Generator或Channel资格。Program封装仍核对真实角色/自有body proof，普通Instance.start/Function拒绝直接generator body；低层驱动不替代认证工厂。当前子集已覆盖真实VM/native及双向混合producer/consumer、已启动清理、多activation和root更换；完整Iterable/自定义协议及循环头、其余隐藏环境/内部视图、完整等待竞争/取消/GC/代码lease、原全部FI/预算/安全和平台矩阵仍须实施与资格验证。没有增加Source close()方法。

此固定组合仅在Workspace保留producer与Class发现。Generator/Iterator来源、完整捕获列、Error绑定及运行期当前输入匹配共同消费唯一不可变Final的角色与捕获关系；旧coverage rank和构造结论均不授予权限。此前定向结果只对应原固定输入，此接收组合须重新定向验证，不授完整能力资格。

### 17.58 治理库配方的普通READ参数展开

已准入的整数、Float/Bool/Rune、String方法及Array的contains/indexOf/join/clear、get/set/push/reserve/withCapacity、pop/shift/unshift/reverse/resize/fill、entries和concat沿同一真实SourceCallSyntax、静态Tuple展开及有序参数worker接收READ实参。固定声明身份、接收者权限、签名与操作契约仍先核实；调用者池中的具体参数类型不被重解释成被调用者泛型参数。共用indirect和可变READ参数作用域只保留该类型归属，不生成间接调用或授予Function/借用权限。所有值仍沿原普通转换、类型/权限检查和配方进入XIR，不改写AST或制造语法替身。

接收者先求值，展开源各求值一次，普通字段保持静态顺序，零字段展开仍在原位置执行。普通Unit实参仍占一个逻辑参数，不能因零宽SSA而擦除。Tuple字段只提供READ值，不能满足ref参数；可写Array接收者仍经原真实place/权限检查。get、entries和concat在展开参数可能重绑根时保留原接收者快照；变更配方在参数完成后读取已绑定place的当前值，fill缺省end取该当前值的长度。concat的可变READ形参重复接收者的已实例化Array类型，共用展开器按实际宽度增长私有entry向量并计费复制，不先求值展开源、不预留最大参数数；全部实参快照完成后才构造候选结果。已有COW、UTF-8/NUL、nullable和调用者泛型类型语义不变。

全部观察、计划存储及转换消耗原Source账本，Checked/Lowered和CTFE闭包、类型/identity、steps/frame/output与原预算继续完整复验。普通Array回调可按17.55/17.56使用真实内部Function和cleanup；这不代表未准入的sort/迭代/指针成员、core intrinsic、普通Unit形参、完整库模板或P12已经完成。脚本根的运行期顺序验证不开放编译期外部状态或库私有var。

### 17.60 Array回调的有序上下文参数

map/filter/reduce/forEach/find/findIndex/every/some的普通READ实参及Tuple展开沿共同CALL参数计划，接收者先保留快照。map/filter/forEach保持已有单参数或元素加索引双参数规则，其它谓词保持元素单参数，reduce保持accumulator和元素双参数。回调头观察不执行捕获或函数体；map的结果由真实回调体决定，不制造泛型U或把Unit结果占位当成确定返回类型。reduce从initial的真实字段计划取得类型及有效自动读取层，callback值仍先于initial完成。

Tuple字面量各字段保有原语法、原owner与表达式计划；嵌套展开传递相应字段上下文并在原位置求值，原Tuple值来源保一次求值与真实投影。共同完成器按顺序消费同一计划，零字段展开不擦除副作用，普通Unit仍是逻辑参数。闭包参数上下文可以保持返回结果开放，最终转换仅填入实际结果，原参数模式、完整callable执行契约和效果/ROOT检查仍生效；无上下文或开放结果字段保真实ROOT合并证据。所有存储、观察、效果及转换向原账本计费，不预执行或用AST替身改变求值。

回调中的局部可变捕获仍按真实Cell/借用、cleanup及CTFE闭包权限处理；脚本运行期副作用例不授库var或编译期外部状态。上述参数路径不代表全部库模板、未准入Array成员、完整资源/性能/安全门、P12或322保护已经完成。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 17. Compilation Pipeline

> Sources of truth: `src/frontend/`, `src/ir/`, `src/vm/`, `src/aot/`, `src/toolchain/`, `src/app/cli/xcmd_build.c`, and `src/app/cli/xcmd_compile.c`.

### 17.1 Two Execution Paths

```
source (.xr) -> lexer -> AST -> analyzer / canonical evidence
   -> xi_lower -> Xi IR -> optimization
        |-> tagged representations                  -> xi_emit -> XrProto -> VM
        `-> native representations + backend lower  -> C source
                 -> host/cross C toolchain -> native binary
```

Xray currently has no JIT. `xray run` and default `xray build` use the bytecode/VM path; `xray build --native` selects AOT.

Both paths share the parser, analyzer, module graph, **Xi IR**, and runtime semantics. They diverge inside the Xi pipeline at representation selection and backend lowering (`xi_pipeline_default_config` versus `xi_pipeline_aot_config`): the VM path uses the tagged representation policy, runs neither select-rep nor backend lowering, and emits an `XrProto` through `xi_emit`; the AOT path runs select-rep under the native representation policy plus backend lowering, and then generates C from `src/aot/`. Their output representations and backend optimizations therefore differ.

### 17.2 Frontend

- Lexer: `src/frontend/lexer/xlex.c` / `xlex.h`, with `xkeywords.def` as the keyword table; input must be valid UTF-8.
- Parser: handwritten recursive-descent and precedence expression parsing in `src/frontend/parser/xparse*.c`, producing an `AstNode` module tree.
- Analyzer: `src/frontend/analyzer/` performs name, type, generic, visibility, ownership, capture, and error-set checks.
- Canonical evidence: `src/frontend/canonical/` plus the module/toolchain layer stabilize cross-module facts for backend consumers.

### 17.3 Bytecode and VM

`src/frontend/codegen/xcompiler.c` runs the analysis pipeline (type inference, monomorphization, escape analysis) and then delegates to the Xi IR pipeline `xi_pipeline_compile_program` for lowering, verification, optimization, and bytecode emission, producing an `XrProto`; there is no bytecode path independent of Xi IR. The single opcode list is `src/runtime/value/xinstruction_table.h`; the VM lives in `src/vm/`. Its register-oriented instruction set includes property/call fast paths and dedicated coroutine, error-channel, and tail-call operations.

The standalone `.xrc` product is removed. `xray compile file.xr` requires explicit `--format c|header --output FILE.c|FILE.h` to emit an offline C source/header bytecode container for compiler development. The `bytecode`/`bc` formats and `.xrc` outputs are rejected before isolate creation, and the runtime does not execute XRC. `--format c` here is **not** the native AOT C backend.

Bytecode must serialize extern aggregate layouts and the target ABI fingerprint in deterministic order. Before execution, the loader must validate layout depth, recursion cycles, field bounds, total size, trailing data, and ABI compatibility; corrupt or target-mismatched input is rejected rather than falling back to host layout.

### 17.4 Xi IR and Optimization

Both paths lower the program to Xi IR in `src/ir/`; they differ in optimization level and representation policy — light and tagged for the VM path, full and native for the AOT path. `xi_pipeline.c` / `xi_pass.h` organize passes including SCCP, DCE/CFG simplification, inlining, devirtualization, tail-call rewriting, escape/ownership processing, loop transforms, GVN/PRE, bounds-check elimination, and vectorization. The enabled set depends on optimization level, target, and legality; the existence of a pass does not guarantee that every program is transformed by it.

### 17.5 Native AOT

`xray build --native file.xr` uses the prepare/verify/representation/container/link plans in `src/aot/`, generates C from Xi IR, and invokes a host, Clang, or Zig C toolchain. Hosted native binaries still link the Xray runtime; `--profile freestanding` uses a restricted freestanding capability set. Consult `xray build --help` for current `--target`, `--toolchain`, `--cpu`, `--lto`, and related options.

Native AOT does not emit machine code directly from SSA and is not a JIT; the selected C toolchain produces the final machine code.
### 17.6 Staged XIR Contract

Current internal protocol revisions are defined only by the implementation constants below.
Language sections describe responsibilities rather than duplicating incrementing numbers.
Every admitted family shares these revisions; sections do not select different protocols.
Older versions reject without compatibility readers or adapters.

| Protocol | Authoritative revision definition |
|---|---|
| Value boundary | `src/xir/xxir_value.h`: `XR_XIR_VALUE_ABI_VERSION` |
| Resumable calls | `src/xir/xxir_call.h`: `XR_XIR_CALL_ABI_VERSION` |
| Immutable Program | `src/xir/xxir_program.h`: `XR_XIR_PROGRAM_ABI_VERSION` |
| Checked wire | `src/xir/xxir_checked.h`: `XR_XIR_CHECKED_SCHEMA` |
| Checked semantics | `src/xir/xxir_checked.h`: `XR_XIR_CHECKED_CONTRACT` |
| Construction C interface | `src/xir/xxir_construction.h`: `XR_XIR_CONSTRUCTION_C_INTERFACE_VERSION` |

Immutable Construction also owns a complete module-slot inventory. `XrXirSlotFact`
contains the actual dense `slot` ordinal, UTF-8 `name` bytes and `name_length`, and
an `exported` value of zero or one. Names have no terminator guarantee and contain no NUL.
`XrXirSlotFacts` is the complete read-only view. Even zero slots require an explicit
non-NULL view with NULL rows and zero count. The sole `xr_xir_compile_construction_new_v4`
receives the unchanged five-field `XrXirConstructionSpec` and that view, copying
all rows and name bytes into its receiving compiler resource owner. Retired constructor
symbols have no aliases. `xr_xir_compile_construction_slots` borrows until that owner
is freed; a missing owner returns NULL. Complete checking compares the actual Module
slot denominator, dense ordinals, module ownership and mutability; a mutable slot
cannot carry an exported flag. Checking precedes any no-nominal or Lowered early return.
Module, Declarations, Slot and nominal Spec layouts are unchanged. Source produces
actual declaration and implicit-declaration names. Library/history relocation keeps
the authentic names and flags; query aliases cannot rewrite them. Clone, literal
materialization, lifetime relocation, comptime, specialization and lower retain the
complete component, and SourceFacts compares it with the current owner.
Every Construction appends a mandatory u32 slot count after nominal rows,
materialization rows and the comptime table, then u32 ordinal, u32 name length,
exact name bytes and u32 exported per row, including recursive provenance sources.
Revisions follow the implementation constants in this table; old packets reject.
These slot-name/export facts grant no cross-module read, initialization, write or
runtime historical-storage permission. Public-state reading requires separate admission.

The new compiler has one stage order: `Built → Checked → specialization and
reverification → Lowered`. This section freezes the nongeneric scalar subset;
the preceding legacy product implementation has not migrated and no CLI cutover
is claimed. Ordinary generics are checked against constraints at definition and
specialized on Checked. Explicitly derived content is checked again. Ordinary
instances close before immutable executable-image sealing; the VM executes Lowered.

The initial internal subset admits unit, bool, and i64. Scalar copy preserves the
value; signed i64 addition wraps modulo 2^64; equality and signed less-than produce bool; branches
require bool; returns match their declaration. Parameters in this internal subset
are bool/i64; unit is a result/terminator type without a value ID. Managed values, borrowing, generics, and new source spellings are absent;
unsupported operations reject. Internal direct calls are defined below.
Blocks partition instructions, are reachable from the entry, and end in exactly
one terminator; entry has no predecessors. SSA uses require an earlier same-block
definition or a dominating definition; unit instructions do not produce values.
Abstract copy belongs to Built/Checked and physical scalar-copy to Lowered;
changing a stage tag is insufficient. Transitions reverify and copy all metadata,
publish no partial artifact on failure, and never borrow input storage. Structure,
types, dominance, and verification work are bounded. Unknown stages, operations,
and types reject. The exact internal fields are verified by assertions such as
`test_xir_stages`; these assertions do not grant execution qualification.

Internal scalar execution is verified by `test_xir_execution` and `test_xir_native`.
The sole target is the 64-bit-pointer, little-endian value model with the current value boundary ABI defined in this section. Layouts depend only on pointer width and byte order, so every 64-bit little-endian host, including x86_64 and AArch64, executes the same images; other hosts have no XIR execution target and `run`, `test`, `check` and the debugger reject explicitly. Layout
queries include type, target, context, and ABI. Lowering stores authoritative
frame offsets and boundary layouts; VM/C consumers cannot choose another layout.
Bool/i64 SSA and frame lanes use eight bytes. Boundary values use sixteen bytes
(type, zero reserved field, i64 payload); bool payloads are zero or one and unit
has no frame lane. Arguments match exactly and failures clear the result. Each
instruction consumes one step; frames and steps are bounded. Signed addition
avoids host signed overflow, every exit releases its frame, and inline
scalar results survive independently. Checked cannot execute; unknown target/ABI
rejects. This subset does not qualify module, call, or resumable ABI behavior.

Internal resumable calls are verified by `test_xir_calls` and `test_xir_call_native`.
Direct CALL names a module function and passes an owned operand-table range;
argument count, types and result exactly match the declaration. SUSPEND saves the next
instruction; THROW carries an i64 error token. These are internal XIR operations,
not new source keywords or qualification of modules, generics, or stdlib caches.
VM and generated C return typed frame/result actions to the same trampoline.
A caller never keeps a resumable child on its native stack. Frames do not move;
depth, physical bytes, and resume work have separate budgets. Wake tokens are
single-use; reentrant drive/destruction rejects. Cancellation cleans children
before parents after the running callback yields control. Cleanup cannot suspend
or reopen completion arbitration. The current interface admits exclusive driving
by one host thread; concurrent cancellation, segmented pools, and
complete image/instance ownership remain unqualified. Verified closed scalar
leaves may use a non-suspending entry, but CALL/SUSPEND/THROW cannot fall back to it.

### 17.7 Internal Managed Values and Result Transfer

The value and call boundaries use the current ABIs in §17.6 without aliases.
Strings own strict UTF-8 with embedded NUL, no implicit normalization/replacement,
atomic reference counts, and copy-on-write mutation under an exclusive handle
borrow. Byte length and Unicode scalar count are distinct from grapheme count.
A budgeted allocation domain outlives its host handle when strings still own it;
strings never depend on activation, instance, or code-image lifetime.

Call admission owns argument copies. Resume views and return actions borrow values.
The driver owns returns before child cleanup, and owns inboxes and terminal results.
Poll borrows; take transfers a result exactly once. Untaken results are destroyed
with the activation. Typed synchronous output carries an explicit stdout/stderr
stream and a borrowed bool/i64/string group to the configured provider. Raw groups
contain one value without separators or a newline. Print evaluates arguments left
to right before one group call, renders one ASCII space between values and one
final LF (also for zero arguments). Validation, budget checks and complete buffer
allocation precede one byte-sink call; failures publish no partial group. The
PRINT and native groups both admit 0–65536 values within resource budgets.
Unimplemented source types and display protocols require separate qualification.
Missing/rejecting providers are runtime failures. Source admission and complete
Program/Instance qualification remain separate from this internal contract.
String parameters/results, COPY to OWNED_RETAIN, CONCAT_STRING and OUTPUT
consume a lowering-owned, reverified list of owned frame slots. Both backends
release previous values on replacement and clear slots on all exits. Literal tables are sealed with Program metadata; source production remains to be connected.


WRITE_STREAM borrows one string, selects stdout/stderr with immediate 1/2 and
returns bool through a typed inbox. A configured provider's refusal returns false;
a missing provider remains runtime OUTPUT_ERROR. PRINT/OUTPUT rejection still
terminates execution. Reentrant cancellation takes precedence over the result;
accepted bytes are not rolled back. This primitive does not qualify source stdlib
binding, host flushing or filesystem short-write policy. Old call ABIs reject.

### 17.8 Immutable Programs and Module Instances

A Lowered module closure is sealed before execution. Programs own declaration,
dependency, literal, initialization-order and code-environment metadata; instances
own runtime slots and allocation domains. Dependencies initialize first, choosing
the lexicographically smallest UTF-8 name among ready modules. Cycles, duplicate
edges and modules outside the root closure reject. Private zero-argument unit
initializers execute once; the zero-argument i64 root entry is a distinct function.

CONST slots publish once from their declaring initializer. Module var is confined
to the root module's execution flow. Const Atomic<i64> handles refer to per-instance
synchronized identity objects; copies share identity instead of using string CoW.
The initial SeqCst load and fetchAdd operations use two's-complement wrapping for
fetchAdd and return the old value. Initialization retains one publisher across
suspension, rejects unpublished reads and keeps failures sticky after reverse
cleanup. Shutdown stops admission and drains execution; independent results do not
retain unrelated module state. Resume matches both execution epoch and wake token.
The initial instance interface admits exclusive driving by one host thread only.
The precise internal interface is verified by `test_xir_instances`; source and
serialized/cache admission require separate qualification.

Internal VM reception transfers the actual Lowered Artifact and its canonical
Input/Final into the Program, without decoding an internal packet or lowering
it again. External native descriptors carry only the bytes, length and identity
of `XrXirProgramPacket`; one boundary decode enters the same owning receiver.
Packets carry no caller-supplied layout authority. Reception independently
checks current semantics, bodies, declarations, layouts and wiring before
transferring the Input, entry table and code lease. Failure preserves caller
inputs and publishes no Program. Preparation borrows a caller-owned entry table
and its parameter blocks. Refusal retains the same Input, table and parameters
for retry without ledger refill; only the final callback-free commit clears both
owning slots. VM failure cleanup uses the actual fixed allocation count rather
than a module count changed by a preparation callback. Owning Input, Artifact,
entry tables and nonempty parameter blocks must start at live allocations on
the receiving ledger; a readable interior extent cannot transfer a releasable
owner. Check table and parameter storage before deep reads and again before
publication, including current pointers and counts. Empty parameter rows have
null owning pointers, and rows cannot transfer the same parameter block twice.
Malformed physical input creates no new receiving objects; its actual checking
work remains charged to the original ledger. Internal carrier transfer checks
ledger ownership and canonical body/layout correspondence for bounded binding
reads, without granting semantic or execution authority. The sole receiver
independently verifies current Input/Final semantics during preparation and
after the last callback; neither a duplicate constructor verification nor a
saved PASS grants permission. Mismatched physical bodies/layouts do not move.
A physically valid carrier with forged semantic facts must still reject before
Program publication and retain its inputs. The Program uses the immutable declarations
owned by its transferred canonical Input without a second deep clone. Failed
Program disposal leaves caller-owned Input declarations live. The runtime type
arena keeps its independent ownership for escaping values. Internal packet destruction before reception
and external packet/spec destruction afterwards cannot invalidate a successful
Program. Old Program ABIs and the old Proof/getter interface reject without an
adapter path.

After the last preparation callback, a complete current Input containing only
empty escaping transfers and internal direct calls has the least empty Error
solution, including recursive call components without a seed. Current Error
rows and both public throws/task_errors projections must match that solution.
This check allocates and releases nothing, charges actual reads, and rejects a
joint forgery of a row and its two projections. Inputs with real error seeds,
precise indirect calls or general generic bindings retain the separate complete
current Error verification obligation. Even when another function has a real Error seed,
a complete leaf without calls or deferred cleanup independently proves its Error row and
both public projections empty from current Input; this local check grants no authority to
other functions. An owning carrier does not qualify the
general Final proof, retirement of every construction Workspace, or complete
fault, resource and safety gates.

### 17.9 New XIR Source Admission Boundary

The source owner reuses the real parser and module resolver/graph, checks source
declarations directly into Built, and publishes only owned Checked snapshots.
It does not invoke the legacy analyzer, IR or executors. Initial admission covers
bool/i64/string, ordinary named functions with read parameters, direct calls,
local/module bindings, string concatenation, print, and default SeqCst Atomic<i64>
construction/load/fetchAdd. Unimplemented syntax fails closed. All function bodies
are checked, including unreachable ones; value-return inference without an
annotation is not yet admitted. Generic bodies cannot bypass constraints.

Functions are hoisted, while top-level statements and initializers run once per
instance in source order. A function named main is ordinary. Private unit module
initializers precede a separate synthesized i64 entry returning zero. Library
state must be const Sendable; initial carriers are scalar/string/Atomic<i64>.
Later type admission follows this chapter, including Array in §17.26.
Root mutable state belongs to the instance. Cross-module calls require direct
imports and export visibility, using resolver-owned identities. Duplicate,
private, unresolved and cyclic declarations fail. Parser string payloads are
already decoded and must not be decoded again.

CALL/PRINT args[0]/args[1] encode first/count ranges into owned function operand
tables. Nonempty ranges partition each table in instruction order; empty ranges
are zero/zero and PRINT immediate is zero. Each group admits up to 65536 values,
all type- and dominance-checked. Nested arguments evaluate left to right before
appending the outer range. Lowered records and reverifies the maximum outgoing
count; stable frames reserve typed-value staging and charge its physical bytes.
Full generics, stdlib, coroutine
syntax, foreign providers, parser OOM/input budgets, default CLI and product
qualification remain separate. The interface is verified by `test_xir_source_admission` and `test_xir_source`.

The standard-library source submodule std/io/output publishes ordinary
writeStdout(string)->bool and writeStderr(string)->bool functions reporting host
provider acceptance. Only its exact stdlib identity admits private
__writeStdout/__writeStderr calls, lowered to WRITE_STREAM. Imports and bodies
remain normally checked; matching local paths or names confer no privileges.
This does not promise File flush/short-write behavior or replace yieldable file
operations. Same-source Checked/native publication requires separate qualification.

### 17.10 Owned Checked Packet Boundary

The current closed declaration/type/op subset has one canonical target-neutral
Checked packet format. Its header binds schema and semantic-contract revisions,
the Checked stage, exact payload length and SHA-256 content identity. The digest
is not authentication. Fixed little-endian field encoding excludes host pointers,
physical layouts, native code, runtime state and cached verification decisions.
Unknown revisions, malformed lengths, reserved fields and trailing bytes reject;
there is no Built, Lowered or legacy format reader.

The reader bounds wire bytes, aggregate counts, allocation bytes and work before
allocation/traversal, owns every decoded buffer, and runs the existing full
Checked semantic and layout verification before publication. Recomputed digests
cannot bypass types, CFG/dominance, visibility, imports, initialization or slot
permissions. Input storage may be destroyed immediately after loading. Failure
publishes nothing and frees all partial storage. Both VM and native consumers
then use the same reverified Lowered transition. The precise wire and budget
rules are verified by `test_xir_checked`.

This subset (including §17.11 marker templates) does not qualify full member constraints/witnesses,
effects, diagnostic provenance, package linking, Checked library publication, installer
publication or complete source-free standard-library distribution.

Program publication compares the current descriptors and their owned copies
against independently checked canonical types, declarations, signatures and
physical layouts after all preparation allocator callbacks have finished. VM
ownership transfer additionally compares the actual executable body and binding
wiring to that same input. These final comparisons allocate and release no
storage. A content digest only detects packet drift; it grants no semantic
permission. Failure leaves the caller's artifact and code lease unconsumed and
publishes no Program. This boundary does not authenticate arbitrary native
callback behavior or replace general independent Final verification and
retirement of every construction Workspace.

Preparation copies semantic metadata from the independent canonical input,
so a caller metadata table invalidated by a preparation callback is never used
as the source of an owned copy. The final comparison rejects missing storage
for every nonempty table before traversing it, including module and function
tables. Restoring the caller's original storage permits a retry on the same
cumulative ledger; rejection does not refund work or allocation charges.

Before reading either canonical body or Lowered projection storage, current
Program body correspondence checks the actual live allocation ranges on the
same cumulative ledger for headers, names, signatures, blocks, instructions,
operands, compressed records and default records. Each typed read requires its
alignment and complete range; record counts cannot exceed capacity. These
checks allocate nothing and charge actual scans. A valid range proves neither
field correspondence, semantics, historical allocation generation nor a
complete Final. Current fields still require independent comparison after the
last preparation callback; rejection preserves inputs and the empty output.

### 17.11 Definition Checking and Checked Generic Specialization

Ordinary type parameters admit copyable, storable values, excluding unit, views
and noncopyable resources. The initial concrete domain is bool/i64/string/Atomic<i64>;
later numeric, function and Array admission follows this chapter.
Named functions can declare `<T, U:Sendable>` or an own-parameter `where U:Sendable`;
calls supply all type arguments explicitly. Parameter names are distinct and
Sendable is a reserved marker name. Conjunctions of admitted markers are sets;
repeated requirements are idempotent. The conditional-method implementation contract
allows method-owned Sendable/Error requirements on enclosing and own parameters,
without strengthening the nominal type itself. Definition proofs and call obligations
use the same Checked path. Default type parameters, full member/witness constraints
and inference remain unavailable; conditional-method execution requires separate qualification.

Every body, including unused templates, is checked at its definition. Copying,
read passing, storage and return follow from the ordinary domain. Sendable adds
no member, arithmetic, display or default-construction capability. Unconstrained
T cannot be forwarded to a Sendable requirement merely because every currently
implemented concrete type is Sendable. Forwarding proves constraints from the
caller declaration. Copies preserve string values and Atomic identity; concrete
retains, cleanup and layout are determined after specialization.

Built/Checked retain function-local type parameter IDs, constraints and separate
call type-argument tables. CALL type and value ranges are canonical and reverified;
substituted parameters/results match exactly, with normal visibility, module and
dominance rules. The current Checked schema and semantic contract in §17.6 preserve templates
and local places (§17.12). Older schema or semantic revisions reject. Loading rechecks definitions and forwarding proofs.

Specialization consumes only Checked, never AST. A bounded work queue interns
declaration identity plus ordered concrete arguments, reusing recursive instances.
The instance closure is completed and reverified before the sole Lowered pipeline.
The current host function-ID interface retains all ordinary definitions as roots;
only generic instances reachable from these roots are emitted. A template-only
package with no ordinary roots is not directly executable. Instance, aggregate
parameter/block/instruction, memory and work budgets bound construction; failure
publishes no result and releases temporary storage. Lowered and immutable Programs
contain no open parameters and acquire no execution-time instances. Debug names
are not native-cache identity proofs.

Member witnesses, symbolic callback effects, user-declared generic type constructors, inference,
diagnostic provenance serialization and complete stdlib package/cache pairing are
still unavailable. Unadmitted effect/borrow/callable declarations continue to
reject. The precise interface is verified by `test_xir_generics` and `test_xir_source_generics`;
this family does not qualify all ordinary generic facilities.

### 17.12 Mutable Local Places and Structured Control Flow

A local var needs an initializer and denotes a typed activation-local place;
const bindings and read parameters remain values. Reading makes an independent
value snapshot; assignment evaluates its right side before replacement. Existing
string copies remain unchanged, while Atomic copies preserve identity. Places
cannot escape, be returned or serve directly as value arguments. Initialization
dominates every access and types match exactly, including at generic definitions.
Built/Checked carry LOCAL_NEW/READ/WRITE; Lowered alone selects scalar/owned
storage actions and frame offsets. Owned writes retain before dropping. Every
activation exit clears owned offsets; precise last-use release and noncopyable
scope destructors are not qualified by this family.

If/else and while require bool conditions. Only the selected branch executes and
loop conditions are reevaluated. Local updates survive joins and backedges while
block names stay scoped. Unlabelled break/continue target the innermost while.
Every live path in a value function must return; statements after a return, throw, break or continue are unreachable and are not lowered, and closures in them reject.
Concrete i64 addition/equality/less-than and existing string addition are admitted;
unconstrained T acquires no operator witness. Block/instruction/memory/depth/work
budgets and runtime step/cancellation contracts continue to apply. Checked wire
schema and semantic revisions follow §17.6; older revisions reject without a second checking path. The interface is verified by
`test_xir_locals` and `test_xir_local_native`.

### 17.13 Boolean Short Circuit and C-style For

The new source owner requires bool for !, && and ||. Both operands are checked
at definition time even if runtime evaluation necessarily skips the right side.
The left side runs once first; && evaluates the right side only when true and ||
only when false. ! negates its operand. Existing CFG and typed places express
these forms without new runtime or IR operations. Nullable narrowing is not yet
qualified by this implementation.

For(init; condition; step) initializes once with loop-local bindings; an absent
condition is true. Normal iteration and continue run the step before the next
condition; break/return skip it. The step cannot see body-local bindings. Nested
while/for exits select the innermost loop. A step with no incoming path is still
source-typechecked; temporary instructions, blocks, operand and type-argument
ranges are discarded without refunding budgets, so executable CFG has no dead
blocks. Literals keep the existing whole-closure table policy. Standalone and
for-step name++/name-- require mutable i64 and use the same wrapping add/store path. They cannot be used as expressions. Labels,
for-in protocols and other numeric families remain unqualified. Existing Checked
semantics fully describe these constructs; packet and ABI revisions are unchanged.

### 17.14 XIR i64 Arithmetic and Comparisons

The admitted source family follows §2.3.1: +, -, *, unary negation and increment/decrement
wrap modulo 2^64, replacing the initial internal checked-add subset. Binary operands
evaluate once, left to right. Signed ==, !=, <, <=, > and >= return canonical bool;
comparison never subtracts or reorders side effects. Division truncates toward zero,
and a nonzero remainder has the dividend's sign. INT64_MIN/-1 wraps to INT64_MIN;
INT64_MIN%-1 is zero. A zero divisor faults with DIVIDE_BY_ZERO, has no result and
unwinds owned frames. Initializer failure is sticky; later ordinary calls may proceed
after an arithmetic fault in an initialized instance. Generated C guards special pairs
before host / or % and never executes signed overflow. Negation lowers to zero minus
the operand. Current Checked and value/call/Program boundaries follow §17.6 without a compatibility reader or adapter.
Concrete arithmetic cannot supply a missing generic constraint. Other numeric families
and explicit checked/saturating library methods remain outside this admitted subset.

### 17.15 XIR i64 Bitwise Operations

Concrete i64 &, | and ^ operate on 64-bit two's-complement patterns; ~ lowers to
xor with -1. Left shift discards high bits and zero-fills. Right shift is arithmetic
and sign-fills. Counts are normalized modulo 64, including negatives: -1 selects
63, -64 selects 0, and an effective zero count preserves the value. The host only
shifts unsigned patterns; complement transformations define negative right shift
without depending on C signed right-shift behavior. Operands evaluate once, left
to right. Bitwise operators reject bool, string, Atomic and unconstrained T. Variable
compound assignments read the old value before evaluating the RHS, compute, store
and return the new value; an RHS assignment cannot change that earlier snapshot.
Failure skips the store. String += also admits owned concat snapshots; other compound
operators require i64. Const/read, member and indexed targets are not admitted. Current Checked and execution boundaries follow §17.6 without compatibility paths. Other
integer widths and conversions are not yet admitted.

### 17.16 XIR Owned Function Values and Indirect Calls

This family uses the function-type spelling in §2.8: read parameters (including
enclosing generic parameters under §17.17),
ordinary named function values, nested callable parameters/results, mutable local
storage, root-module slots, conditional selection and ordinary generic identity
transmission. Unadmitted ref/move, captures, borrow origins,
Sendable and explicit effects remain rejected. A selected body cannot
supply a missing proof. Module-owned canonical tables preserve ordered parameter
types/modes, results and promises; nested references point strictly backwards.
References enforce declaration visibility and imports and cannot name initializers.
Indirect calls capture the callee before evaluating arguments left to right; value
role, dominance, full signature and result checks never enumerate possible targets
as a replacement for the declared contract.

Built-to-Checked owns copied descriptions. After specialization and rechecking,
the unique Lowered layout includes explicit function copy/drop, local places and
PHI ownership. VM and generated native code use the same resumable CALL and result
protocol. Sealed Programs own all signatures, entries and required code. Function
values retain their allocation domain and a separate admission record; that record
retains Program code but only observes its instance. It does not retain all module
slots, providers or frames, so function-valued root slots create no instance cycle.
Stopping/freeing the instance revokes admission before cleanup. Escaped values remain
readable, copyable and releasable; the last lease releases code. The current single
host-thread driver admits calls only in the originating instance. Another instance
or Program rejects coincident numeric IDs. Cross-instance transfer and concurrent
admission still require implementation and qualification.

The unique packet and execution boundaries use the current revisions in §17.6; old versions reject
without readers, boxed adapters or alternate execution. Source/packet validation,
independent VM/native expectations, suspension/cancellation, escaped results, code
leases and individual allocation failures are covered by machine contracts. This
family does not certify the complete language or product.

### 17.17 Enclosing generic parameters in callable signatures

The admitted ordinary read callable family includes `fn(T)->T` and nested
signatures in generic definitions. A free type ordinal is interpreted in the
enclosing function, and every use is checked against its declared constraints
before specialization. Calling a supplied function uses that signature alone.
Explicit call type arguments substitute recursively through parameter and result
signatures; structural equality neither grants Sendable nor inspects a body.

Checked stores the exact free-parameter span of each canonical signature,
including nested signatures. The verifier independently recomputes that span
from backward references. Global slots require closed types. Specialization
builds a fresh canonical closed type table and remaps parameters, results,
instructions, explicit type arguments and slots before rechecking. No open
signature may enter Lowered or an immutable Program. Traversal spends work and
metadata budgets and admits at most 128 active structural substitution levels.
Checked and Program boundaries use the current revisions in §17.6 and reject earlier versions.
Captures, other parameter modes, effect promises, inference and member witnesses
remain outside this admitted subset and retain their independent gates.

### 17.18 XIR owned immutable capture environments

A function value may own an ordered sequence of value captures. The operand range of FUNCTION_REF contains captures. The target parameter prefix matches their types; its remaining parameters and result match the public callable signature. Checked verification enforces explicit generic substitution, value roles, dominance, visibility and initializer restrictions, and specialization rechecks them. Captures grant no additional authority.

A closed captured leaf Function value requires its authentic Program producer, target, declared type and complete captures; a NONE advertisement or address alone grants no admission. Runtime checks the owned original FUNCTION_REF capture operand's declared bound and matches the complete actual row against the sealed execution node. A concrete leaf with no environment does not inherit unrelated columns from its enclosing closure; symbolic or owning producers keep their complete relation and ordinary exact verification. This finite capability does not admit other constructed captures or relax Function transport across GO, Sendable, NO_SUSPEND, private visibility or resource obligations.

Construction obtains a logical copy of every captured value and publishes no partial value on failure. Function copies share the immutable environment. Strings preserve value semantics, Atomic preserves synchronized identity, and captured functions retain their existing admission. No caller frame pointer is stored. The last function reference releases all captures and its code lease. Nested environment destruction uses neither host recursion proportional to depth nor cleanup allocations.

An indirect call publishes the same resumable CALL action with a borrowed function value. The sole frame driver copies the environment prefix and explicit arguments into the new frame while the caller still owns the environment. Suspension, throw, cancellation and return use the existing cleanup path. Host function entry likewise retains captures and arguments before releasing a previous result. Instance stop/free revokes execution admission while escaped environments remain readable, copyable and releasable.

This internal contract does not turn var captures into copies or grant Sendable, noescape or no_suspend. Shared mutable cells, cycle reclamation and the source closure producer require separate implementation and qualification. Internal construction does not certify source closures. The implementation constants listed in §17.6 define the sole current revisions; predecessors are rejected.

### 17.19 XIR shared capture cells

An internal cell type is `0x40000000 | element type`. Elements are non-unit ordinary values or in-scope type parameters, never nested cells. This implementation capability is not a source type or Sendable proof. Public callable signatures and module slots do not expose cells; private capture prefixes may carry them. Checked substitution preserves the wrapper and rechecks the element; Lowered requires closed elements. CELL_NEW copies an initial value, CELL_READ produces an owned logical copy, and CELL_WRITE copies before exchanging and dropping the old content. Failure leaves content unchanged.

Ordinary var captures retain one shared storage identity; every alias observes updates while read results keep value semantics. Cell RC is atomic, but content access only has the current instance's single-host-thread admission, not a cross-worker or atomic-update promise. Function contents and captured cells belong to the same instance value domain, so cells cannot bypass callable instance isolation. Last-reference release queues contents on the existing allocation-free destruction worklist, without recursive environment destruction. Strong cycles remain possible and can be explicitly broken while an owner remains. Unreachable strong-cycle reclamation stays OPEN; this introduces no collector or universal leak-freedom claim.

The unique current revisions follow §17.6, without old readers or ABI adapters. Source var capture must not substitute snapshots for shared cells.
### 17.20 Fixed-width integer runtime foundation

The sole allocation-free integer core receives an explicit 8/16/32/64-bit width and signedness. Signed payloads are sign extended; unsigned payloads are zero extended, with u64 retaining all 64 bits. Noncanonical payloads and invalid widths reject. Arithmetic, comparison, explicit conversion and the shifts in §3.3.2 follow §2.3.1; failure returns a status and clears the numeric output. Current i64 VM and native arithmetic use this core; the old entry point is removed and the current call ABI rejects old native entries. Checked and value/Program boundaries follow §17.6. This section qualifies the runtime foundation. Typed XIR, explicit casts, same-signedness arithmetic widening and output follow §17.21; full contextual inference and other containers remain OPEN; the Array subset follows §17.26.

### 17.21 Typed fixed-width integer XIR

Integer type IDs are i64=2, i8=5, i16=6, i32=7, u8=8, u16=9, u32=10 and u64=11. The sole CONST_INT and arithmetic/comparison/shift INT family replace the old i64-specific names. CONVERT_NUMBER explicitly converts concrete integers. All instructions retain type, value-role and dominance checks. Arithmetic operands and results share an exact type; comparison operands share a type and return bool; shifts keep the left type and accept any integer count. Unconstrained T gains no arithmetic authority from specialization.

Constants and boundaries preserve canonical payloads. Copy, phi, calls, module slots, cells, callable signatures and output retain exact type identity. Storage width/alignment is 1/2/4/8 bytes; frame slots remain 8 bytes, boxed/parameter/result boundaries remain 16 bytes aligned to 8. Unsigned output uses the complete unsigned decimal value, including 18446744073709551615 for all-ones u64. Output budgets and single publication remain unchanged. Only the current revisions in §17.6 are admitted; old packets and entries reject. The source producer admits all eight names, concrete integer as, same-signedness widening of already typed arithmetic operands, width-preserving unary/increment operations, shared cells, module state and print. Nullable casts and bool/rune/float or unconstrained-T conversion reject. Direct integer literal contexts and assignment/parameter/return widening follow §17.22; full inference, floating point and other containers remain OPEN; the Array subset follows §17.26.


### 17.22 Integer contexts and lossless widening

Binding annotations, assignment targets, declared return types and direct/indirect call parameters (after explicit generic substitution) provide a unique context. Direct integer literals include parentheses and one direct negation. Without an integer context they default to i64; with one, the mathematical value is range checked before producing that type. The u64 maximum and i64 minimum avoid host signed overflow; negative zero can represent unsigned zero. Already typed expressions only widen within the same signedness, never implicitly narrow, change signedness or treat unconstrained T as an integer. Conversion becomes explicit CONVERT_NUMBER and is rechecked by Checked. Inferred-result closures gain no unimplemented inference authority from an outer callable signature.

A direct literal in binary arithmetic/comparison uses the other typed operand's context. Two direct literals use an outer integer context, otherwise i64. An operand made of literals only likewise takes the type of the other operand (§3.3.1); a subexpression that contains a typed value takes no type from outside. A unary operation on such an operand can use the outer numeric context; typed unary operations preserve the operand type. A direct shift-left operand can use outer context, but the count is typed independently and is not restricted by a narrow left operand: 256 and negative counts remain legal under §3.3.2. Non-shift compound RHS uses the binding type; read the left snapshot before evaluating the RHS and write only on success. Explicit as types its input independently, so `200 as i8` still wraps rather than becoming a literal range error. The sole exception is a direct positive literal above the i64 maximum but representable in u64 (including parentheses): it retains its complete u64 magnitude as the conversion source before reducing to the target width. Negative literals cannot bypass the i64 lower bound this way.

A conditional with explicit context checks and widens each branch in its own predecessor block; only the selected branch executes. Without outer context, both branches are first typed independently. Same-signedness integers use the wider type, converting on the corresponding predecessor path before PHI. Direct branch literals still default independently to i64 and do not infer a narrow type from the other arm. Other branch types must match; unions and general branch inference are not qualified here. Calls evaluate the callee then arguments in order. Only effect-free direct literals may defer IR emission to obtain the other operand's type. Uncalled functions and generic definitions are checked without specialization bypasses. This producer extension does not alter XIR operation semantics, wire or ABI versions. Floating point, full inference and other containers remain OPEN; the Array subset follows §17.26.


### 17.23 Binary floating conversion foundation

The CTFE integer-bit floating core takes explicit IEEE binary32/binary64 bit patterns (binary32 must have zero upper bits); integers retain explicit width/signedness and canonical payloads. Integer-to-float and f64-to-f32 conversions use round-to-nearest ties-to-even, overflow to signed infinity, preserve gradual subnormal underflow and signed zero, and widen f32 to f64 exactly. Every NaN pattern normalizes to positive canonical quiet NaN: 0x7fc00000 for f32 and 0x7ff8000000000000 for f64. Same-width conversion also normalizes NaN.

Float-to-integer truncates toward zero before checking the complete target range; (-1,0) may produce unsigned zero. NaN, infinity and out-of-range truncated values return RANGE. Invalid widths/encodings return BAD_ARGUMENT; failures clear outputs. Comparison returns less/equal/greater/unordered, any NaN is unordered, and signed zeros compare equal. Negation flips a non-NaN sign and canonicalizes NaN. All operations use integer bits, allocate nothing, execute no host floating arithmetic or conversion, preserve host rounding/exception state, and depend on no legacy scalar tags or generated metadata.

This section defines the common conversion/comparison/negation foundation. XIR type, packet, layout and source execution admission is specified in 17.24; floating arithmetic and typed output follow §17.27. Helper tests alone do not qualify VM/native execution. Section 17.24 revises the sole protocol/ABI versions. Full float and cross-platform qualification remain OPEN.


### 17.24 XIR floating values and execution boundary

Runtime f64 accepts all binary64 encodings, including signed quiet/signaling NaNs with arbitrary payloads. Runtime f32 retains zero high bits and only the positive canonical quiet NaN.
CONST_FLOAT is a separate wire-encoding boundary: NaN constants at either width still require positive canonical quiet encoding; expanded runtime f64 never admits noncanonical packet constants.
Storage uses 4/8 bytes, SSA/frame payloads use 8 bytes, and boxed/parameter/result values use 16 bytes aligned to 8.
CONST_FLOAT, NEG_FLOAT, six floating comparisons and the sole CONVERT_NUMBER run through the same Checked/Lowered pipeline.
CONVERT_NUMBER atomically replaces the former integer-only conversion. Float-to-integer truncates then checks the full range; NUMERIC_RANGE faults clean up with a unit result.
NaN yields false for EQ, true for NE and false for ordered relations; signed zeros compare equal. Numeric ranges and conversions follow 17.23; hardware F64 execution uses the default-environment precondition of §2.3.2 without preserving naturally raised exception flags.
Source admits explicit numeric casts, floating negation/comparison, implicit f32-to-f64 widening and conditional joins; integer/float mixing requires explicit casts.
Copies, slots, cells, closures, generic instances, parameters/returns, Tuple/Array/Nullable/admitted nominal storage and suspension preserve exact admitted bits. Boundaries still check exact type, arena, ownership and existing execution authority. Floating comparison with any NaN is unordered: EQ is false, NE is true and ordered relations are false; integer-payload transport never silently canonicalizes. Decimal literals and exact contextual integers follow §17.25. Arithmetic, floating-conversion and negation NaN sign/payload are unspecified; bit-string, printing, hashing and atomic-comparison observations normalize NaNs. Floating output follows §17.27. An untyped payload accessor must not canonicalize integer words without an F64 type fact.
The sole current revisions follow §17.6; older versions reject without compatibility paths.

### 17.25 Exact decimal literals

The AST owns each complete decimal floating token. Shared conversion never truncates input or uses strtod, locale or host floating instructions. It rounds once at the requested binary32/binary64 precision, ties to even; overflow produces signed infinity and gradual underflow preserves signed zero. Every exponent digit and separator is validated. A bounded integer rational with 1152 significant digits and a nonzero sticky tail distinguishes all IEEE rounding boundaries; buffer truncation never substitutes for mathematical rounding.
Without a unique floating context the default is f64. Annotations, assignments, declared returns and substituted parameters directly select f32/f64; grouping and direct negation retain context. Formed f64 expressions never narrow implicitly. Direct integers in a floating context must be exactly representable in full; explicit as permits rounding. Generic definitions remain constraint checked. Formatting preserves spelling and AST cloning copies it into the destination owner. Existing CONST_FLOAT, Checked revalidation and the sole Lowered execution remain unchanged; floating arithmetic/output follow §17.27.

### 17.26 XIR Array values and source boundary

The `struct Array<T>` declaration in `stdlib/types/array.xr` is this family's sole source authority. The compiler, member adapters and API inventory consume the same structured declaration. See §14.7 for26 admitted operations among32 members and the six remaining methods; historical20/23-entry steps are not the current inventory. Source resolves the exact public member declaration before selecting an admitted native operation/recipe identity, preserving declaration identity and CALL references in queries without a name-based execution table. Index operations use the same identities, while global `len` resolves separately by its core intrinsic identity. Lexical, module and import resolution precede the prelude, so user functions with the same name remain ordinary functions. Full safety and performance qualification requires actual batch evidence.

Source admits explicit `Array<T>`, homogeneous literals, empty literals with an Array context, ordinary assignment copies, parameters, returns, locals and entry-module state. An empty literal without an element context rejects. Elements evaluate left to right under ordinary contextual typing. Nested arrays and function elements use the unified constructed pool's copyable/storable admission; unit, internal CELL, views and unadmitted noncopyable resources are not ordinary elements. Generic bodies using `Array<T>` are checked against their declared constraints, specialized on Checked, then reverified. Ordinary instances finish before Program sealing; concrete arguments cannot invent capabilities missing at definition checking. Other container and user struct/class families require separate admission.

Array copies preserve independent logical values without explicit `copy` or `move`. Shared backing detaches before mutation; unique storage with enough capacity may mutate in place. Compact elements use the sole type layout and copy/drop rules. Const and READ parameters cannot supply writable receivers, but saving their copyable values into an ordinary local var permits mutation of that copy. Backing uniqueness grants no write authority. Existing cross-module visibility and restrictions on mutable library-module state remain in force.

The dead-argument transfer of §7.3 currently covers Array parameters whose elements are fixed-width scalars or Strings, and direct calls without a typed error. When the callee makes an owning use of such a parameter, it has a second entry that consumes the parameter; every direct call passes an owned copy of its argument through that entry, which adopts the reference in its entry block. When the argument is dead after the call, LIR owner elision merges that copy and the caller's own owner into one reference; an argument still read after the call keeps its copy. The VM and generated C execute the same LIR facts. String and Map parameters, calls with a typed error, and calls through function values still copy.

A cross-allocation-domain write must not plant the current execution domain’s sensitive identities in a foreign copyable container. The existing budgeted admission traversal summarizes actual Cell, Function, Class and Task identities during the same visits, without an uncharged type walk or a second value walk; Error follows its actual enum backing and active payload. For an identity-bearing write, Array SET/PUSH, standalone struct SET and every foreign copyable ancestor on a field/index path obtain storage owned by the current admission domain, even for unique backing with spare capacity. Cell/Class retain identity semantics and their original domain authority. Pure scalar/String aggregates keep their available in-place paths; a pure String write into unique foreign spare storage still allocates nothing. Preparation, copying, peak storage and cumulative costs use the existing ledgers; failure preserves old values and aliases. Unique SET relocation transfers the prepared replacement slot, publishes the complete new value, then runs old-slot release callbacks; cleanup allocates nothing. This protects the covered sensitive write edges, without establishing complete cross-domain Task closure, arbitrary Source graph reachability or universal cycle handling.

GET and index reads return independently owned elements and preserve the receiver value selected before evaluating the index. SET, index writes and PUSH first bind a supported root, evaluate arguments in order, then resolve that binding's current Array; an RHS that rebinds the root changes the target value. `a.push(a[0])` is valid. Bounds strictly require `0 <= index < len`; failure produces E0430 with the signed index and observed length, including the existing sticky initialization-failure behavior. Set/push return unit. An index-assignment expression returns an independent logical copy of its converted RHS, with fallible result retention completed before commit. Failure does not commit the mutation or undo earlier argument effects. Len borrows the receiver and reads length with bounded constant work, without allocation or element traversal. GET's transitive admission of nested function elements can allocate bounded scratch.

An escaped Array owns the TypeArena and backing lifetime needed for reading, copying and release after the originating call, Instance and Program host handles are gone. Pure arrays do not retain Program code merely for type metadata. Pure arrays may pass by value between Instances of one Program; different arenas reject even matching numeric type IDs. Function elements still require their real live execution gate; wrapping them in Array grants no call authority. New detach/growth storage is charged to the receiving Instance's current physical allocation domain; existing storage remains charged to its original domain. Admission, element relocation and call work obey cumulative budgets. Final release returns physical storage to its actual owner without recursive destruction proportional to nesting depth.

Source query snapshots independently own Array type nodes, member signatures, generic declaration owners, source positions and content identities, and remain valid after compiler-session release. Queries do not resolve, infer or execute. Native declaration provenance does not create an executable initializer. Failed private, alias or unadmitted-member lookups publish no successful binding; resource failure publishes neither Checked nor a snapshot. A core len query records its stable identity and leaves unknown source provenance unknown.

Source call observations additionally own direct-call display signatures after the canonical argument inference and conversion pass: the actual substituted parameter vector, the real receiver prefix and the result type. A remaining type parameter retains its caller declaration owner and exact parameter name; the ordered name vector is independently owned and is never synthesized from an ordinal. Attachment validates the declaration arity, receiver identity and type expressions, deeply copies the vector into the receiving snapshot and rolls back on failure without resetting its resource ledger. Signature queries use these observations together with declaration names and parameter modes; they do not repeat inference. Unknown indirect or unadmitted native observations remain unknown. These display facts neither construct executable calls nor establish Final or effect authority.

Admitted Array calls also retain the actual instantiated owner, checked and converted explicit parameter types, result and governed optional/variadic parameter flags. Native value operations acquire no invented receiver parameter. Parameter names come from governed native declarations. Attachment independently checks native owner/member identities, names, source path, content fingerprint, ranges and arity; a display label or a same-named user type cannot establish identity. The consumer selects the real final variadic parameter and compares declaration provenance across entry snapshots. Native provenance invents neither an editor document version nor a navigation URI.

An open Array<T> native declaration schema belongs only to the owned query type pool. After successful Checked construction, query projection preserves the complete executable type-ID prefix and either reuses an existing canonical open node or appends a separate query node. Declaration schemas never enter the executable pool. Array recipe temporaries retain the declared type bound of the checked receiver element rather than becoming new user inference variables. This boundary grants no execution, construction, Final or effect authority.

Checked observations for assert, assertEqual and assertPanics retain the INTRINSIC declaration family rather than impersonating ordinary functions. Before accepting their known signatures, attachment checks governed stable IDs, names, arity, Unit result, generic arity, actual name locations, and the unique builtin source memory-module identity and domain- and length-framed content fingerprint. Origin checks reuse the module identity and fingerprint algorithms. Resource failure leaves attachment unpublished without resetting the receiving ledger. Query facts establish no intrinsic execution binding and invent no file URI for memory provenance.

Declaration display facts also independently own the actual ordered generic names in the definition scope, including a method or closure's real enclosing prefix. Missing names remain explicitly unavailable and are never synthesized from parameter ordinals. Attachment validates vector shape, arity and declaration family, deeply copies every string and preserves the original snapshot and resource ledger on failure. Only variable or constant declarations with an initializer and no explicit type annotation carry the inferred-binding flag. Readonly type hints use this flag, Checked types and actual name positions, select a strict UTF-16 half-open range and own complete untruncated labels. They do not repeat inference, establish function-effect proofs or qualify the complete public inlay handler.

Parameter-hint syntax independently owns completed calls reachable from the final AST and complete argument-token ranges, including parentheses, explicit access markers and multiline tokens. Calls discarded during recovery never publish. Numeric positions, actual variable selections, URI, version and canonical content fingerprint are owned on the original ledger and survive syntax-session death. Readonly queries validate that ledger and exact document identity before deriving complete name labels from checked call targets, actual declaration parameters and modes; they neither parse display signatures nor repeat inference. Native parameter names may come from governed declarations without separate token positions, and builtin memory origins acquire no invented file path or editor URI. Results own target declaration family, native identity, module identity, path, content fingerprint and actual name range; equal labels alone never justify merging roots. Indeterminate call targets or parameter facts remain explicitly unavailable. These observations qualify neither positive noncopyable MOVE, general Final, complete effects nor the public inlay process.

Parameter hints across roots compare authentic target provenance, including the declaration editor URI, version and strict UTF-16 selection when available, canonical module identity, content fingerprint, path, declaration family, native identity and actual name range. Root-local module ordinals are not identities. Only roots containing the call document participate; any provenance conflict rejects atomically, and empty results still participate in agreement. Foreign-ledger roots reject before their facts are accessed. Owned parameter requests capture the range, open texts and parameter-name configuration, allowing all producers to die before worker execution. Disabled configuration still validates UTF-16 coordinates. Publication requires the original request identity, revision and cancellation state; it never writes semantic-token caches. Prepared parameter requests do not replace the full public inlay requirements for type and effect facts.

Type hints additionally own a display identity independent of local type and declaration ordinals. Encoding observes checked builtins, authentic generic owners, constructed nodes, callable flags and modes, arguments and field types. Nominal types include canonical module identity, source fingerprint, actual declaration facts and editor versions. Cyclic graphs use finite active-path backreferences without inference. Before producing any hints, multi-root type JSON validates the complete requested text and version, then compares labels, positions and authentic type identities; empty regions do not excuse document-version conflicts. The same prepared binding-hint request captures both type and parameter controls, constructs independent JSON on the original ledger and uses bounded stable merge sorting by position and hint kind. Any failure releases preparation in both allocation domains without publishing partial output. Public inlay still requires complete effect proof.



The Windows source VM, native, mixed-entry and Checked-reload paths verify the two-module string program against independent expectations: `red\nblue\n2\ngreen\nblue\ngreen\n3\n`. Separate assertions cover instance isolation, result lifetime, sticky initialization bounds and physical release after allocation failure. The output golden does not replace OOM, retain, work-budget or full sanitizer gates. Complete batch qualification still requires fresh affected targets, regression, contract and sanitizer gates; this section does not claim those complete gates or macOS have passed.

The other 13 Array members, and unfinished capacity, slice, ptr/mutPtr and iterator method families, still require individual admission; freezing existing recipes does not complete them automatically. Full move, user-struct families, cross-Program structural import, stdlib Checked/native package publication and final old-chain deletion are outside this subset. Source Array for-in follows its existing owned-snapshot contract and does not qualify iterator APIs. The sole current protocols remain defined by the implementation constants in §17.6, without old readers or compatibility interfaces. This contract update claims neither full safety nor full regression success.

### 17.27 Floating arithmetic and typed output

ADD/SUB/MUL/DIV_FLOAT were introduced with tags70–73 and OP_COUNT74; current opcode numbers come only from the implementation table. They use stage mask7, two equal concrete f32/f64 operands, the same result type, and zero unused fields. The sole Checked semantic, schema and value/call/Program versions are defined by the implementation constants in §17.6. The new admission rejects older semantic packets while preserving existing value and call layouts. Ordinary generic definitions need concrete numeric proof; specialization and revalidation grant no additional permission. Source arithmetic and compound assignment preserve existing evaluation/commit order. Mixed f32/f64 widens exactly first; typed integer/float mixing, floating remainder and bitwise operations reject.

Live F64 LIR-to-C emits direct double arithmetic, comparison and negation, and the register VM performs the same hardware operations. Both disable FMA and reassociation; entry requires nearest-even rounding and gradual underflow. Executors do not actively change rounding/FTZ/DAZ controls, save or restore exception flags per operation, or canonicalize each arithmetic NaN. Finite results, subnormals, signed zero and overflow infinity round at the original precision. Zero/zero, infinity/infinity, zero times infinity, opposite infinities added and NaN operands yield NaN with unspecified sign/payload. Finite nonzero division by zero yields signed infinity rather than an integer division fault. CTFE continues using its integer-bit kernel and unchanged canonical-NaN golden data outside the hardware execution contract; this does not restore software operations on the runtime hot path.

PRINT/OUTPUT admit runtime f32/f64 values under §17.24, including every f64 NaN payload. Every NaN still formats as `nan` without modifying the input bits. Finite nonzero text uses the fewest significant decimal digits that round back at the original precision. Equal-length candidates choose the nearest exact decimal; an exact midpoint chooses an even last digit. Binary32 is not widened before formatting. The shortest coefficient has no trailing zeros. Decimal exponent k in [-4,16) uses ordinary notation, adding `.0` to integral results; other values use one leading digit, lowercase `e`, an explicit exponent sign and no redundant exponent zeros. Specials are exactly `nan`, `inf`, `-inf`, `0.0`, `-0.0`. Formatting uses ASCII and fixed integer workspace without heap allocation; 32 bytes suffice including termination. Locale, host rounding mode and exception flags do not affect results.

All arguments still evaluate before complete-group budgeting/rendering and one publication. Failures publish no partial group and retain existing OUTPUT_ERROR/cleanup rules. These contracts do not establish complete source, default product, safety or cross-platform qualification: rebuilt independent VM/native/packet/mixed programs, ownership/physical release, fault injection and batch gates must prove those separately.

### 17.28 Class field definition proofs and Unit module slots

Ordinary class T fields are checked at their authentic declaration owner using the existing copy/save premise, without new Scalar, Copyable or Sendable constraints. Inline bounds and where clauses share one condition representation. Symbolic fields remain in Checked; instances substitute complete ordered arguments and reverify provenance before Lowered. Closed carrier capability is separate from generic proof, and unsupported carriers never masquerade as missing constraints. Explicit final root classes retain construction, private/const, must/may and no_suspend rules. Class identity is the copy boundary; field GET creates an owned logical snapshot and whole SET is visible to all references of that identity.

Unit module declarations retain authentic owners, slot ordinals, known types, mutability and publication bits. Unit INIT/STORE have one encoding: zero value operands and both args zero. LOAD still checks publication and authority without payload SSA/frame storage. RHS effects, yield, throw and cleanup execute once, and publication follows success. Const initializer, mutable-root, sticky failure and reverse cleanup rules remain. This family admits inferred const x = Coro.yield(), explicit const x:() and default var x:(), while const x:i64 = Coro.yield() rejects. A Unit Sendable marker proof does not admit ordinary parameters or generic storage.

### 17.29 Finite inline class fields and physical ownership

This family admits only acyclic inline struct/enum field graphs with existing numeric/bool/string and Array<i64>/Array<string> leaves. One bounded capability traversal checks closed graphs after complete Source field collection; real temporary scratch is refunded and work consumed cumulatively. Ordinary T's legal language domain is unchanged. Unreified generic inline fields, nested Arrays, callable/Cell/Error, class-reference graphs, resources and views remain explicit implementation boundaries.

The sole four-argument GET runtime interface receives the actual arena, work/scratch and optional allocation domain. Scalar/string/Array-handle reads allocate nothing and use retained metadata after Program/Instance destruction. Inline snapshot materialization requires the caller's live domain; new bytes belong to that domain while existing leaves refund their original backing owners, without execution authority. SET uses one owned-storage transaction helper, completing all fallible work before a commit region releases old storage and publishes the replacement without an observable intermediate state. Failure preserves the field, aliases and prior snapshots. NEW never publishes partial this. Creation reserves release frames; drop iterates actual active enum payloads without allocation and refunds actual owners. This acyclic subset does not establish complete L0/weak/L2 residual-graph disposal.

The sole current protocols follow implementation constants in §17.6. Real seal/read consumers reject old value targets, valid-digest old Checked packets and old embedded proofs in the same Program ABI, without an old GET alias or second reader. Independent VM/native/packet/mixed expectations, authentic old caches, each OOM point, owned-result lifetimes, physical release and full applicable safety are separate verification obligations. This section does not claim complete language, complete stdlib Checked publication, default product or cross-platform qualification.

### 17.30 Entryless Checked Libraries and authentic imports

Compiler Modules carry an explicit PROGRAM/LIBRARY kind; an entry sentinel never determines authority. A Library retains authentic declarations, initializers, imports and definition-time constraint checks without allocating a user entry during inventory. It can be owned, checked, reverified, written and read, but cannot specialize directly into an executable Program, lower or seal. The linked PROGRAM requires authentic legal root/entry facts. Ordinary instantiation and provenance reverification still occur on Checked before immutable Program sealing. Every wire module, including provenance, encodes its kind. Unknown kinds, fake Library entries, missing Program entries and old formats reject without a second reader or synthetic entry.

A borrowed opaque compiler catalog independently owns checked library bodies. Complete packet digests, actual resolver authority, canonical/logical identities and source locators must match. Graph representation binds once at discovery; an existing SOURCE node cannot become CHECKED_LIBRARY through an import. A matched invalid library never falls back to AST, while unmatched imports continue ordinary Source resolution. Export queries grant no call authority; private calls still reject at the authentic declaration owner. The first owned Checked result deep-copies required facts and remains verifiable and executable after SourceResult, Session, graph and catalog destruction, without reparsing library source to supplement capability.

One remapper reserves all used target identities before copying bodies and relocating CALL. The authentic initializer may appear anywhere in the input function array. Temporary maps reserve actual scratch and free/refund it after success, OOM, work exhaustion or copy failure. Each mapped element consumes cumulative work; permanent bodies/names consume metadata. One reader cumulatively charges header, digest, payload decoding and ordinary reverification. Continuous reads and malicious valid-digest prefixes never reset the remaining work. Owned metadata is charged for the single published representation and temporary scratch refunded on exit. This reader contract does not claim that every Source phase now shares a single cumulative budget.

Within the Source construction context, metadata_bytes is the sole actual remaining balance. Complete SourceMemory headers/payloads, retained declaration manifests, Library/implementation reverification and query snapshot copying use that balance. Successfully owned storage is charged immediately, without subtracting a second cumulative allocated counter. Failure must not replenish the quota through unsigned underflow or continue allocating beyond it. Early release of private Source arena storage does not refund cumulative metadata charges; existing temporary scratch-map refunds remain unchanged. Final Built-to-Checked checking still has its independent stage budget. This correction does not establish a cumulative budget across every Source phase.

The first library-import implementation admits same-directory file-backed script authority, one module, zero-parameter Unit/i64 functions and CONST_INT/ADD_INT/CALL/RETURN. Unconnected tables fail explicitly without narrowing legal generics, nominals, interfaces, defaults or export const. Complete canonical remapping, declaration/default-helper facts, public const authority, package authentication and same-source stdlib Checked/native pairs with cache hits/misses remain obligations of the same pipeline. Source/packet/native/mixed expectations, instances, every OOM point, physical release and authentic old-identity rejection for this finite import loop do not establish complete language, safety or product qualification.


### 17.31 Checked purpose relations for parameter defaults

The original Built/Checked owns one DefaultTable containing authentic owners, full formal ordinals and helper identities. Names, Source-private ID arrays, queries and export order do not authenticate it. Validate every relation and unused default body in its declaration scope. Helpers have zero runtime parameters, are not exported entries, initializers or cleanup bodies, and carry the owner's isomorphic complete nominal-parent plus method-own parameters/constraints and exact formal result type. Their declaration scope can use private names without inheriting constructor, cleanup or body-effect promises. Valid defer children inside helpers retain ordinary cleanup origins.

Built/Checked CALL_DEFAULT and INVOKE_DEFAULT prove the caller's complete owner constraints, module/member and construction permissions before resolving the helper from owner/ordinal. Ordinary CALL/INVOKE/FUNCTION_REF cannot directly obtain helper authority. Within a local error handler, default computation uses INVOKE_DEFAULT with ordinary success/error continuations, result/error projections and owned cleanup. Errors cannot bypass catch or disappear when the owner call succeeds. CALL_DEFAULT targets hold owner/ordinal; INVOKE_DEFAULT args hold the same declaration metadata and its targets hold actual CFG edges. Metadata is not an SSA operand. Both have zero runtime arguments, zero immediate, the complete type argument vector and the exact formal result type. Migrate every existing local free/static/READ/constructor and generic default family atomically; finite initial library admission does not reduce the local language contract.

Specialization uses the existing Checked instance collector and per-instruction Origin proof, replacing CALL_DEFAULT only with ordinary CALL and INVOKE_DEFAULT only with ordinary INVOKE, clearing purpose metadata and independently revalidating it. Error edges and projection identities remain exact. Specialized Checked/Lowered keep no second instance-default table: the sole original table is deeply owned by provenance.source. Recompute owner/ordinal/helper and the full argument vector at the same caller/instruction position, with exact operation and CFG correspondence; equal-signature substitutes, role labels or arbitrary provenance grant no exemption. Local catches derive errors through the error continuation rather than joining ordinary CALL escape summaries. A fully explicit call to a generic owner does not instantiate unused helpers merely to populate a table. Closed original modules with defaults use the same specialization pipeline; Lowered rejects remaining purpose operations, and runtime has no separate default interpreter.

Tables, wire, cloning, provenance and canonical remapping account for actual metadata/scratch/work and publish nothing on failure. Ordinary instantiation completes before Program sealing. The sole format includes default records for every module and nested source, rejecting older formats. The implementation constants described in §17.6 own the actual sole schema/semantic and runtime ABI: compiler metadata or operations do not mechanically bump public runtime ABI, while actual consumers must still reject stale mandatory proofs at the same ABI. Complete capability requires freshly built independent VM/native expectations, producer-destruction lifetimes, all actual fault/physical-release points and batch qualification.

### 17.32 Multiple Checked Catalog inputs and Library strings

Extend the same Catalog, reader and Source remapper from §17.30 without a second linker or execution path. The sole constructor is xr_xir_compile_library_catalog_new(context,inputs,size_t count,output), replacing the old single-input signature. The sole resource view is xr_xir_compile_library_catalog_resources(catalog,size_t *count), removing the singular accessor. Construction requires output, non-NULL inputs and count>0; failures preserve output. A NULL SourceRequest catalog represents absence; no owned empty catalog. The view requires count, clears it first, returns NULL for NULL catalog, otherwise borrows the actual contiguous immutable bindings until catalog_free. NULL count returns NULL. Each independently owned Checked artifact and all identity text survive input packet/descriptor/text destruction. Separately zero-initialized binding and artifact-owner arrays are charged for actual storage, safely destroy any partial prefix, and publish only after every input succeeds.

Each input remains one independent dependency-free SCRIPT Library with a leaf logical path. Actual authority, complete packet SHA, existing canonical identity algorithm and declaration identity must agree. Every duplicate canonical rejects BAD_STRUCTURE, regardless of equal/different content, authority or physical root; no deduplication, first/last winner or new (canonical,root) key. Distinct canonicals may share an authority; actual resolution still checks exact authority and never falls back to AST for a matched bad binding. Multiple inputs do not imply inter-Library dependencies, package authentication, generic or general declaration linking.

Create one actual remaining budget. Check count storage multiplication/addition, metadata capacity and count<=remaining.work before dereferencing any input. Container, both arrays, actual text, every hash, read_remaining, shape and duplicate check cumulatively consume that balance without per-input resets or duplicate owned-reader charges. Charge at least one work unit for each input visit and duplicate candidate comparison, plus the bytes actually compared. A bounded pairwise scan is allowed; an uncharged quadratic loop is not. Refund temporary scratch on every exit, never cumulative work/metadata. Publish all inputs atomically, never a partial Catalog.

Finite Catalog admission adds STRING alongside existing i64 formals and Unit/i64 results, and only existing CONST_STRING/CONCAT_STRING to CONST_INT/ADD_INT/CALL/CALL_DEFAULT/RETURN. Unit formals, constructed types, generics, slots, implementations, provenance and dependencies remain unconnected; this consumer does not incidentally admit INVOKE_DEFAULT or error CFG and does not restrict the complete legal language. The ordinary Checked verifier checks every definition, unused literal and private/default helper; ordinary and default call permissions remain §17.31. Existing literal-length wire, STRING operations and runtime semantics add no proof authority or runtime payload, so retain sole Checked21/53 and Program25/Value15/Call19. Any discovered actual semantic/layout change requires renewed analysis and a freeze before implementation.

One no-emission source_literal_append(ctx,node,bytes,length,&id) manages the existing Source literal table. Local AST and already owned enum bytes retain established borrowed lifetimes; source_string_literal appends then emits the original CONST_STRING recipe. Reject invalid lengths/counts, nonempty NULL and growth overflow before charging legal append work. Charge one per legal append and the actual old element count when moving a vector; retain initial capacity16 and doubling. Failure publishes neither count nor ID. For imported nonempty literals, own exact length in SourceMemory and charge length copy work before append. Empty literals use NULL/0 without payload allocation. Never use strlen, terminator framing or content deduplication. Charge full headers/payloads through the true §17.30 balance, without an allocated shadow counter or early-release metadata refunds. Query has no runtime literal table or new authority API.

The sole SourceLibraryMap records literal_begin/count for a contiguous original-order range. Check CONST_STRING's nonnegative original ID against its own Library count before overflow-checked base addition; a valid merged index cannot rescue an invalid original definition. CONCAT_STRING still uses SSA operands and CALL_DEFAULT uses the existing function/default map. Refund the original function scratch map on all exits and commit next_function only after copying the complete Library. Never publish a partial Checked builder. Ordinary semantic-failure query snapshots retain the existing complete contract rather than requiring NULL for every failure.

Qualification includes two real Libraries each owning literal0 with different bytes, reversed Catalog order with fixed results, omitted/explicit STRING arguments, private-helper rejection, the original OwnedChecked executed after all producers die, Source/independent packet VM/actual native/mixed, two Instances, retained owned bytes read by length after Program destruction, and final physical zero. Empty, UTF8 and low-level three-byte a\0b literals must survive all four consumers; Source parser NUL rejection remains unchanged. Independent manual packets and correctly rehashed attacks cover original-ID-outside-source-but-inside-merged, unused invalid UTF8, length/count overflow, identities/authority/digests and every duplicate canonical variant. Fail every new actual allocation, release the first Library when the second fails, test cumulative exact/minus1 budgets and scratch refunds. Preserve all existing default, origin, budget and fault gates. This finite extension does not qualify mutable Library state isolation, complete Checked stdlib publication, complete product safety or final legacy deletion.

### 17.33 Finite typed value equality

The sole Checked57/wire22 carries this finite domain; the complete equality family and
public CLI migration remain incomplete. Equal uses bit4 of the existing marker:u32, with ordinary TYPE
definition-site proofs, inline/where conjunction and provenance revalidation. The first domain
is only bool, eight integers, f32/f64, string and recursive Array<D>. Other domains still reject
explicitly and remain goals. Same-T ==, != and real Core assertEqual<T: Equal> share one typed
relation. EQUAL=117, OP_COUNT=118 and stage mask7 take two VALUE operands and produce BOOL;
immediate is only0(EQ)/1(NE), with zero unused fields. NE inverts only a successful comparison.
Correctly rehashed56 and older packets reject before body allocation.

FLOAT retains IEEE NaN inequality and signed-zero equality; STRING compares full length/bytes;
Array compares length then indexed leaves, without pointer/shared-backing shortcuts around NaN.
Use budgeted explicit DFS rather than C recursion or a depth cutoff returning false. VM/native
consume one typed helper: borrowed inputs are neither copied nor dropped, and only OK publishes
bool. BAD_ARGUMENT/OOM/LIMIT preserve output and input owners; all exits refund real scratch/domain
allocations. Charge cumulative STRING bytes, Array elements and growth work. Exhaustion cannot
mean inequality or satisfy assertPanics.

Source/Owned query/clone, default helpers, Library, writer/reader, Checked specialization and
Lowered revalidation retain one constraint identity. No legacy Equatable, boxed-value adapter,
name whitelist or second executor grants authority. This family adds no public Value/Program
fields; current Value16/Call21/Program26 are defined by §17.6 and §17.34 and require actual
fresh layout/provider-rejection/generated-C gates. Require
independent full packets/valid-rehash, unused unconstrained definitions, same-named user
interfaces, shared-backing NaN, NUL/depth257, every actual OOM and exact/minus1, dead producers,
two Instances and physical refunds, separate fixed VM/native/mixed outcomes and central
default/ASan. Complete assertions/containers/CLI, paired stdlib publication and full safety remain OPEN.

### 17.34 Typed output and explicit configuration initialization

The sole XrXirOutputStatus is OK=0, OOM=1, LIMIT=2, OUTPUT_ERROR=3, BAD_ARGUMENT=4 or BAD_ABI=5. Renderer, byte sink and group provider return the same closed status. Failure while preparing a complete group never calls the sink; success calls it at most once, preserving actual lengths, embedded NUL, UTF8, empty-print newline and long strings. Already written IO bytes do not promise rollback. Unknown statuses become BAD_ARGUMENT, without a boolean conversion that loses resource failures.

PRINT failure preserves the exact Call status. For a valid configured provider, WRITE_STREAM maps OK to true and OUTPUT_ERROR to false. An absent provider remains Call OUTPUT_ERROR; OOM/LIMIT/BAD_ARGUMENT/BAD_ABI never become false. Existing cancellation priority remains. Resource failure is not panic and cannot satisfy assertPanics.

The current Call ABI is defined only by the implementation constant listed in §17.6. Provider/Sink first check that ABI and reserved=0; an absent callback requires canonical all-zero state. CallConfig/InstanceConfig check the current abi_version and exact struct_size before reading other fields. The sole xr_xir_call_config_init(config,size) and xr_xir_instance_config_init(config,size) return CallStatus and preserve every output byte on failure. The host lends the CallConfig TimeProvider and keeps its context alive until all receiving Calls/Instances retire; Task child Calls inherit the same provider from their authentic parent or root. Actual SDK target probes check layout; one Windows layout does not qualify another target. Old entries reject before callbacks and retired embedding symbols remain link failures; rebuilding old objects does not recover historical binary evidence.

Checked22/57, Value16 and Program26 retain their own actual contracts. Output migration grants no Source/Target/SDK authority and does not qualify complete safety, default stdlib caching or final legacy deletion. Independently expected VM/native behavior, every actual allocation failure, exact status, old-object rejection, producer lifetimes and physical release need separate verification.

### 17.35 Flat Tuple destructuring and atomic module publication

Flat `var` / `const` patterns admit identifier or `_` leaves, exact ordered arity, Unit and `(x,)` singletons. Evaluate the RHS once and prepare all field projections and mutable Cells before publishing local names; closure capture retains the existing Cell/ownership contract. An empty pattern accepts only Unit and an all-discard pattern creates no binding or module group. Actual types, Sendable, visibility, construction/execution authority and definition-time constraints with Checked specialization/revalidation remain mandatory; wrapping does not widen ordinary Unit or resource permissions. Nested/rest, array/object patterns, spread, match and leaf annotations reject specifically at the current entry while remaining language obligations.

The sole new SLOT_GROUP_INIT appends ordinal145; current OP_COUNT146 preserves every earlier ordinal. type=Unit; args0 is an operand-table offset and args1=m counts non-Unit payloads. The immediate packs first_slot in high u32 and n contiguous actual bindings in low u32. Prevalidate n>0, the entire same-module range, actual initializer, unpublished state, exact n/m, types and permissions. Unused fields are zero; Unit consumes no SSA/payload and forged placeholder IDs reject. Outgoing layout is m. Every stage shares this operation and VM/generated C call the sole xr_xir_instance_slot_group_init(view,first,n,compact_values,m).

The actual Call allocation domain, scratch, value limit and bounded work own preparation. Obtain every admission, copy, retained hold and cleanup resource in a private owned table before checking execution_status. Any failure or precommit cancellation frees preparation without a published slot or trace. The infallible commit installs all slots, flags/count/order before tracing; trace reentry sees the complete group and cancellation on the first trace does not roll back committed bindings. Cleanup allocates nothing and refunds each actual backing owner; initialization failures remain sticky.

This operation uses Checked semantic65 while wire25 and Value21/Call26/Program29 structures remain unchanged; §17.6 implementation constants still solely define current versions. Complete previous25/64 packets reject at the header with zero allocation. Independent fixed family roles construct current packets and preserve complete64 preimages as rejection evidence rather than deriving expectations from the writer. The new SDK helper needs same-source qualification through the actual165-entry (160 source+5 archive) recipe and five-archive consumers; all original345 ABI expressions and139 object responsibilities remain. Qualification retains forged Checked shapes, independent VM/native/mixed outcomes, every actual OOM/three-axis boundary, retain saturation, cancellation, producer/Program/Instance first-drop lifetimes and final physical zero. The flat subset does not replace full default/product safety or final legacy deletion.

### 17.36 Ordinary generic imports from Checked Libraries

This freezes the next import family; implementation and qualification remain pending. Extend the sole Catalog, reader and Source remapper from sections17.30–17.32 with ordinary free generic functions and their private function closure. The Library itself has one dependency-free module, TYPE binders and existing builtin marker constraints without interface witnesses. Parameters/results use admitted i64/string/bool, Unit results or that function's binders; operations remain the Catalog's admitted set. Ordinary definition checking proves unconstrained parameters, explicit/inferred/forwarded arguments and every unused definition. Sendable grants no arithmetic, member or construction authority. Valid new caller-defined types instantiate through the receiving Checked type pool; absence of Library-owned nominal tables must not restrict callers to scalar arguments. RESULT binders, Library-owned constructed/nominal tables, slots, implementations, provenance and dependencies await authentic mapping, without opening unconnected tables or new operations.

Reserve destination IDs for the authentic initializer and ordinary/private functions before relocating CALL, CALL_DEFAULT and literals through the same SourceLibraryMap. Deeply own each Generic's constraints, arguments, parameter_kinds and counts on the receiving ledger. Binder BASE+p remains declaration-local and instruction type_arguments ranges belong to the receiving function; blocks/SSA stay function-local. SourceContext.has_generics, SourceFunction.generic_owner and query generic counts/constraints/kinds represent the receiving declaration; free functions have no generic_parent and queries grant neither verification exemptions nor access. After all producers die, use the original owned Checked for specialization/revalidation, Lowering and Program sealing, without missing ASTs or runtime instantiation. Charge actual metadata/work, refund scratch on every exit and publish only a complete import. Do not mechanically bump versions if wire, Checked structural semantics and runtime ABI are unchanged; freeze any actual discovered change first and add independent rejection evidence.

Qualification includes a private generic helper, two Libraries both using binder0/function0, reversed input order and shifted destination ordinals, explicit/inferred/forwarded calls, new caller types, unused invalid definitions and denied external private calls. Execute VM, independent packets and actual native output after producers die, with two Instances and owned results. Preserve existing library/string/output gates and every new actual OOM, exact/minus1 axis, cancellation, physical-release and applicable safety responsibility. This finite family does not qualify complete Library state/dependencies, complete Checked library publication, installation or the whole product.

### 17.37 Checked standard library publication and ordinary execution

The standard library supplies one Checked XIR semantic input, including declarations, generic definitions, private implementation closure, module initialization, effects and ownership facts. The current published families are io/output and time; this does not qualify the remaining library families. Library templates are verified input rather than executable Program authority. Catalog admission verifies the complete Checked body, its canonical module identity and dependencies under the caller's cumulative resource ledger. Byte digests never replace semantic verification. Catalog ownership survives input/source destruction and copies physical roots. Missing or malformed advertised input rejects without a source fallback.

The Checked producer performs Source checking and Checked encoding without CGen, native compilation, object inventory or a runtime SDK dependency. Building the producer executable still needs the supported host C toolchain. Embedded immutable Checked bytes and their own component manifest contain no machine-code callbacks. CLI, LSP, VM and AOT obtain library input from this same Catalog independently of native code. VM specializes, reverifies and lowers reachable instances before ordinary immutable Program sealing. VM binding does not look up or replace standard library functions with cached native entries and needs no C compiler at execution time. AOT compiles library and user XIR together through the ordinary C backend.

Standard library native registries, matching factories, cache leases, paired build identities, object/C mirrors and cache-specific sealing APIs are removed. No compatibility flag, empty cache or second execution path remains. Ordinary native functions, bidirectional VM/native mixed execution, shared Value/Call/Program/Instance, resumable ABI, CGen, necessary platform hosts and the independently verified runtime SDK remain. Actual SDK target/profile/ABI and generated native code admission retain their own rejection boundaries.

Core publication installs only the Checked component and its exact module/length/digest manifest. The SDK component verifies its own target, ABI, source and archive manifest independently; SDK-only installation needs no standard library pair. Components and canonical relative paths reject before publication, and failed verification preserves any previously published manifest. Real Core/SDK/full installs, relocation, source-free VM/AOT, user-created generic types and missing/corrupt components require independent tests. Complete library delivery is separate from removal of the cache for the currently supported family.

Preserve the independent seven stdout bytes out\0 followed by U+4E2D, four stderr bytes err! and empty; two Instances, four provider outcomes, imported leaves and user wrappers, same-spelling user declarations, producer death, escaped Function/result lifetimes and physical release. Retire only cache match/lease/object-pair assertions. Every actual preparation and bind/seal allocation failure, exact/minus1 resource axis, retry without ledger refill, failure-preserving take and zero-allocation cleanup remains covered on the ordinary paths. W1–W4, portable C11, applicable provider/sanitizer gates and all existing generic/library/output obligations remain.

Current publication retains the private io/output routing body and all eight time exports, its three private scaling constants and authentic initializer. CLOCK_NANOS, UTC_OFFSET_AT and TIMER_AFTER_MS import as ordinary verified operations, retaining clock kinds, timer suspension effects and module-slot relocation without cached native callbacks. Bare `import time` selects the Catalog by exact authority and logical path before source; absent or malformed source cannot change this closure. Private library var remains prohibited until the complete Task322 protection gates pass. Codegen optimizer-barrier identities are not published by this change.

The sole Checked install manifest uses schema2: every components row contains role, path, module_identity, length and sha256. Identities and relative paths are unique. Schema1, an empty inventory, noncanonical identities, duplicates, missing files and wrong digests reject; the manifest is atomically published last. Multi-component construction shares the cumulative resource ledger, frees scratch and admitted artifacts on failure and preserves an occupied output.

### 17.38 Shared root execution facts and owned causes

After complete Checked/Lowered verification, the sole owned XrXirEffects derives independent requires_root and unresolved facts per function; both may be true. Missing data, zero initialization and failed inference never prove NONE. Mutable module slot reads/writes/PLACE and authentic module initializer identities require root. Const reads/PLACE prove Sendable in the actual definition context; a type failure requires root, while allocation/budget failures abort unchanged. Group initialization uses the existing high32 first-slot encoding. Library mutable variables and nonSendable constants remain forbidden.

Use the sole reverse execution graph for CALL/INVOKE, authentic default helpers and registered cleanup. Cleanup propagates root facts without changing control-effect rules. Indirect/requirement calls consume the authentic callable closed upper bound; NO_SUSPEND remains independent of root permission. FUNCTION_REF does not execute its body, and local variables/cells are not root state merely because they are mutable. A GO child is not a same-flow parent call edge; actual parent argument preparation still contributes to the parent. Unclassified executing operations reject, and runtime paths conservatively join independently of optimization.

Queries borrow facts and two separate shortest numeric cause chains from the same summary, which survives producer artifact destruction until freed. Local terminals have distance0; CALL/cleanup steps strictly decrease callee distance. Equal-distance choices order actual instruction/callee/cause/slot identities rather than adjacency insertion. Solving, causes and type proofs share cumulative resources; failure publishes no partial summary and never overwrites occupied output. The nonparameterized boolean graph costs O(I+F+C), excluding type proofs and higher-order variables. This query contract changes no wire/opcode/ABI and does not complete GO consumers, callable parameter bounds, execution identities or library-state protection.

GO consumers obtain permission from the final root facts in that same summary, without repeating slot or indirect-call root inference. Known root and unresolved both reject; when both occur, the primary diagnostic selects known root while retaining both causes. The current SLOT_PLACE borrow-shape limit propagates independently: root NONE for Sendable const does not remove this unqualified limit, and shape failure is never mislabeled root or unknown. Roles, parameter/result and capture Sendable, Task errors and all type/ownership/visibility obligations stay separate; GO argument preparation still executes in the parent. Source distinguishes required instance-root execution from missing worker-effect proof. This slice keeps the existing function-level location; complete user function/variable cause payloads and precise GO-expression locations remain open.

The owned cause-trace copy interface copies finite known and unresolved numeric chains from the same effects owner. Facts and steps borrow only the independent trace; they remain readable after effects, Checked/Lowered artifacts and their original producer are released. Valid NONE may produce an owned empty trace. Copy requires the same actual resource owner and an empty output, rejects invalid arguments before work, admits cumulative resources before atomic publication, and releases temporary ownership on OOM or budget failure without refunding charges. Free neither allocates nor formats; the final real resource references and physical counts reach zero. This interface adds no wire or runtime ABI and is not complete Source-name, origin or GO-location reporting.

Closed callable root bounds occupy the existing u32 flags: NO_SUSPEND=1, ROOT_NONE=2, ROOT_REQUIRED=4, ROOT_UNRESOLVED=8. Only root masks 2/4/8/12 are valid; 12 retains both requires_root and unresolved. Old 0/1, NONE combined with another root bit and unknown bits reject. Ordinary explicit fn defaults to UNKNOWN; NO_SUSPEND never proves NONE. Identity includes all flags and nested signatures. Only the outer callable can weaken with unchanged parameter types/modes, result and nested identities: NONE fits NONE/ROOT/UNKNOWN/mixed, ROOT fits ROOT/UNKNOWN/mixed, and UNKNOWN or mixed fits only UNKNOWN/mixed. NO_SUSPEND may remain or be discarded. Lost precision cannot be recovered from a target address. Joining unions the two root facts with NONE as neutral; NO_SUSPEND survives only when both operands promise it.

FUNCTION_REF construction does not execute its body, but its advertised bound must cover the authentic target facts from the same effects owner, even when unused. Every authentic interface implementation body must also satisfy its original requirement bound; receiving context does not grant a body promise. The common Checker validates complete structure/types/constraints/access before using the sole execution graph for root bounds and GO obligations. Precise ordinary references subsequently use an unpublished owned prepared owner bound exactly to the verified Module and owned INFERRED/FIXED value-flow records. Fixed explicit fn boundaries cannot refine by guessed targets; unknown dependencies remain UNKNOWN. Before the finite worklist closes and ordinary reverification succeeds, prepared state proves neither Checked nor NONE. There is no skip_go, unchecked public entry or second product pipeline, and no recipe/AST borrow survives its owner.

This flags meaning uses the sole Checked semantic70; schema25 retains its existing u32 shape. Public Value22/Call28/Program29 fields and layouts remain unchanged. Old semantic69 and old 0/1 callable flags reject without a second reader. SDK source fingerprints, independent stdlib Checked components and consumer vectors require actual renewed qualification. This freezes only closed-bound foundations; precise Source references, sealed Program authentic entry-bound admission, real child indirect execution, finite parameter formulas, complete Library type mapping, full user causes and Library-state protection still require separate implementation and validation.

Prepared ordinary reference refinement records owned INFERRED/FIXED value identities before region recipes are released. Ordinary direct references and closure sites close against authentic targets on the existing effects owner. Explicit callable parameters, annotations, results and conversion contexts remain fixed upper bounds; equal provisional UNKNOWN identities do not erase a boundary. A private COPY preserves it and becomes the sole ordinary FUNCTION_WEAKEN when closed identities differ. Private structure/SSA/constraint/access preparation publishes no Checked. The common complete Checker verifies all effects and permissions on both construction memory and its independent owned copy before publishing only that copy.

COPY/PHI/local Cell, closed captures, Nullable wrappers and readonly Tuple/Array construction and projection synchronize identities. Callable PHI and uniform Array inputs use the sole outer weakening relation; the two root facts close independently. Fixed composite nested identities cannot vary. Unsupported nested weakening, shared mutation, element updates or Nullable branch joins retain a conservative bound or reject; finite higher-order dependencies and container alias flow remain incomplete. NO_SUSPEND, GO borrow shapes, errors and Sendable obligations remain independent. Preparation, closure and query copying share the original finite ledger without wire, schema, semantic or public ABI additions. This implementation candidate still requires fresh builds and both configurations' resource and safety gates; it grants no runtime or VM/native execution qualification.

Authentic callable targets may coexist with an opaque advertisement. Error unknown may discharge that advertisement only when actual sources are exhaustive. Finite evidence obligates every argument, copy/PHI input, local write, target matching the complete call key and actual RETURN exit. Positive dependencies strictly decrease rank; unrooted cycles and deletion of all completeness facts reject. Declaration-root formals retain external sources; fixed boundaries and FUNCTION_WEAKEN grant no precise identity. The receiver checks closure and positive support against current owned Input and the same finite relation, without deriving authority from legacy coverage ranks. Persistent return and parameter coverage fields, their separate rank solver and receiving replay are removed. Error completeness queries consume the same finite relation, whose full validation remains mandatory after the final callback. Every captured callable column has its own completeness fact, including empty columns: an empty descriptor does not prove absence of hidden environments. A complete callee identity cannot substitute for column evidence. Returned closures retain actual nested columns, typed at each column's declaring formal. Construction writes candidate Error rows, throws and Task Error permissions from geometrically framed finite facts. After the last callback, the independent receiver checks complete closure, positive support and every projection before publication. Published effects cannot regain construction write capability. Producer discovery records belong only to Workspace and are physically released before finite evidence is admitted. Final retains no old producer table; sealed returned-source and capture projections read the same finite relation and cannot recover constructor capability. Class discovery rows and their returned masks and ranks also belong only to Workspace and are physically released after finite construction and before sealed projection. Final retains no old Class inventory. Compiler and runtime Class queries read the same finite relation. Cell terminals still check actual ROOT contributions and their witnesses; removing old Class replay does not remove terminal validation. Primitive ROOT contributions and terminal witnesses are read from current owned Input. Input and Final retain no precomputed local ROOT seed rows. Constructor proposals belong only to Workspace and are cleared and released before finite proof construction. Sealed readers do not rerun callable-origin fixed points or returned-origin replay. Error and deferred correspondence project the same finite relation into request-local scratch, without storing or querying constructor-certified identity bits. Class and Cell terminals borrow only current heads, bases and the common Cell evidence. Before scratch allocation, only bounded dimensions are calculated. Afterwards the actual Input, key, namespace counts and array geometry are framed again. A local view never replaces complete semantic validation after the final callback. Completeness construction borrows current Input and heads only within one callback-free interval. A possible fact-relation growth discards those views before emission and reframes actual Input and Final afterwards; no stack address survives the call. Local Control seeds are not cached in Input. Construction and receiving share read-only primitives for current opcodes and actual callable signatures. Construction writes private result rows during the complete canonical run walk; receiving checks real seeds, call edges and finite support. Complete physical correspondence between Source and Input remains necessary, but their agreement cannot replace independent effect evidence in Final. Finite Error construction and receiving borrow current Input geometry only within one callback-free interval, without retaining semantic conclusions. A full fact buffer first unwinds the equation walk, then invalidates its view before growth. Current ranges are reframed after allocation; constructor fields are cleared before old facts are released. Ranges are reframed after that release callback, and a subsequent walk opens a fresh view. Complete closure equations and strictly descending finite support remain mandatory. Complete higher-order and generic families, complete effect verification and retirement of the old solver remain unfinished.

ROOT primitive marker queries for immutable constructed slots use request-local capacity scratch. The original complete predicates still check types, generic constraints, interface closures, projected fields and Sendable. An attempt only claims or logically releases existing buffers and invokes no allocation or release callback. Missing capacity unwinds all head, run and descriptor borrows before growth; current Input and the function namespace are framed again, and the next attempt starts with no proof facts. Capacity retains no domain pointer or semantic verdict. Failure leaves output untouched and never refunds work. Actual release still requires current geometry checks. This does not replace complete semantic ROOT RHS, general V or typed allocation identity evidence after the final release callback; those obligations remain unfinished.

### 17.39 Bounded CTFE scalar local storage and short circuiting

Compiler execution receives completely reverified Lowered input. It admits the entire reachable direct-call closure of bool/integer ordinary functions before execution. SCALAR_LOCAL_NEW, SCALAR_LOCAL_READ and SCALAR_LOCAL_WRITE use the same scalar step and target frame offsets as the VM. A local write produces Unit and falls through; it is not a control-flow terminator. Actual frame accesses consume work. Existing steps, whole-stack depth/frame bytes, output bytes and cumulative compiler ledger limits remain; a callee does not reset them, failures refund no charges and preserve canonical Unit output.

Source &&/|| preserve short-circuit semantics through this storage, the ordinary Checked→specialization reverification→Lowered CTFE pipeline, and an independent complete Source replay that checks ordinary constant recipes. An unexecuted pure arithmetic error may be skipped; reachable I/O in an unexecuted branch still rejects the entire closure. Root authority or effect=NONE grants no determinism.

This section does not admit owned Cells produced by ordinary var, owned/path operations, aggregate/string exports, unknown function values or native/Instance execution. Each requires authentic type, lifetime and charging interfaces plus independent qualification; stack scalar storage does not establish those capabilities.

### 17.40 Bounded CTFE CFG backedges and declaration identity receiving

Leaf CTFE accepts scalar CFG backedges after full Lowered reverification. PHI values select the actual predecessor and copy in parallel through the shared scalar edge kernel. Execution shares the original steps/watchdog and compiler ledger: a backedge neither resets nor refunds charges, and a nonterminating loop rejects at its finite step limit while preserving canonical Unit output. Full receiving still checks PHI predecessors, targets, offsets and signatures; block ordinals do not prove termination.

CTFE requires actual ordinary function declaration identity. Structurally valid Lowered input without a declarations/functions table grants no execution qualification; leaf and direct-call entries reject with NOT_LEAF and NOT_SUPPORTED respectively, preserving output and spent charges. Module initializers, nominal/cleanup owners, unsupported actual operations and reachable I/O retain individual rejection; root or effect flags grant no determinism. Leaf retains its no-CALL boundary; finite calls use the separate complete-closure receiving entry.

### 17.41 Canonical CTFE Unit returns and ordinary Source replay

Ordinary Unit-result functions without value parameters can enter actual CTFE closure admission. Their Unit RETURN preserves zero type/reserved/payload and has zero target logical output size. A Unit return has no SSA storage slot, so a child return must not write that slot; the caller retains scalar parameters and other live values. Unit is not admitted as an ordinary value argument, and receiving still repeats actual type and complete Lowered identity checks.

Source receives Unit comptime results through the same bounded CTFE pipeline and independently replays ordinary Unit expressions, preserving site matching, coverage and canonical result verification. Empty blocks and blocks ending in ordinary statements produce Unit; owned local state continues to require the actual value-domain interface. A comptime block grants no nonlocal return from its enclosing function. I/O, nonterminating loops and unsupported actual operations retain closure or budget rejection, with failure outputs and the original compiler ledger preserved.

### 17.42 Bounded CTFE Rune values and ordinary Source constants

Rune joins bool/integer admission for actual scalar parameters, results, locals and direct-call closures. CONST_RUNE, INTEGER_TO_RUNE and RUNE_TO_INTEGER use the existing shared execution kernel. Rune equality validates both complete Unicode scalars and compares code points; it does not interpret Rune as an integer type or host character. Valid payloads are 0..0x10ffff excluding 0xd800..0xdfff. Invalid Rune arguments reject with BAD_ARGUMENT; out-of-range integer conversions reject with NUMERIC_RANGE, preserving canonical Unit output. CONVERT_NUMBER continues to admit only integer-to-integer conversion and grants no floating admission.

Canonical target layout determines exported size: Rune occupies four bytes and output_bytes=3 rejects. Host carrier sizeof and UTF-8 length do not determine that budget. After actual Checked/specialization reverification/Lowered execution, Source independently replays an ordinary CONST_RUNE recipe with complete site, type, canonical-value and coverage checks. Nested comptime and ordinary Rune calls retain full closure admission. Existing steps/depth/frame/output ceilings, the sole cumulative compiler ledger, physical OOM and final-owner cleanup obligations remain. This family grants no managed aggregate, string, unknown function-value or runtime-fallback qualification.

### 17.43 Private Cell execution on the compiler ledger and Unit tail assignment

After admitting the entire actual call closure, CTFE allows frame-private Cell<Unit/bool/integer/Rune>. Ordinary var CELL_NEW/READ/WRITE, lazy CELL_LOCAL_WRITE and LOCAL_UNINIT use authentic existing Value operations. Type metadata is independently copied into a compiler TypeArena; value storage uses the original XrCompileResources-backed Domain. Allocation, copy, traversal and Domain work retain one cumulative ledger and physical FI. Local receiving fuel bounds one scalar check; it neither clones, resets nor refunds the compiler budget. Scalar entries without Cell operations create no such Domain/arena.

Actual owned offsets are released on normal and child returns and on step, budget, OOM or arithmetic failure. Frame setup prepays its cleanup offset scans; release needs no remaining execution budget and allocates nothing. Each Cell access checks the same private Domain. Parameters and exports remain limited to canonical Unit/bool/integer/Rune results and ordinary scalar arguments; external Cells, ref loans, module state and arbitrary owned values are not admitted. Full type, predecessor/PHI, target, identity, signature, reachable-I/O, depth/steps/activation-byte and original output checks remain. Root/effect flags grant no purity, and no Instance/native/fallback runs.

A Unit block's tail assignment may carry an ordinary expression's internal ID, but its helper Unit RETURN must use zero, creating no Unit SSA slot or forwarding that ID. Source independently replays the complete input, matches sites and canonical results and receives it through the ordinary Checker. Private Cell execution exports only actual scalar/Unit results. This family grants no Cell/aggregate/string export, function-value, cleanup-function or suspension qualification.

### 17.44 Owning CTFE String exports and independent Source receiving

String parameters, results and Cell<String> use authentic Value/TypeArena storage and the original compiler Domain. External String arguments first become independent full-UTF-8 snapshots on this compiler ledger. Internal calls use owned-slot retain/copy/move; normal, child and all failed exits release every slot. Constants, concatenation, owned local copies, rune-count length and equality retain existing Value semantics. Scanning/copy/comparison spans pay original cumulative work before execution, and Domain allocation/resize uses the same ledger. No Instance/native/AST fallback runs; root/effect flags grant no purity.

String output size is its actual UTF-8 byte count, not a host pointer, carrier sizeof or rune count. Empty strings can export with output_bytes=0; exceeding the caller-selected logical output limit under17.61 rejects with OUTPUT_LIMIT and preserves Unit output. Publication first obtains an independent owned reference. Frame/Artifact/Source/ledger-caller death cannot dangle the result; final drop allocates nothing, refunds no cumulative fees and only decreases live bytes.

Each original and replay Source site holds its own real result. Independent replay copies complete bytes into its ordinary literal/CONST_STRING recipe before complete Checker/query publication. Embedded NUL retains explicit length; unknown/duplicate/extra/type-mismatched sites still reject. Every partial result and second-construction/charging/publication failure releases its owners. Target/profile and original steps/depth/frame/output and compiler three-axis bounds remain; arbitrary aggregate/function-value/resource-handle exports are not granted.

### 17.45 Bounded CTFE String comparison and readonly search

CTFE admits String byte-order comparisons (<, <=, >, >=), contains, startsWith, endsWith, indexOf and lastIndexOf in the complete Lowered function closure. Existing Value operations determine semantics; no native, Instance or AST evaluation path is introduced. The indexOf start and both search results count Unicode scalars, as does String length. Comparison uses complete UTF-8 byte order and embedded NUL retains its explicit length. Empty patterns, missing-result -1 and start equal to scalar length retain ordinary runtime rules. A negative or excessive start returns NUMERIC_RANGE; Source reports a value range violation and preserves output.

Variable scans prepay a conservative upper bound on the original cumulative compiler ledger before calling Value operations: comparison byte spans, each candidate byte's pattern comparison and loop bookkeeping, the search algorithm's skip-table initialization and pattern visits, and UTF-8 index-conversion scans. Every sum and product checks overflow. Unpayable or overflowing work rejects BUDGET before an unbounded host search. Empty patterns and established range errors require no scan. This prepayment creates no quota, refund or reset of the original 128M work, 64MiB allocated and 8MiB live limits.

Inputs still become compiler Domain snapshots. Arithmetic-range, OOM, step and work failures release all frame owners and preserve caller Strings. Source retains two independent constructions, ordinary constant recipes, complete Checker and query publication. Reachable I/O still rejects even when a search condition leaves its branch unexecuted. This family grants no arbitrary aggregate, function-value, resource or cleanup-path admission.

### 17.46 Immutable compiler Tuples and independent constant receiving

CTFE receives completely reverified type pools and ordinary function closures. Iterative admission accepts Unit, bool, integer, Rune, String and immutable Tuples of these families. A type ID has meaning only in its actual owning descriptor pool. Cyclic descriptors, open types and fields carrying function, Cell or resource authority reject; root/effect flags grant no determinism. TUPLE_NEW constructs authentic Values from the complete ordered field vector. Unit fields retain their position without an SSA slot. TUPLE_FIELD, internal Tuple arguments/child returns, owned locals/parallel PHI and private Cell<Tuple> preserve real owned references on the same compiler Domain. External Tuple arguments still require bounded cross-arena receiving and currently reject fail closed.

Descriptor DFS, summaries and every metadata allocation use the original ledger. Nested receiving prepays the complete expanded type shape; repeated field positions count each occurrence and data sharing refunds nothing. Overflow or unpayable work rejects BUDGET. Constructor argument vectors use complete arity in actual activation bytes. Traversal scratch uses the remaining original frame quota, including simultaneous old/new blocks during resize. Original steps65536, depth128, frame65536, the output ceiling in17.61, allocated64MiB, live8MiB and work128M remain without reset or refund.

Tuple export size recursively sums target scalar storage sizes and actual String UTF-8 bytes in field order. Unit contributes zero; host pointers, ownership headers, type IDs, carrier sizeof and padding do not count. Exceeding the original request ceiling preserves Unit output. Publication first obtains independent ownership. The type arena, nested Tuples and String fields remain live after Source/Artifact/ledger-caller death. Final drop allocates nothing and refunds only live bytes.

Source matches actual type structure across owners for helpers and replay results, without assuming equal local type IDs. Independent receiving uses iterative owning frames to record ordinary field constants and TUPLE_NEW recipes, followed by the complete Checker and query publication. Explicit NUL length, Unit positions, closed generics and original site/owner/expected coverage remain. Field, OOM, budget, construction and publication failures release all temporary results. This admission grants no complete Array/struct/enum, Tuple equality, function-value or cleanup-path qualification.

### 17.47 Bounded CTFE floating bits and target constants

After complete Lowered reverification and entire direct-call closure admission, CTFE permits f32/f64 arguments, results, ordinary locals, private Cells and immutable Tuple fields. CONST_FLOAT, negation, arithmetic, relations and concrete numeric conversions reuse the existing integer-only IEEE bit kernel. They depend on no host FPU, Instance, native or AST fallback. Subnormals, nearest-even rounding, canonical NaN, Infinity and signed zero retain ordinary execution semantics; floating division by zero produces IEEE results. Out-of-range, NaN and infinite floating-to-integer conversions return NUMERIC_RANGE and preserve Unit output.

Each floating operation prepays 1024 work units on the original cumulative compiler ledger before entering a numeric API. This conservative fixed upper bound covers 64-bit decode/pack, normalization, product carry scans and long division; these loops depend only on fixed format widths. Prepayment creates no cloned quota, reset or refund; an unpayable reserve returns BUDGET first. Complete type, identity, CFG, reachable-I/O and original steps/depth/frame/output/allocated/live/work limits remain.

Logical f32 and f64 outputs occupy four and eight target bytes respectively; Tuple fields continue to sum target storage sizes. f32 inputs require zero high bits and canonical NaN encodings; f64 retains ordinary Value admission rules. Independent Source replay rechecks target canonical floating payloads, records ordinary CONST_FLOAT recipes and invokes the complete Checker. External Tuple, arbitrary Array/struct/enum, function-value and cleanup-path qualification is not granted by this admission.

### 17.48 Compiler-owned Nullable variants and bounded constant receiving

After complete Lowered reverification and entire reachable direct-call closure admission, Nullable wraps admitted primitive values, String, immutable Tuples and legal nested Nullable values. Type IDs still belong only to their actual immutable pool. Iterative family admission rejects cycles, illegal elements and Cell/function/resource authority. NULLABLE_NONE/SOME, IS_SOME and UNWRAP use authentic Value operations on the original compiler Domain to construct, observe or independently retain the active payload. Internal arguments/child returns, owned locals/parallel PHI, Tuple fields and private Cell<Nullable> preserve ownership. Unwrapping None returns the distinct NULL_UNWRAP status; Source reports a positioned compile error, preserving Unit output and releasing every frame.

Logical export obtains discriminant bytes from the sole TypeArena storage layout and adds the recursively measured active Some payload. None has no payload cost. Inactive storage, alignment padding, pointers and ownership headers do not count. The current canonical Nullable tag occupies one byte: None<i64> uses one byte, Some<i8> two, while Some<i64> requires nine and is checked against the caller logical output limit from17.61. Iterative export scratch retains the original frame quota and simultaneous old/new resize peak. Target scalar sizes, String UTF-8 lengths and zero-byte Unit Tuple fields remain unchanged.

The complete finite type shape prepays original ledger work before each Value receiving operation; None does not evade type admission. Nullable equality admits only the Nullable chains and primitive/String leaves supported by the existing common Value equality owner. NaN, signed zero and complete NUL bytes retain that sole semantics. Fixed numeric work and active String scan spans pay the original cumulative ledger before comparison; overflow or an unpayable reserve returns BUDGET first. No second semantics interpreter, quota, refund or Instance/native fallback exists.

Independent Source replay matches authentic type structure across owners, retains actual variant and field owners, and iteratively records ordinary NULLABLE_NONE/SOME and payload constant/TUPLE_NEW recipes before complete Checker and query publication. Original site/owner/expected coverage and every failed-prefix release remain. External Nullable and other composite arguments still require bounded cross-arena complete snapshot receiving and currently reject explicitly. Array/struct/enum, function-value and complete cleanup qualification are not granted by this family; original budgets and mandatory safety gates remain.

### 17.49 Bounded compiler Arrays, private mutation and capacity receiving

After complete Lowered and entire actual direct-call closure reverification, CTFE uses authentic ARRAY_NEW/REPEAT/GET/LEN, CAPACITY/WITH_CAPACITY/RESERVE, SET/PUSH and private Array Cell CELL_PLACE/PLACE_READ/WRITE operations. Family admission accepts primitive/String leaves, pure Array chains, Tuple/Nullable elements with statically bounded receiving spans and legal outer Tuple/Nullable wrappers. Internal arguments, child returns, Cells, owned locals and PHI retain the original Value/TypeArena/Domain. No Instance/native or AST fallback runs, and root/effect flags prove no determinism. Only synchronous places from actual current private Cell roots may mutate; module roots, external Cell/ref and unsupported field/index projections reject.

Type shapes report costs and variable admission spans, never Value or execution authority. Metadata, vectors, copy, scans, growth and cleanup prepayment use the original cumulative ledger. Bounded shallow header observation obtains Array length; length times the complete static element shape prepays a conservative receiving bound before calling Value, with overflow checks. Iterative owning observation locates variable Array spans inside Tuple/Nullable wrappers without host recursion. Scratch consumes the remaining original frame quota, including simultaneous export-stack and Value-admission scratch peaks. Unpayable work returns BUDGET first; original budgets, steps, depth and nonrefundable charges remain.

Existing array_get admits the entire Array first. If an element contains another boundary requiring variable Array-content admission, such as Array<Array<Tuple<...>>> or Array<Array<i8?>>, current APIs cannot obtain its internal length through bounded observation before that call. This specific family currently fails closed pending Value-owner observation/receiving that charges before each access. No second Value representation or unpaid preliminary scan is introduced, and this interface gap does not mean the complete Array objective is achieved. Pure Array<Array<i8>> needs no such deep receiving and can execute. Arbitrary Array equality, other Array methods and complete paths are not granted here.

Logical export recursively sums active elements' target scalars, String bytes, Nullable discriminants and Tuple fields. Empty Arrays use zero bytes; capacity, pointers, ownership headers and inactive storage do not count. Actual capacity remains observable ordinary semantics. Independent Source replay preserves it through WITH_CAPACITY, private Cell, element PUSH and CELL_READ recipes, rather than rebuilding a literal with different capacity. Every failed prefix releases temporary owners. Exported types, elements and ledger remain valid after Source/Artifact/caller death; final drop allocates nothing and refunds only live bytes.

Authentic COW writes preserve prior snapshots. Negative length/capacity returns NUMERIC_RANGE; bounds errors return the appended compiler-only BOUNDS status. Source reports positioned compile errors, preserving Unit output and borrowed values. Foreign composite snapshots, elements with nested variable receiving, nominal/function/cleanup and mandatory shared/full safety qualifications remain part of the original objective; this limited development qualification proves no completion.

### 17.50 Original-ledger prepayment for common Array/Nullable equality

After complete Lowered, actual family and entire reachable closure admission, XR_EQUAL compares admitted Array/Nullable chains and the primitive/String leaves supported by common Value equality. Only existing xr_xir_value_equal determines the boolean. The prepayment walk adds no numeric, String or container comparison semantics. Shared backing or identical addresses do not prove reflexivity: a NaN Array remains unequal to itself, while signed zeros retain common IEEE equality. Capacity does not participate in content equality; NUL retains complete String length. Tuple/nominal or execution/resource-bearing equality still requires authentic owner support, never a guessed capability from a type name.

An iterative owning pair walk charges before each header/type/child access. Shallow Array lengths and active Nullable variants bound later spans. Each authentic Array getter prepays its entire receiving span; complete String comparison bytes and fixed-width work for every floating leaf pay the original cumulative ledger before common comparison. Bounds are conservative; overflow or unpayable work returns BUDGET first, with no reset or refund. Length and None branches require no unused-payload scans. Actual comparison still calls the same Value semantics, without an unbounded host walker, Instance/native execution or AST fallback.

The prepayment stack consumes the original remaining frame limit, including old/new resize blocks and simultaneous getter-admission scratch. It releases every stack and temporary reference before common comparison, whose Value scratch remains independently bounded. Physical OOM and work/step/frame failure preserve Unit output, original borrowed values and spent charges, while releasing all temporary/frame owners. This common path atomically replaces the old Nullable-specific equality branch. Source retains two constructions, independent ordinary BOOL constants and complete Checker/query publication. Original budgets, safety gates and the precise Value observation gap for deeper variable receiving remain; development qualification is not complete P11.

### 17.51 Bounded receiving and mutation of private Array index paths

After complete Lowered and entire reachable closure admission, CTFE supports INDEX_PLACE chains rooted in authentic private Cells. Each projection carries a type and an already evaluated index; each read or write resolves the current root again, retaining no interior address across operations. The chain must terminate at an admitted Cell in the current compiler Domain. Field paths follow17.53 and private Class object roots follow17.60; module roots, foreign Cells and projected Cell authority gain no admission. Complete family restrictions remain, including explicit refusal of deeper variable Arrays that lack bounded receiving interfaces.

Path counting and construction, every type/header observation, complete getter receiving spans, final public path receiving and the capacity bytes of every possibly copied ancestor prepay the original cumulative ledger before access. Push additionally prepays possible leaf growth. Overflow or unpayable work returns BUDGET first. Path steps consume the original remaining frame quota; observation and final Value scratch receive only the balance after those steps. All temporary observation owners are dropped before common mutation to avoid manufacturing sharing. Sole Value path read/write/push operations determine ordinary semantics, COW and publication; CTFE introduces no second mutation algorithm.

Nested set/push, PLACE_READ/WRITE and the ordinary reserve read/construct/writeback recipe follow this path. Existing ordinary Array method recipes can compose admitted operations, including contains/indexOf, String join, clear/reverse/unshift/pop/shift/resize/fill/concat/entries; each still requires actual opcode, type and whole closure admission. Internal function-value callbacks follow 17.55; numeric formatting follows 17.52. Source retains independent ordinary constant replay. Exported path results still count active logical bytes under the original output ceiling.

Existing snapshots retain ordinary COW semantics. Physical OOM, bounds and work/step/frame/output failure preserve empty output and release every frame and temporary owner without refunding cumulative charges. After Source/Artifact and ledger caller death, the last owned result retains authentic type/Domain lifetimes and final drop allocates nothing. Path development qualification does not replace complete P11, public sanitizer, provider or other original gates.

### 17.52 Common scalar text and original-ledger formatting work

After complete Lowered and entire reachable closure admission, TO_STRING supports bool, integers, Rune and f32/f64. Sole xr_xir_scalar_text produces ordinary decimal integers, true/false, complete Rune UTF-8 and shortest round-trip floating text. CTFE invokes neither Instance output nor another converter. Floating text retains the common integer-only IEEE formatter; signed zeros, subnormals, NaN/inf and exponent notation depend on neither the host FPU nor locale. NUL retains explicit lengths. Ordinary numeric/bool/Rune Array join recipes use this same TO_STRING admission, granting no I/O, identity or external-state authority.

Before each formatter call, bounded metadata observation and algorithm work pay the original cumulative ledger and fixed workspace consumes remaining frame. Integer/bool/Rune reserve 256 work and 512 frame bytes; floating zero/nonfinite values reserve 1024 work and 512 frame bytes. For finite nonzero floats, d is the magnitude of the normal unbiased binary exponent or the lowest possible subnormal exponent. A reserve of 131072+(d+2)*2048 work and 16384 frame bytes covers at most 17 digits/9 subtractions per digit, complete bigint copies and normalization. Cost selection reads width/exponent only and determines no text semantics. A compile assertion bounds the common decimal workspace sizeof to 1024; growing it requires reproving work and frame limits. Insufficient frame or unpayable work fails before entering formatting. Authentic String copies, allocations and owners remain on the original Domain/ledger.

Logical export still counts complete UTF-8 bytes under the original the output ceiling in17.61 ceiling. Longer internal text may participate in comparisons without gaining export permission. Source independently replays ordinary String/Bool constants through complete Checker/query publication. Physical OOM and work/step/frame/output refusal preserve empty output and borrowed arguments, retain spent charges and release every frame/temporary owner. An actual formatted last String remains valid after Source/Artifact/ledger caller death and final drop allocates nothing. Declaration-bound nominals and internal Function values follow 17.53/17.55. Cleanup, foreign receiving and complete mandatory safety qualification remain original P11 responsibilities.

### 17.53 Declaration-bound structs, active enums and private field paths

After sole complete Lowered and entire reachable closure admission, CTFE executes closed ordinary structs/enums. Iterative type-family admission examines all fields and rejects cycles and unadmitted native types; internal Class identities and actual graph receiving follow17.60. Lexical declaration-owner admission follows 17.54 and replaces neither body/effect admission nor permission checks; it denotes no class instance. STRUCT_NEW/GET and ENUM_NEW/TAG/GET use sole Value construction, receiving and owned slots. Ordinary methods and generic specialization retain existing Source/Checker and closure admission. Enums observe only the actual active variant, never inactive payloads.

FIELD_PLACE and INDEX_PLACE may compose only beneath an authentic private Cell in this compiler Domain. STRUCT_SET and ordinary field/Array writes and pushes use the same Value path implementation. Before observation and complete receiving, work prepays the original cumulative ledger, including possibly copied struct field vectors and Array ancestor capacities. Paths, explicit traversal stacks and simultaneous receiving scratch share remaining frame. Observation owners drop before common mutation, preserving normal COW and single publication. Type shapes provide costs, never another Value representation or authority proof.

Owned export recursively counts active target scalars and String bytes, Array elements, Nullable tags and the actual enum storage tag bytes. Empty structs use zero; single-variant empty enums may use zero, while an empty branch of a multi-variant enum still counts its actual tag. Padding, capacity, ownership headers and pointers do not count. An owned result must not first query an inapplicable standalone nominal storage layout and then accept pointer-sized output. Sole TypeArena storage and logical traversal determine export under the output ceiling in17.61.

Source independently rebuilds ordinary STRUCT_NEW/ENUM_NEW recipes from the same immutable input graph. Cross-pool receiving checks complete declaration order/identity, field permissions/names, variant ranges, native fingerprints and closed field types, never local type IDs alone. Metadata and byte comparisons prepay the original ledger; final complete Checker/query retain permission and publication authority. External nominal/Class arguments remain unadmitted; internal Class execution follows17.60. Struct dynamic children and deeper Array receiving that lack bounded observation fail closed without unpaid preliminary scans. External private-owned materialization authority and Unit-field Source prerequisites still need complete qualification; successful internal methods do not establish that coverage.

Physical OOM and work/step/frame/output refusal preserve empty output and borrowed inputs, release every temporary/frame owner and retain spent charges. Actual struct/enum results survive Source, Artifact and ledger caller death, and final drop allocates nothing. Scoped development evidence replaces neither function-value/cleanup, foreign receiving, P12 nor original shared/provider/mandatory safety gates; the complete P11 objective remains open.

### 17.54 Authentic lexical declaration access for compiler helpers

A comptime helper inside an ordinary member inherits the actual lexical nominal owner by the same rule as an ordinary nested function and uses existing MEMBER_HELPER identity. It captures no runtime parameters/local state, grants callers no access to another declaration, and derives no owner from a helper name or result type. Nested comptime inherits the actual enclosing helper's declaration context; comptime depending on open types remains explicitly refused under17.71.

After Checked specialization and complete Lowered receiving, helper lookup matches module, unique name, zero parameters, closed result type, actual nominal owner and member kind, rejecting changed cleanup identity. It must not assume all helpers are ownerless top-level functions. Observation and comparison prepay the original cumulative work; mismatch preserves existing results and releases temporary owners.

A declaration owner is neither a class value nor an effect grant. Pure ordinary class static functions may compute after complete closure admission. Internal temporary Class identities and operations require17.60; Class identity export and I/O/native/external state remain unadmitted. Private field construction/calls remain legal only under the actual declaration owner, including independent Source replay through the ordinary Checker. Receiving a private owned value grants no external private construction access. Complete materialization of such results remains part of the original objective; missing mechanisms must fail closed without reflection/memory-write or runtime fallback bypasses.

### 17.55 Authentic internal Function values and bounded indirect calls

After complete Lowered, identity, target and profile reverification on each request, CTFE admits actual direct CALL and every FUNCTION_REF target as one current reachable closure. An unexecuted callback target cannot hide I/O or other unadmitted operations. FUNCTION_REF, FUNCTION_WEAKEN and CALL_INDIRECT use existing Value Function construction, immutable capture vectors, owned slots and the same bounded activation machine. Ordinary returned functions, higher-order parameters, PHI, internal Tuple/Nullable holders and existing Array map/filter/reduce recipes may compose admitted operations. No Instance, native, host function body or AST interpreter executes.

Each authentic Function owns a private lease registered under this execution's original resource owner. Receiving first matches the owner in the live registry, then checks the original Artifact, actual producer instruction/type, originating FUNCTION_REF entry/captures and current reachable set; it never dereferences arbitrary binding.owner first. Weakening must pass the existing callable weakening rule. A new lease independently retains numeric origin facts rather than borrowing a parent lease. Common Value owns captures; final release only unlinks and frees original resources without allocating. External Function arguments reject before payload access or their admission callback. Functions and results containing Functions cannot be exported or replayed as Source constants.

By-value captures preserve common Value ownership. Mutable captures require freshly derived authentic Cell provenance with OWNED_CAPTURE role, the current compiler Domain, no borrow, no projection and no module storage. Function captures still reject scoped/ref and cleanup roles; internal parameters and static cleanup separately follow 17.56. Before private Cell/path writes, iterative observation of authentic Function captures and Cell snapshots refuses a back-edge to the destination Cell, preserving its prior value. Acyclic sharing and replacement remain legal. This check creates no second Value representation and reads no private object headers. Internal dynamic structs receive under17.66; internal Array<Function> receives actual captures under17.64.

Type/signature and registry scans, capture vectors, Cell element shapes, complete getter/copy spans and final common Value receiving prepay original cumulative work. Explicit observation stacks and simultaneous receiving scratch consume the original remaining frame quota. All calls share original steps, depth and frame: steps65536, depth128, frame65536, the output ceiling in17.61 and work128M/allocated64MiB/live8MiB remain. OOM, exhaustion, illegal closure or cyclic writes preserve empty output and borrowed values, release every activation/capture/lease and never refund or reset cumulative charges. Internal Function admission grants no external authority. Static cleanup/ref calls follow 17.56; P12 and complete shared/provider/safety qualification remain independently required.

### 17.56 Static cleanup frontiers and authentic compiler Cell loans

After complete Lowered, identity, target and profile reverification, direct CALL, every FUNCTION_REF and CLEANUP_REGISTER target form the current admitted closure. An unexecuted cleanup target cannot hide I/O. CLEANUP_REGISTER activates an existing immutable registration; CLEANUP_LEAVE follows its actual frontier ancestry and calls authentic cleanup functions in LIFO order. A registration retires only after that child returns normally. Nested cleanup, scope exits and loop continue/break follow the same rule. All control-flow edges and parallel PHI still use the common scalar edge kernel, without another expression or Value interpreter.

When RETURN meets an active frontier, common Value first retains the actual return snapshot, then exits toward frontier0. Cleanup mutation of a private Cell cannot retroactively change that captured result. Existing owned slots, COW and Value copy/drop determine lifetimes. Final export retains original target logical sizes; temporary return snapshots must also drop on failure or frame release. Compiler-job abortion by budget or physical OOM publishes no partial result and releases every frame, snapshot, lease and loan through allocation-free terminal paths without refunding spent charges.

Fresh authentic provenance still distinguishes internal Cell parameters: Function captures require OWNED_CAPTURE; ordinary ref calls require SCOPED_REF; cleanup parameters require LEXICAL_CLEANUP, their actual cleanup_owner and an exiting immediate parent frame. Callable ref mode describes storage rather than granting loan authority. Actual Cells must belong to the current compiler Domain, with no module storage. Scoped projections follow 17.57; owned captures still reject projections. External Cell parameters still reject before payload receiving; a cleanup declaration cannot be selected as an independent external CTFE entry.

Each actual compiler activation supplies private identity, stable frame and a finite per-request epoch to the existing CellAuthority. Loan records reserve space for all Cell parameters before entry and count toward original live frame bytes. Existing Cell loan prepare/commit/abort/release own the sole loan semantics. Only immediate live parent authority can reborrow. All arguments prepare successfully and publication work must be payable before commit. Failure aborts the prepared prefix in reverse order; normal or failed pop releases committed loans in reverse order, restoring the exact parent. Cell access and synchronous Array/field paths use existing authorized Value operations. Type IDs, retained references and root flags cannot bypass authority, and a scoped Cell cannot become an owned capture while borrowed.

Parameter types, element shapes, alias checks, frontier lookup/transitions and variable receiving prepay original cumulative work. Terminal loan release work is prepaid; scratch retains the original remaining frame limit. All cleanup/ref calls share original steps/depth/frame and work128M/allocated64MiB/live8MiB/the output ceiling in17.61. Missing declarations still reject explicitly; entry guards cannot dereference an absent table first. Scoped projections follow 17.57. Error cleanup follows17.58 and panic handlers/cleanup follow17.59. Bounded foreign receiving and other unadmitted families still fail closed. Internal ref/cleanup grants no P12, shared/provider or complete safety qualification.

### 17.57 Bounded scoped projections and authentic loans on current roots

After complete Lowered and entire direct/FUNCTION_REF/cleanup closure admission, CELL_PROJECT uses the existing Value factory to construct an authentic descriptor from INDEX_PLACE/FIELD_PLACE chains on private Cells in the current compiler Domain. The descriptor owns evaluated selectors and canonical storage, never an interior address or leaf snapshot. Receiver and all arguments evaluate before authentic loan_prepare_path rechecks the current root, complete path and parent scope. All preparations and publication work must succeed before commit. Existing authorized path read/write/push provide access; an empty suffix denotes the current loan scope itself. Reprojection appends selectors and only authentic parent authority can reborrow. Existing provenance roles, alias refusal, exact parent restoration and static cleanup rules remain; no external Cell, module/object root or owned-capture authority is granted.

Only a closure actually containing CELL_PROJECT scans reachable Cell creation sites for Array/struct element shapes. Metadata operations prepay128 times the maximum shape on the original ledger. Before the first projected loan prepares, parent authority can still legally read the complete canonical root. Its actual bounded receiving prepayment and type shape become costs in that loan record; the temporary root snapshot drops before loan preparation. Descendant reborrows inherit costs only from their current parent's loan. Numeric bounds grant no root access or wider scope; authentic Value loans independently revalidate authority. Currently admitted dynamic roots are Arrays with statically bounded element receiving spans, whose length cannot change through a proper descendant loan. Other admitted roots have static receiving spans. Deeper variable families lacking complete bounded observation remain refused; private headers are never probed without payment.

Each projected access prepays root receiving work times4*(root shape+1), covering common path prefixes, suffixes and complete receiving. Before mutation, authentic Domain live statistics supply an additional live_bytes*root shape*32 reserve for possible ancestor COW and retention on one acyclic path. Array leaf growth separately pays actual capacity and element storage. All products check overflow and unpayable reserves return BUDGET before Value access or mutation. Cumulative charges never refund or reset. Observation snapshots drop before mutation, preserving existing COW copies. An owned mutated result can outlive Source/Artifact/ledger callers and its final drop allocates nothing.

Temporary selectors, common receiving scratch and all simultaneous activations share the original frame limit. After allocating a child, argument receiving and loan preparation receive only the balance after subtracting that child's bytes. Common Value scratch exhaustion may retain its existing LIMIT-to-BUDGET mapping; explicit frame checks return FRAME_LIMIT. Both preserve empty output and release every prepared prefix, without widening limits or reporting success. Original steps/depth/output,128M/64MiB/8MiB and65536 frame remain unchanged. This family changes no public Value/Call/Instance/SourceContext layout or schema/opcode. Error cleanup follows17.58 and panic handlers/cleanup follow17.59. Ordinary Source ref lambdas follow17.65. Foreign/deep-variable receiving, P12 and complete shared/provider/safety qualification remain independent responsibilities.

### 17.58 Internal Error values, explicit continuations and bounded cleanup

After complete Lowered/identity/target/profile reverification on each request, CTFE includes INVOKE targets in the actual closure alongside direct CALL, FUNCTION_REF and cleanup targets. INVOKE_INDIRECT still calls only a target validated through this execution's authentic Function lease. Unexecuted error branches or cleanup cannot hide I/O, suspension or other unadmitted operations. ERROR_ERASE/IS/NARROW use the common Value's authentic enum views, exact declaration identity and existing permissions, without another Error wrapper, Value representation or interpreter. Within admitted families, Error may occur in internal parameters/returns, Cells, owned locals, PHI and Tuple/Nullable/enum holders. External Error arguments and Error-bearing constant exports remain refused; erasure grants no additional type, declaration or execution authority.

Complete shapes of actual reachable enum factories join the Cell root shapes required for projections to determine a128-times shallow metadata prepayment bound. Opaque Error pays this original-ledger cost before public error_borrow reveals its concrete enum view. Complete bounded receiving separately pays actual active fields, String/Array spans, Function captures and Cells. Tuple getters and Nullable unwrapping returning Error also prepay opaque metadata. Internal Error marks variable receiving rather than bypassing other family restrictions. Internal Array<Error> receives actual active values under17.64; internal dynamic structs receive under17.66; deeper variable families lacking bounded observation remain refused. Before private Cell writes, existing observation still follows Function/Cell graphs inside Error and rejects a back-edge to the destination Cell. Acyclic holders and replacement remain legal; Error cannot hide a cycle.

Successful INVOKE follows its actual normal edge to the dedicated INVOKE_RESULT or INVOKE_DISCARD; a Unit continuation fabricates no value slot. A language error first retains its authentic concrete enum snapshot and runs that frame's frontier cleanup in LIFO order. A registration retires only after its cleanup child returns normally. Propagation through ordinary CALL ends the child, releases its loans in reverse order and restores authentic parent authority before transferring the retained error to that parent's exit. INVOKE receiving instead takes its dedicated INVOKE_ERROR edge and retains the common Error view. The shared scalar edge still selects actual predecessors and parallel PHI; markers must bind the actual callsite. Local CLEANUP_ERROR retains its evaluated error snapshot while leaving the selected scope, then follows the original error continuation. Cleanup mutation of a Cell cannot retroactively change thrown String/Array values.

Cleanup bodies may contain fully handled try/catch and calls, while their definitions still satisfy authentic Source/Checker restrictions on escaping throw and suspension. NO_THROW and root flags do not prove determinism. Compiler budget/OOM failures never enter language catch: they preserve empty output and release all frames, pending errors, return snapshots, leases and loans on allocation-free terminal paths without refunds. An uncaught language error returns compiler-only UNCAUGHT_ERROR after applicable cleanup completes, and Source reports a compile error at the original comptime site. Infinite cleanup remains bounded by original step/work/frame/depth limits and cannot prematurely publish an uncaught error.

Metadata, receiving, retention, continuation and cleanup transitions share original cumulative128M work/64MiB allocated/8MiB live. Steps65536, depth128, frame65536 and the output ceiling in17.61 remain; error slots and simultaneous child/receiving scratch count toward the same frame. Error grants no external snapshots, Error constant exports or host execution. Panic handlers/cleanup follow17.59. Ordinary Source ref lambdas follow17.65. External private materialization/Unit prerequisites, bounded foreign/deep-variable receiving, P12 and complete shared/provider/formal safety qualification remain independent responsibilities. This family changes no public Value/Call/Instance/SourceContext layout, schema or opcode.

### 17.59 Bounded panic handlers, authentic PanicInfo and cleanup propagation

A fully admitted Lowered closure may contain protected blocks, PANIC_CATCH/CODE/MESSAGE, ASSERT_CONDITION and MATCH_FAIL. All handlers, cleanup and Function targets still undergo complete admission on each request; unexecuted branches cannot hide I/O or suspension. Divide/remainder zero, numeric range, null unwrap, Array/projected-path bounds, assertion and incomplete match use existing common numeric/Value panic semantics. Only language faults enter this channel. Original ledger exhaustion, OOM, step/depth/frame/output limits, invalid artifacts and authority refusal never become catchable panic; assertPanics cannot consume these failures as success.

Each compiler activation independently owns its pending panic payload and counts that carrier toward the original frame limit. Pending returns, Error and panic retain their own actual ownership. A bounds primitive's code/index/length are captured at the actual failure, without reevaluating an index or querying a length changed by cleanup. Assertions retain the evaluated String snapshot with exact bytes/length, including embedded NUL; later Cell writes cannot retroactively change the message. PanicInfo uses the common immutable Value factory. CODE/MESSAGE use public getters and the sole canonical message formatter, without private object headers, another Value representation or host exception objects. Fixed metadata/work and formatting scratch prepay the original ledger/frame. Internal PanicInfo contributes32 work units to composite receiving shape; that cost bound proves no external authority.

A same-frame fault selects the handler of its actual faulting instruction's block, runs crossed frontier cleanup in LIFO order, then enters the dedicated PANIC_CATCH marker without fabricating an ordinary CFG predecessor. Cross-frame propagation completes child cleanup, releases authentic loans, restores immediate parent authority and remaining frame, then consults the protected block at the original actual callsite. An INVOKE Error edge cannot consume panic, and a panic handler does not catch enum Error. Ordinary success, Error and panic retain distinct continuations. Nested handlers and a panic raised inside a handler use their current protection relationship rather than reusing an old landing.

Cleanup may fully handle its own panic while an outer return/Error/panic is pending. Per-frame payloads prevent inner handling from replacing the outer message being unwound. If panic escapes cleanup, CTFE releases every owned value and loan on allocation-free terminal paths and returns compiler-only CLEANUP_PANIC, reported at the original comptime site. It never invokes a runtime fatal/process-abort interface or delivers that escaping panic to an outer language handler. This compiler boundary does not change the runtime fatal rule for escaping cleanup panic. Ordinary uncaught panic reports its corresponding compiler failure after applicable cleanup; infinite cleanup hits the original step/work limit before uncaught publication.

Authentic PanicInfo may occur in internal parameters/returns, Cells, PHI, Tuples, Nullable, Arrays, structs/enums and Function captures within admitted families, using common ownership/receiving. It is not Sendable. Authentic external PanicInfo arguments and PanicInfo-bearing constant exports remain refused. Ordinary independent Source recipes receive only admitted exportable results and do not replay PanicInfo. Original128M work/64MiB allocated/8MiB live, steps65536, depth128, frame65536 and the output ceiling in17.61 remain. Failure preserves empty output, never refunds/resets charges, and final owned release allocates nothing. Ordinary Source ref lambdas follow17.65. External private materialization/Unit prerequisites, bounded foreign/deep-variable receiving, P12 and complete shared/provider/formal safety qualification remain independent. This family only adds compiler-only failure and private execution state; public Value/Call/Instance/SourceContext layouts, schema and opcodes remain unchanged.

### 17.60 Private temporary Class identities and bounded actual field graphs

After complete Lowered/identity/target/profile and entire reachable closure admission on each request, CLASS_NEW/GET/SET use existing Class Value factories and get/set, retaining authentic Checked declaration, construction and field permissions. Only reachable factories in this compiler Domain create objects; no Instance, host callback or second Value representation executes. Internal Class may flow through ordinary parameters/returns, owned locals, Cells, PHI, Tuple, Nullable, active enum/Error and Function captures within each family's restrictions. Authentic external Class arguments and Class-bearing constant exports reject; identity handles are not constant bytes.

Type costs count fixed Class header validation as32 units without recursively guessing a possibly recursive declaration graph. Actual receiving visits authentic fields through an explicit owning stack on the original ledger. It uses only shallow public class_get after prepaying root/field metadata, actual Array receiving spans and simultaneous scratch. It reads no private object headers and performs no unpaid whole-receiver scan. Before each write, observation visits the complete current receiver and incoming graph, rejecting a backedge to the actual destination Class. Handle equality only rejects backedges; Value APIs still authenticate actual Domain/arena, storage and loans. Acyclic sharing, alias-visible field changes and replacement retain ordinary identity semantics; a thrown Class identity is not an immutable snapshot of its fields.

OBJECT_PLACE denotes the complete Class root; FIELD_PLACE adds the field selector. Paths with evaluated selectors prepay receiving and possible ancestor copies, then prepare/commit a short whole-object loan under real frame authority and use common authorized path operations. Every terminal releases the loan without allocation. Paths retain no interior address. A path crossing another Class identity beyond its first root currently rejects; a legal route must instead start at the actual child object. Ref projections still use the sole Cell projection factory and authentic parent/child loans. Initial projection loans on Class roots require all fields to be exportable data types or prove absence of active descendant authority through immutable wrappers under17.63, rejecting other mutable identities that a narrow loan cannot observe. Scalar/String and supported pure Array chains allow borrowing, reborrowing and cleanup writes. Dynamic data leaf growth, replacement and parent receiving bounds follow17.62; Class roots with active descendant identities remain refused.

Field getters return real owners. A returned String snapshot survives subsequent Class field replacement and Source/Artifact/ledger caller death. Ordinary returns, Error and panic retain LIFO cleanup, authentic parent loan restoration and resource-failure rules from17.56–17.59. Complete physical FI includes every observed allocation point in construction, field graph receiving, projection/cleanup, owning String and cycle refusal, with retry on the same original owner and empty output/live restoration. Traversal stacks, loans, paths and common scratch share the original frame. Retrying work exhaustion cannot reset charges.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth remain unchanged; maximum logical output follows17.61. This family changes no Value/Call/Instance/SourceContext ABI, schema or opcode. Internal Array<Class> executes under17.64; internal dynamic structs receive under17.66; foreign/deep-variable receiving lacking bounded observation, external private Source materialization, complete P12 successor consumption and shared/provider/formal safety qualifications retain independent open work. Private Class qualification establishes neither complete P11 nor a production release.

### 17.61 Versioned8MiB logical output policy with original budgets

The compiler-private output policy version is2 and XR_XIR_CTFE_MAX_OUTPUT_BYTES is8388608 bytes (8MiB). Leaf execution, finite calls and independent Source receiving share this ceiling and the sole existing evaluator. No old-ceiling switch, second entry, chunking or truncation remains. Callers may still request smaller logical limits such as0,7 or8; an actual result exceeding that request returns OUTPUT_LIMIT. Requests above8388608 return BAD_ARGUMENT before evaluation or ledger consumption, preserving canonical empty output. A request equal to the hard ceiling is valid but does not promise that other original limits can materialize a result of that size.

Logical size still follows authentic active target values: target scalar storage widths, complete String UTF-8 bytes, ordered Tuple fields, actual active Nullable/enum tags and payloads, and each active Array element; Unit contributes zero. Pointers, host carriers, alignment padding, capacity, object headers and inactive fields do not count. The ten-element Fibonacci Array<i8> [0,1,1,2,3,5,8,13,21,34] occupies10 logical bytes and the (i64,i64) pair (21,21) occupies16. Explicit8-byte requests still reject both; exact10/16 requests succeed and9/15 reject. Nullable<i64>, (i64,bool) and a two-variant enum with one active i64 payload occupy9 logical bytes despite storage alignment. Existing9-byte Strings and11-byte boolean joins receive their complete values under the new policy.

The same original compiler ledger retains128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame and128 depth. A larger logical ceiling increases, clones, resets or refunds none of these quotas. Output traversal, receiving, independent ordinary Source recipes, complete Checker/query and every failed prefix still pay the original owner; temporary stacks and common scratch share remaining frame. Work/heap/frame may exhaust before the logical ceiling, preserving the corresponding original refusal without inventing success or OUTPUT_LIMIT. Resource failures never enter language catch and same-owner retries retain cumulative consumption.

Results retain authentic TypeArena, Domain and nested field ownership. Complete vectors survive Source/Artifact/ledger caller death and final drop allocates nothing while restoring live bytes. Source independently rebuilds complete ordinary Array/Tuple/String recipes from the same immutable graph, preserving actual capacity, types and byte lengths; no CTFE pointer enters Checker storage. Version2 grants no Class/Function/Error/PanicInfo identity exports, foreign cross-arena receiving, private construction permission or new effects. Complete closure, target/profile/Checked digest and existing admission still reverify. Value/Call/Instance ABI, schema and opcodes remain unchanged.

Policy version2 and its hard ceiling belong to compiler artifact and future persistent CTFE cache identity; a public signature or Checked function digest alone is insufficient. Any persistent result key must also bind complete private dependencies/admission/compiler and XIR identities, target profile, authority, every requested limit and original budget policy. Success at a larger budget cannot become a free smaller-budget hit and old policy results cannot override current refusals. The current evaluator and Source path have no persistent result cache: each request fully verifies, executes and pays; internal type-cost caches live only within one execution. This policy identifier claims no implemented cache system. Local Windows evidence establishes neither complete P11, full provider/sanitizer qualification nor production release.

### 17.62 Dynamic loan receiving costs on data-only Class roots

On authentic Class roots, sole Cell projections and original frame authority from17.60, scoped ref may borrow admitted dynamic data leaves, including Arrays of static Tuples/Nullable/enums and whole replacement of Nullable/enums containing such Arrays. Every Class root field must pass the external data-only type family or the actual absence check from17.63. Class/Function/Cell/Error/PanicInfo fields and deeper dynamic Arrays/structs lacking bounded receiving gain no admission. COW data copies cannot change this root's variable receiving span outside the narrow loan; other Class identities remain separate authority boundaries.

A loan record holds only root type shape and a conservative receiving-work bound, never a root Value, interior address or new access proof. Initial admission pays on the actual complete root; reborrowing inherits the authentic immediate parent loan's bound and variable flag. Before projected CELL_WRITE/path writes/Array push call common Value mutation, the original ledger admits the complete input and observes the work actually paid by that input admission. Adding a static composite Array element needs at most shape*32 receiving work while its own admission pays shape*16. Whole replacement pays the complete new variable subtree and original root shape covers enclosing fixed metadata. Four times input admission work therefore bounds either increase; primitive Array receiving has no length-dependent element span. Multiplication/addition overflow rejects BUDGET.

Before writing, a paid scan follows actual activation parents and all live loans, prepaying frame/record/owner comparison and monotonically increasing bounds only for the same authentic canonical owner. Current and all parent loans update together, so reading, writing or reborrowing after child exit cannot restore an old bound. The enlarged root receiving span is then paid before the sole authorized Value write. This number determines later charges only, granting neither access nor additional budget. Failed writes may retain a conservative overestimate; neither charges nor bounds decrease. Original COW ancestor copying, incoming admission and common Domain billing remain independently charged. Resource failures never enter language catch.

Ordinary returns, LIFO cleanup, caught Error/panic and reborrowing retain authentic parent loan restoration from17.56–17.59. Class aliases observe field mutation while previously obtained Array/String data snapshots retain COW/owning semantics. Owned results survive Source/Artifact/ledger caller death and final drop allocates nothing. Complete FI fails every actual physical allocation point and retries on the same original finite job owner. Different fault scenarios may use independent jobs; they do not cumulatively consume a single matrix-wide exhausted ledger or partition individual evaluations.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2 output from17.61 remain. New metadata traversal, authentic input receiving and common scratch still pay original resources. No Value/Call/Instance/SourceContext layout, schema, opcode or alternative evaluator is added. Foreign receiving, paths across a second Class, roots with active descendant identities, unadmitted deeper dynamic data and complete shared/provider/formal safety retain independent original responsibilities.

### 17.63 Class field loans without active descendant authority

An identity-bearing field declaration does not imply a live descendant identity. Only when the external data-only type check returns NOT_SUPPORTED does an initial projection prepay a real Class getter and reuse the sole receiving graph traversal to inspect actual active Tuple, Nullable and enum fields. None or an empty variant proves absence in that branch; nested wrappers inspect actual children. Statically data-only subtrees retain ordinary complete admission, and dynamic data subtrees retain receiving and copy charges. Active Class, Cell, Function, Error, PanicInfo and structs without bounded receiving gain no admission. Arrays additionally prove actual absence under17.64. OOM, budget and other failures propagate immediately instead of becoming a type-unsupported fallback.

The borrowed leaf itself must be exportable data, preventing the loan from replacing an absent branch with an identity. The authentic whole-root loan blocks aliases from rebinding sibling fields while a narrow loan is active. Absence proves no access authority and creates no Value sentinel or second loan protocol. Reborrowing, cleanup, dynamic leaf growth and parent bound propagation retain the sole implementation from17.56–17.62. Traversal stacks and simultaneous delegated receiving scratch share the original frame allowance. All allocation and access pay the same original finite owner; other budgets remain unchanged.

### 17.64 Authentic receiving for internal Arrays with dynamic elements

The sole CTFE path internally executes Array<Class>, Array<Function>, Array<Error> and combinations through admitted Tuples, Nullable, enums or nested Arrays. A type shape prepays fixed headers and inline representation only, never a variable graph. The original explicit owning stack authenticates the current Array and observes its length, prepays every element's static copying/validation span, then follows each actual dynamic element through existing Class fields, Function captures, Cells and active Error values. Each delegated observation prepays complete shallow receiver and element validation. Outer traversal storage and materialization scratch share the original frame allowance; length, multiplication and stack-growth overflow refuse. Internal dynamic structs receive under17.66.

The common Value operation xr_xir_array_observe synchronously observes one element of an already validated Array on its exact arena/Domain. Its caller must prepay the selected type's complete shallow validation and inline materialization span on the same original work owner. The operation pays fixed header observation before using the original storage_unpack to return an owned snapshot without scanning unrelated descendants. It grants no call, member or loan authority; ordinary complete receiving still checks independently. xr_xir_array_get retains its complete receiver admission. This internal observation uses the original Value representation and provides neither foreign deep receiving, a second representation nor a trusted-origin flag.

Array creation/repeated fill and SET/PUSH/whole replacement admit actual incoming graphs before common factories or authorized writes. Writes to a canonical Cell follow original Cell backedge checks, rejecting a Function or wrapper capturing the destination. Class-root paths retain destination-Class backedge checks. Acyclic sharing remains legal, Array copies retain COW, Class elements retain identity aliases, and owned String returns preserve their original snapshot after cleanup replaces an element. Failure publishes no partial result and preserves prior values without refunding charges. Complete FI must fail every actual physical allocation point and retry on the same finite job owner.

Data loans on Class roots may also prove actual absence through Array wrappers: an empty Array or children without active identities may pass, while active Class/Function/Cell/Error/PanicInfo still refuse. The leaf must remain externally exportable data and an authentic whole-root loan prevents sibling rebinding during a narrow loan. This permits neither identity leaves nor paths across a second Class. External Array parameters and constant exports containing Class/Function/Error/PanicInfo remain refused.

Proper descendant projections on data Cell roots still require the root type to pass external data-only admission. Executing identity elements inside an Array does not prove that descendant identities cannot grow through another alias during a narrow loan. Their cached root receiving bound remains incomplete, so initial loan preparation rejects before acquiring a whole-root snapshot. Whole-root ref on a direct canonical Array Cell does not use that descendant-projection cache and remains executable. Complete identity-root projections retain separate unfinished budget and authority obligations.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output remain. Type/actual graph traversal, materialization and independent Source replay pay the original owner. Public Value/Call/Instance/SourceContext layouts, schema and opcodes remain unchanged, with no alternative evaluator. Scoped positives and FI on a fixed commit establish neither complete P11, every type combination nor provider/formal safety qualification.

### 17.65 Ordinary ref closures and authentic capture prefixes

Ordinary function expressions, arrow closures and local nested functions may declare ref parameters. A complete callable context may supply ref mode when the parameter omits its mode. Annotated modes, types and arity must match that context. Other parameter modes, defaults, patterns and rest parameters gain no admission. Calls still require a real mutable place and an explicit ref argument; ordinary values and immutable bindings cannot impersonate a loan.

The closure body's physical parameter row contains authentic captures followed by the callable suffix. A REF suffix stores Cell<element>. The common verifier, Cell provenance derivation, effects edges and Instance locate the same actual formal at capture_count+p. Owned Cell captures retain OWNED_CAPTURE origins and REF suffixes retain SCOPED_REF origins; a signature grants neither capture ownership nor access authority. Saving a scoped borrow into an owned closure remains refused, as do mismatched prefixes, suffixes or actual captures.

Source queries expose each parameter's logical element type, mutable binding and authentic range; callable query parameters also expose element types. Only an actual ref token produces a REF marker; contextual inference invents no token. Queries, complete Checked artifacts and packet receiving independently own their required facts after caller text and parser/session death. Specialization, Lowered and Program/Instance retain complete common verification rather than borrowing Source addresses.

CTFE reuses the sole Lowered execution and existing Function/Cell/loan protocol for direct and returned ref closures, reborrowing, Array and projection places, cleanup and admitted panic combinations. Capturing the same mutable Cell also passed as a ref argument still undergoes real exclusive-loan checks; a valid signature cannot erase an authority conflict. Owned returns retain evaluated snapshots and independent Source replay, without a second evaluator, host Instance execution or saved CTFE pointers.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output remain. Failure preserves empty output and original-owner cumulative charges. Complete physical FI, same-owner retry, exact/minus-one, final-owner release and formal safety qualification require their own measured evidence. This family changes no public Value/Call/Instance/SourceContext layout, schema or opcode and grants no foreign/deep-variable receiving, identity-root projections, private Source materialization or complete P11 qualification.

### 17.66 Authentic field receiving for internal dynamic structs

The sole CTFE path internally executes structs containing Class, Function, Error and admitted Arrays, Tuples, Nullable, enums or nested structs. A type shape describes fixed shallow spans only; actual fields, active branches, Function captures and Cells still determine dynamic graph observation. Structs no longer use an enum borrow view. The common Checker retains complete field types, nominal identities and construction/member permissions; observation grants neither private construction nor field access.

The common Value operation xr_xir_struct_observe observes one field of an already validated struct on its exact arena/Domain. Its caller prepays complete shallow receiver and selected-field validation on the same original work owner. The operation additionally pays fixed header observation and returns an authentic owned snapshot without admitting unrelated descendants. Ordinary struct_get retains complete receiver admission. The CTFE receiving stack pays actual type/field work before observation, and outer traversal storage and simultaneous scratch share the original frame allowance. There is no alternate representation or trusted-origin flag.

Construction, whole replacement and authorized writes first admit actual incoming graphs. A struct cannot hide a back-edge to the destination Cell or Class; acyclic replacement remains legal. Struct copies retain value semantics and COW while their Class children retain identity aliases. Returned String snapshots survive cleanup replacing the original struct, and final release allocates nothing. Authentic whole-root Class loans may prove actual absence of descendant authority through struct fields; active identities still refuse and borrowed leaves must be exportable data. Proper descendant projections on identity-bearing data Cell roots retain independent unfinished budget/authority obligations and remain refused; whole ref on a direct canonical Cell has separate admission.

External identity-bearing struct arguments or constant exports, foreign/deep-variable receiving without bounded observation, and legal declaration owners/function inventory for private Source materialization gain no admission. Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output remain. Failure preserves empty output, original-owner charges and every prepared prefix. No public layout, ABI, schema, opcode or alternate evaluator changes. Complete FI, same-owner retry, resources/lifetimes and shared/provider/formal safety still require their own measured qualification; scoped positives cannot substitute for them.

### 17.67 Private fixed-data materialization and exact call edges

Independent Source receiving permits an already evaluated closed struct/enum constant to contain private fields without granting the receiver field access. Source creates private zero-argument MATERIALIZER functions beneath current real nominal declarations. Each rebuilds only its fixed constant: its result and instruction types contain admitted closed data, and its single-block body permits literals, data construction, local Array capacity reconstruction and direct calls to other bound materializers. User computation calls, external inputs, identities, function references, default/implementation bindings and materializer call cycles are forbidden.

The owned construction catalogue records actual caller, instruction, function and nominal coordinates, strictly ordered by caller/instruction. Complete ordinary checking revalidates the entire function inventory, every actual use, declaration ancestry, data types, call graph and ordinary module imports. Only a direct CALL matching its exact catalogue edge may call an unexported materializer. Neither a MATERIALIZER role nor a result type grants authority. Direct CTFE/VM entry and public Instance calls cannot select a materializer; registered internal calls from ordinary functions remain executable.

Source finishes its ordinary function inventory before iteratively generating materializers at the tail, preserving ordinary function and comptime occurrence identities across both constructions. Generated parent and scope come from current real Source/Checked nominal declarations; a Checked declaration without an AST still needs its complete receiving inventory. Owning constant snapshots survive only synchronous construction; the final artifact contains ordinary literal recipes. Checked rereading, specialization and Lowered receiving independently own and revalidate the catalogue. Library import relocates exact edges through actual caller/callee/nominal mappings, never retaining old ordinals as authority.

When a closed generic nominal lacks derived field caches, ordinary Source type substitution derives them solely from current declaration fields and actual generic arguments. The evaluated ValueArena supplies neither Source fields nor authority. Substitution can grow the type pool, so receivers reacquire nodes by stable ID. Materializer data types retain the complete declared field denominator. Catalogue edge counts differ from function counts; exact module/body coordinates are revalidated rather than bounded by an already consumed remaining function quota.

Derived fields can introduce receiving type nodes, so later comptime occurrences compare expected types completely across both synchronously live real Source pools, never by cross-owner local type ID. Expected flags, actual syntax, module, declarations and function inventory remain independently checked. Pool borrows end with synchronous Source construction and never enter published artifacts or query snapshots.

Library comptime independently constructs an ordinary Program from the same immutable source graph, follows complete Built/Checked/specialization/Lowered transitions and uses the sole CTFE evaluator. A library template is never relabelled executable. Results match actual syntax occurrences, modules, declaration ancestry, expected contexts and complete cross-pool result types before independent Library Source reconstruction. Every temporary Program, catalogue, snapshot and failed prefix uses the original ledger without resetting budgets.

The materialization catalogue originated in Checked schema29/contract74. Section17.6 defines the shared current revisions: xr_xir_compile_construction_new_v4 alone receives XrXirConstructionSpec and a complete slot-facts view. Unversioned, v2 and v3 symbols retire without aliases, so old compiled objects fail to link instead of binding the changed signature. Old wire is also refused. Value/Call/Instance layouts and opcodes remain unchanged; private Source construction inventory gains materialization requests. Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output remain. Complete FI, same-owner retry, resources/lifetimes and shared/provider/formal safety require separate measured evidence. This mechanism grants neither foreign/identity-bearing exports nor complete P11 qualification.

### 17.68 Finite recursive data and original-owner observations

Ordinary Array, Tuple and Nullable descriptors refer only to earlier constructed pool entries; only independently verified nominal fields may close a recursive graph. Raw forward Array/Nullable self-cycles cannot impersonate a legal recursive nominal.

Closed CTFE data may contain recursive type descriptions through finite storage handles such as Array, including Node containing Array<Node>; this grants no cyclic object graph. The original-ledger iterative DFS charges every gray-backedge frame and refuses inline cycles without finite storage and pure Array cycles without a terminal admission query. An admitted metadata backedge does not skip remaining fields: Class, Function, Cell, Error and PanicInfo cannot become external constant fields through recursion. Type shapes describe shallow work and mark dynamic subgraphs; they bound neither recursive path depth nor complete actual-value receiving. Private materializer type reception uses the same finite-storage boundary, while its actual materializer call graph must remain acyclic.

Arrays of owning structs, structs containing dynamic Arrays and finite recursive data receive each actual active value independently. Source borrows a Value's authentic Domain only during synchronous observation: the caller keeps the Value live and prepays complete shallow header validation; the query charges64 work before checking the exact TypeArena and original compiler ledger. Failure preserves empty output. Success adds no reference, construction, member, call or loan authority; the borrowed Domain must never be dropped or retained. Array length/capacity and selected elements and selected struct fields use existing observations on the authentic arena/Domain. Every variable child pays its own original-owner work, without substituting a new Domain and invoking an unbounded whole-subgraph getter. Independent ordinary Source replay, complete Checked rereading, specialization verification and Lowered remain.

The immutable selector count of a real Cell projection is observed only on its exact arena/Domain. The query charges64 work first and preserves output on failure; the caller keeps the Cell live and prepays complete shallow canonical-root header work. Actual prefix plus current suffix pays together, and each loan retains a conservative selector span for its actual descriptor. Recursive metadata cannot pretend to bound static path depth. Before variable-data mutation, complete incoming admission's actual charges conservatively extend all live parent-loan reserves on the same canonical owner. Different loans may have different actual selector spans without refusing valid reborrows or sharing authority. Old COW snapshots and parent-loan restoration remain intact.

Every operation retains the original128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output. Complete physical FI covers the actual allocation denominator; failure and retry within each trial use the same original owner. Independently measured complete-operation requirements classify the already-charged remaining quota: sufficient quota requires full success with equal charges; insufficient quota requires BUDGET, empty output/live restoration and another same-owner refusal. No ledger copy, refund or raised quota forces a second success. Census, first/last points and exact/minus-one checks do not establish complete FI qualification.

This extension changes no public Value/Call/Instance/SourceContext layout, schema or opcode and introduces no evaluator, host execution or persistent cache. External closed-data parameters and foreign cross-arena receiving follow17.70; constant exports containing active identity fields remain refused; internal data-Cell descendant projections through identity subgraphs follow17.69. Complete resources, real provider and formal safety gates need evidence bound to their actual inputs; ordinary examples establish neither whole-package nor production qualification.

### 17.69 Bounded identity-alias receiving and actual frame occupancy

Descendant refs on internal Array/struct and Class roots may contain authentic Class, Function captures and private Cells. Initial complete receiving follows the existing owning traversal to observe actual mutable Class/Cell handles and records their occurrence multiplicities. Equality of already admitted carriers names an object without granting member, construction, call or loan permission. The table retains only authentic identity leases, never a whole-root Value snapshot, field address or hidden root access. Inactive Nullable/enum branches manufacture no identity, while ordinary declarations and every actually reachable function retain independent admission.

These actual-alias budget rules replace the initial active-descendant identity refusals in17.62–17.66; external closed-data parameters follow17.70, while external identity arguments, identity constant exports, module state and unknown calls remain refused. Initial complete-root receiving work and each descriptor's actual selector span remain separate. Before a common Value path revisits the complete root, its actual selector count prepays receiving; type-graph edge count cannot substitute for path count. Child loans share a stable original budget-owning record, while descriptors and live receiving charges remain independently checked.

Every Class, Cell or path mutation completely receives its incoming value and collects actual identities and multiplicities before common Value mutation. Its canonical Class/Cell identity is matched against recorded occurrences in all authentic live loans. That count times four times incoming admission's actual work monotonically extends the related receiving reserve. Newly nested identities join the original table with the same occurrence factor. Only that original owning record maintains the identity table; parent/child loans cannot register the same owning table twice. Every lookup, scan, copy, count and growth prepays original-ledger work. Arithmetic overflow or unpaid work refuses immediately; failure may leave a conservative reserve without refund or actual mutation.

Identity keys own real leases, preventing destruction and address reuse from treating a new object as a recorded alias. These leases do not change logical Array snapshots. Temporary incoming tables synchronously borrow inputs kept live by their callers and release immediately afterward. Old plus new table growth storage and simultaneous traversal scratch share the same remaining frame allowance. All live tables and activations accumulate together; normal return, Error, panic and every failed prepared prefix release through the original owner, with allocation-free final drop. Stable frame/loan addresses remain live with their original registration owner; no element pointer crosses growth of a dynamic vector.

Mutations retain original destination Cell/Class backedge checks, authentic prepare/commit/abort/release and complete Value receiving. Identity registration replaces no authority, closure, ownership or cycle check. Later alias growth after inserting a new Class, repeated Class fields, genuine captured Cells, nested reborrows, old COW snapshots and Error/panic cleanup combinations use the same rule. Complete steps/depth/frame/output boundaries, same-owner exhaustion, every physical fault point and last-owner lifetime require their own actual evidence.

The mechanism retains128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB output. Public Value/Call/Instance/SourceContext layouts, schema and opcodes remain unchanged. The sole Lowered evaluator, common numeric kernel and independent Source replay remain. Scoped reference success establishes no complete FI, provider, formal safety or whole-P11 qualification.

### 17.70 Independent bounded receiving of external closed-data arguments

The leaf/calls CTFE entries may receive closed pure-data arguments already owning authentic Values and immutable TypeArenas: scalars, String, Tuple, Nullable, Array and struct/enum. Top-level Unit remains no argument. Admission covers the entire declared family; an inactive branch cannot smuggle Class, Function, Cell, Error, PanicInfo, Task, Atomic or other identities/resources. Every reachable function, target, Checked identity and permission still undergoes complete verification. This section replaces earlier blanket external-composite refusals without admitting unsupported families.

The receiver first pays64 work on the original compiler ledger to inspect only the source carrier's authentic fixed header and synchronously borrow its actually retained TypeArena, without scanning unpaid fields. Complete closed-data type admission follows. Local type IDs and nominal ordinals have no shared meaning across pools: matching compares qualified module/name, kind, generic arguments, every field's name/permission flags/closed type, enum member names/ranges, and native identity/source fingerprint. A bounded temporary type-pair worklist allocates, scans and releases on this job's original ledger. Recursive references do not skip remaining declared fields, and type equality grants no construction or execution authority. The ordinary substitution matcher requires shared nominal declaration identities; that precondition cannot be transferred to arbitrary foreign pools.

Every actual active data node is copied into this invocation's genuine compiler Domain and target TypeArena. Strings copy complete UTF-8 bytes. Arrays receive children incrementally while preserving capacity; variable length cannot become a fixed-frame field vector. Nullable/enum copy only their active payload while retaining complete type admission, and Tuples preserve real Unit fields. Source Values remain live throughout synchronous receiving; borrowed metadata/field addresses never enter results. Authentic source reference counters and lifetime checks remain intact. Temporary retain work and inline snapshot allocation explicitly bill the current receiver's original ledger, leaving even an exhausted source ledger neither charged nor reset. The completed snapshot does not depend on the source Domain, Artifact or caller's ledger reference remaining alive.

All argument snapshots complete before execution enters the same Lowered evaluator. Type verification/expansion uses original compiler work/allocated/live quotas. Actual receiving stacks, fixed bookkeeping, temporary field vectors, simultaneous old/new growth and Value observation scratch share the original remaining frame allowance. Allocation, scans, copies, temporary retains and actual visits pay before work. Failure preserves empty output, original arguments and every releasable prefix without refunding cumulative work/allocated. Different nominal or closed-type identities return BAD_ARGUMENT; unadmitted identities return NOT_SUPPORTED. Existing budget/frame/step/output/OOM and Value-limit mappings remain, with no language catch or runtime fallback bypass.

This copies existing owned data; type descriptions confer no private member, construction, call or loan permission. Independent Source replay still requires17.67's genuine declaration owner and exact materializer edges. Closed thunks in generic source scopes follow17.71. Logical output counts only the final published result while receiving pays complete input memory/work. Original128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB output remain. Value/Call/Instance/SourceContext layouts, schema, opcodes and construction interface2 remain unchanged, without another evaluator, native execution or persistent result cache. Complete physical FI, same-owner retry, all boundaries/lifetimes, provider and formal safety still require actual fixed-input evidence; normal or first/last controls cannot substitute for them.

### 17.71 Closed comptime thunks in generic lexical scopes

A generic enclosing function or method no longer causes rejection by itself. An enclosing ordinary generic call and its type-argument table likewise do not prohibit comptime. The thunk remains an authentic ordinary zero-runtime-argument function, passing complete Built checking, ordinary specialization and verification, Lowered and the sole bounded CTFE, followed by complete replay under an independent Source owner. It may use only already closed types and call targets, such as fixed scalars, owned Tuple/Array results or explicitly closed ordinary generic calls inside a generic function.

Type names retain the actual enclosing lexical context, including a generic parameter shadowing a same-named global type. Clearing a type scope cannot reinterpret an open type as another declaration. Authentic nominal owner and MEMBER_HELPER rules remain. A thunk inherits no enclosing runtime parameter, local or this, and derives no additional access from type descriptions, helper names or closed results. The sealed actual instruction types and entire call type-argument table pay original-ledger work for individual closedness checks; open entries refuse before execution. The ordinary checker and complete reachable-closure admission still reverify independently.

This section covers context-independent closed thunks. Section17.78 receives Program expressions producing Array<T>, T? or different results for different closed T. One syntax site's single Value cannot represent multiple specialization results. Ordinary generics remain checked against constraints at definition; instantiation cannot reinterpret AST, execute host code or retain a runtime fallback. Future Library instances and complete qualification remain unfinished and cannot be claimed from these context-independent positive examples.

Every Source construction, closedness scan, CTFE and independent receiving shares the original compiler ledger. Failures refund neither work nor cumulative allocation and preserve output and releasable prefixes. Original128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth,policy2/8MiB output and error mappings remain. Common Value scratch LIMIT keeps its existing CTFE BUDGET mapping; direct frame refusal may report FRAME_LIMIT. Normal, budget-boundary and first/last controls substitute for neither complete allocation FI, provider, formal safety nor whole-package qualification. Public layouts, schema, opcodes and construction interface2 remain unchanged.

### 17.72 Closed instance results retaining genuine generic definitions

The compiler-internal closed-instance owner receives an authentic Checked artifact, function ordinal, explicit target and original finite CTFE limits. The function must carry ordinary-specialization INSTANCE evidence with its genuine original definition and complete nonempty type substitution, without runtime parameters. Nongeneric functions and functions needing runtime arguments cannot obtain instance results through this entry. Every factory independently writes and receives complete Checked bytes, then performs ordinary lowering and the sole CTFE on the same original compiler ledger. It accepts no caller-provided result, PASS hint or alternate budget owner, and caches no results.

The owner retains independently owned closed Checked and Lowered artifacts, the genuine original generic definition/substitution, and an owning Value. They may outlive the original Source, packet, input artifact and ledger caller. Before publishing a borrowed view, it completely verifies both current owned artifacts and writes current Checked bytes again, requiring exact byte correspondence with the Lowered artifact's actual source packet. Equal signatures or result types, another valid substitution, a digest or earlier verification success cannot replace current input correspondence. Observation identifies genuine origins without granting construction, member, private-call, loan or instruction-rewrite authority. Callers must keep the owner alive and exclude mutation throughout each borrow.

Preparation, copying, complete verification and observation prepay the same original ledger. Failure preserves empty outputs without refunding work or cumulative allocation; final destruction allocates nothing. Original work/allocated/live, steps/frame/depth/output ceilings, error mappings, Value/SourceContext layouts, schema, opcodes and construction interface remain. This entry establishes ownership and correspondence for closed-instance execution results only. Public Program per-instance Source receiving follows17.78; future generic Library instances remain unfinished. Complete physical fault injection, original-owner retries, exact bounds, formal safety and provider qualification each require their actual fixed-input evidence; neither small gates nor this interface's existence implies them.

### 17.73 Independent Source providers for genuine closed instance results

The compiler-internal instance-constant receiver completely constructs Program Source from actual files, text or overlays, then performs ordinary specialization. A request selects a pair of original-definition and actually collected instance ordinals. Original checking and17.72's factory still verify complete INSTANCE provenance, definition correspondence, actual nonempty type substitution and zero runtime arguments. Bare names, cross-pool type IDs and caller-provided Values cannot select results. Every selection freshly executes the sole CTFE with an explicit target and original steps/frame/output/depth limits.

A separate SourceContext reconstructs ordinary definitions from the same live immutable authentic module graph, using the existing constant recipe writer only to create new zero-runtime-argument result functions. Original generic AST is checked during each ordinary Source construction, without reinterpretation for each closed instance. New declaration ancestry, modules and lexical nominal owners come from current genuine original definitions, never inferred from result types or names. Original generic definitions and requirement calls remain. Complete ordinary checking, root-effect derivation, query publication, packet receiving and later specialization establish fresh evidence; private witness edges do not become ordinary public calls by discarding closed-instance provenance.

Actual closed arguments are copied and interned from their verified type trees into the current Source pool, retaining the original substitution depth128 and ledger charging. A receiving-owned mapping shares repeated subtrees and rejects active inline dependencies. Nominal identity must correspond to the genuine current declaration; current declarations and actual substitutions derive field caches without granting authority from foreign caches. Constructed types appearing only after specialization need not already have local IDs in the original Source pool. One receiver can publish distinct Array, Nullable, Tuple and nominal results for different real substitutions. Strings retain complete explicit byte lengths; Unit creates no fictitious value slot.

Private owned results outside their declaration still use17.67's genuine declaration owner, literal-only materializer and exact call bindings, without turning data observation into general private construction permission. Result functions remain private: knowing their ordinal grants no runtime external-entry permission. Source construction, specialization, factories, type receiving, recipes and publication share the original finite compiler ledger. Failure preserves empty outputs and releasable prefixes without refunding work or cumulative allocation; final destruction allocates nothing. Public SourceContext/Value/Call/Instance layouts, schema, opcodes, construction interface and budgets remain unchanged.

This entry establishes result receiving and provider functions for genuine closed instances in ordinary Program Source; it does not automatically bind providers to comptime syntax sites. Inputs containing comptime sites, later Library-template bindings and definitions without current Source declaration nodes remain refused. Public Program per-instance syntax follows17.78 separately, without authority from this manually selected entry. These limits do not narrow complete C0/C1 completion criteria. Complete physical FI, original-owner retries, exact bounds, current full matrices, formal safety and provider evidence each remain necessary; focused positive cases cannot imply them.

### 17.74 Independently bounded execution within a synchronous batch

An internal compiler batch shares complete admission of one immutable Lowered artifact only for the entire dynamic extent of one synchronous call. Each zero-runtime-argument root still derives its current complete reachable closure, type/Cell/instruction admission, explicit target and Checked identity. Every root uses the sole execution kernel with independent original steps/frame/output/depth limits and its own execution state and value ownership. Repeated roots execute again without sharing mutable runtime state. Roots, shared preparation and results consume the input's original finite compiler ledger without renewal or cumulative refunds.

An owned-instance batch completely verifies every genuine INSTANCE definition and nonempty substitution, independently writes and receives actual Checked bytes once, lowers once, then executes all selections. Only complete success publishes the batch owner. Any failed root drops already produced values and preserves empty output. Each view borrow completely rewrites current Checked bytes, verifies current Lowered and compares its actual source packet byte for byte, then checks all definitions/results before atomically publishing every view. No preparation token, boolean PASS, old digest or validation hint survives a call; subsequent calls admit their current inputs again. Borrowing requires a live owner and immutable inputs.

The Source receiver in17.73 uses this batch owner to share independently received artifacts, while each genuine substitution executes separately and produces its own constant recipe. Complete ordinary checking, permissions and generic witness evidence remain. Public ABI, schema, opcodes, budgets and unfinished comptime-syntax/Library boundaries are unchanged. Reduced real physical allocations require a freshly measured complete denominator while retaining old fixed-input evidence. First/last fault points do not imply complete FI; original gates and deadlines remain.

### 17.75 Internal execution of genuine generic comptime calls

Source produces a genuine ordinary generic helper for a comptime expression depending on lexical type arguments. It inherits the original definition's symbolic binders, constraints, module and nominal owner, and the actual call explicitly records ordered type arguments. A completely closed helper retains no unused binders. Symbolic results enter ordinary Built checking only. The sole CTFE admits only real types closed by ordinary specialization, complete reachable closures and original limits, without per-instance AST reinterpretation.

An internal execution entry automatically discovers generic comptime calls actually collected from the current Program graph, without caller-selected function ordinals, foreign type IDs, Values or PASS. Every row retains current source-definition/call-instruction and closed caller/callee/instruction coordinates, independently received and executed through17.74's owned batch. Views completely reverify current artifacts and actual source packets, then verify real calls and every ordered substitution before atomic publication. Checked and Lowered type IDs belong to their respective pools; complete structural correspondence replaces cross-pool ordinal comparison. Results and original definitions outlive AST, session and producer destruction, with allocation-free final release.

These results are internal compiler site-execution data and publish no Source program containing unbound comptime expressions. Public Program constant receiving follows17.78. Later Library instances and sites without current Source nodes gain no authority from this execution entry. All charging uses the original finite ledger; original steps/frame/output/depth and work/allocated/live limits remain. Complete syntax receiving, canonical site/result binding, independent packets, complete FI and formal safety remain separate requirements; this staging entry does not complete C0/C1.

### 17.76 Canonical sites and closed results for generic compile-time calls

The common construction owner holds actual Source caller/instruction/helper sites and bindings sorted by site and ordered closed type vector. A lexical helper retains the caller's complete binders, constraints, module and nominal owner; every symbolic call argument must correspond. A binding references an ordinary private, non-generic, zero-runtime-parameter literal provider in the same lexical owner. Common checking verifies actual calls, all closed arguments and original constraints, complete structural result types, literal-only provider bodies and the helper's complete reference inventory. Structurally duplicate keys are rejected. Names, equal signatures, bare type ordinals, stale identities or PASS do not establish correspondence.

Ordinary specialization selects a provider only for a real current call and its complete closed substitution; missing keys fail compilation. Independent INSTANCE correspondence repeats the same selection while preserving original generic Source, ordinary requirements/private witnesses and all other body/effect checks. The verifier executes no CTFE and erases no closed provenance. Projected INSTANCE and Lowered contain no unresolved sites, while recursive Source owns the original complete table. Tables, argument vectors, wire I/O, cloning, cleanup and failure prefixes charge the receiving owner's original finite ledger; final release allocates nothing and neither refunds nor resets budgets.

The common input layout and Module encoding actually add site and binding counts and fields, requiring the common Checked revision defined in17.6. The Construction C interface exposes only xr_xir_compile_construction_new_v4 with a complete slot-facts view; unversioned, v2 and v3 constructor symbols retire, old wire is rejected, and no shim remains. Every Module encodes site_count and caller/instruction/helper rows after the materialization catalogue, then binding_count and site/argument_count/arguments/provider rows, recursively in Source provenance. Value24, Call29, Program30, opcodes and all existing budgets remain unchanged. Historical bytes remain refusal vectors; current fixed vectors derive from independent complete field models.

This section connects the common canonical binding dependency; AST-independent typed literal receiving follows17.77. Public Program per-instance receiving follows17.78. Library canonical sites, ordered keys and future-instance receiving follow17.81; dropping metadata while retaining runtime helper calls is forbidden. Complete Library qualification, full FI and formal safety each require independent evidence. This mechanism and focused validation do not complete P11/C0/C1.

### 17.77 AST-independent receiving of owned instance literals

The internal typed-literal receiver accepts only17.74's authentic owned CTFE batch, its exact result count and the same original finite compiler context. Each call completely verifies current Checked, Lowered and the actual source packet before borrowing genuine original generic definitions, complete ordered closed substitutions and owned values. Callers supply no Value, foreign type ordinal, AST node, declaration name or PASS. Every syntax producer may already be dead; the batch stays live and immutable throughout synchronous borrowing.

Receiving copies mutable function/type descriptor heads and builds inventory from actual Checked declarations. The same ordinary constant recipe writer produces private, zero-runtime-parameter, non-generic providers. Closed arguments are structurally copied and interned into the receiving pool; types introduced only by specialization need no pre-existing local ID. The returned result independently owns complete ordered argument vectors. Original generic functions, constraints, requirement/private witnesses, module/nominal identities and every original TEMPLATE root-effect contract survive. New literal functions receive ordinary contracts, and the complete common Checker independently verifies all bodies/effects and construction bindings. No closed INSTANCE is recast as provenance-free Built, and clearing an original TEMPLATE cannot bypass verification.

Array, Nullable, Tuple, struct/enum, scalar, String and Unit retain the original recipe semantics. Private field data resolves its unique module and nominal owner from actual declarations and uses17.67's same literal materializer and exact call bindings. No AST/query declaration is fabricated, and result types grant no general private access. Existing materializer bindings and comptime tables copy completely. Final Checked owns functions, types, strings, contracts and construction information; independent packet receiving, ordinary specialization, Lowered and the sole CTFE remain possible after batch and producer death. Knowing a private provider ordinal still grants no external runtime-entry permission.

Current verification, type receiving, recipes, contracts and final checking charge the original128000000 work,64MiB cumulative allocation and8MiB live quotas. Original65536 steps/frame,128 depth,policy2/8MiB output and128 substitution depth remain without reset, refund or increase. Any failure publishes no partial result and releases every prefix; final destruction allocates nothing. Public layouts, schema30/contract75, construction C3 and opcodes remain. This internal receiver supplies literal data only; public Program composition follows17.78. Library future-instance collection/relocation follows17.81. Complete FI, original-owner retries, current full matrices, formal safety/provider and original C0/C1 exit gates each require actual fixed-input evidence.

### 17.78 Complete per-instance comptime receiving in public Programs

Public Program Source entries for files, text and overlays accept comptime depending on actual enclosing type arguments. Original definitions retain real constraints, lexical module/nominal owners and complete TEMPLATE checking. Instantiation never reinterprets AST or implicitly captures enclosing runtime parameters, locals or this. Initial Source is unpublished preparation. Already closed expressions execute the sole Lowered CTFE and replay ordinary recipes under another authentic Source owner. Open helpers retain actual symbolic calls. Expected types across these inventories use complete ordered binder identity substitutions, without treating open types as zero-argument closed matches.

The same canonical Source-key entry in17.80 then discovers actual closed calls through ordinary specialization, retaining original definition/instruction coordinates. Each selection executes the sole CTFE under original limits before17.77's ordinary private literal-provider and materializer receiving. Argument vectors belong to the receiving pool; complete ordered structural equality removes duplicate keys before canonical site/key ordering. No actual closed instance means no fabricated execution or Value, while every symbolic site survives. Mixed closed/open expressions, multiple sites, methods, genuine cross-module private witnesses, types introduced by specialization and nested comptime follow the same rule.

Final construction owns every site and current key/provider binding. Original generics, constraints, function bodies, requirement/private witnesses and TEMPLATE contracts remain. The ordinary common Checker completely revalidates bodies/effects, construction and canonical correspondence before publishing Checked and independent query/syntax/dependency snapshots. Query receiving copies final added type heads first, preserving the original semantic ID prefix; display schemas may append afterward. Functions, types, contracts, vectors and strings are independently owned and survive producer and packet-byte death through independent I/O, ordinary specialization, Lowered and execution.

Ordinary specialization selects providers only for actual sites and complete closed keys. Missing current keys fail compilation, without runtime helpers replacing comptime. An outer nested literal may remove inner runtime calls while original Source retains all sites and actually collected keys. Root-local CTFE failures report their actual batch selection and original syntax site without execution retries. Global preparation failures fabricate no root index. Errors, budgets and OOM publish no partial Source; failures and retries use the same original ledger, all prefixes release, and final destruction allocates nothing.

Original128000000 work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth,policy2/8MiB output,128 substitution depth and explicit supported target remain. Public layouts, schema30/contract75, construction C3 and opcodes remain unchanged. This section implements public Program receiving. Library canonical relocation and future-key receiving follow17.81; complete type correspondence and qualification require independent closure. Dropping tables and executing helpers is forbidden. This flow and focused gates establish neither complete C0/C1, full FI/original-limit, VM/native/mixed, formal safety/provider nor production qualification.

### 17.79 Owned observations of missing generic comptime keys

The internal pending entry accepts genuine Checked Program Source only. Ordinary specialization follows actual calls and closed substitutions to the first site lacking a canonical binding. Existing bindings still select their original providers. Original generics, constraints, lexical owners, requirement/private witnesses and complete TEMPLATE contracts survive. Success without an actual missing key returns no owner and fabricates no execution or Value. An observation is compiler metadata, with no closed INSTANCE, Lowered, Program or executable authority.

Receiving independently owns complete Source, required new closed types and the complete ordered argument vector. Existing type IDs retain their prefix; the complete common Checker validates added descriptions. Every query completely verifies current Source and exact packet correspondence, repeats actual ordinary specialization discovery and compares the site and complete ordered type structure. Producer, session and packet-byte death do not invalidate ownership. Current body, type, name or argument edits cannot obtain a view through cached PASS. Arguments must be closed and satisfy the original helper's complete constraints. No per-instance AST interpretation, canonical-table or TEMPLATE clearing, or reevaluation of existing bindings occurs.

Preparation, copying, verification and retries share the original finite compiler ledger. Budgets and OOM fail atomically; final destruction allocates nothing. Ordinary missing-key specialization remains refused as in17.78. This observation entry does not execute helpers;17.80 separately provides genuine helper evaluation and Source-key receiving. Library relocation follows17.81; complete qualification requires independent evidence. Original schema30/contract75, construction interface3, Value24/Call29/Program30, opcodes and all limits remain unchanged.

### 17.80 Compiler-only evaluation and AST-independent Source-key completion

The internal pending-specialization entry constructs a complete closed graph from17.79's genuine owning observation. It reuses ordinary specialization, complete original Source and TEMPLATE while preserving the real Program entry, every module initializer, original generics/constraints/requirement/private witnesses and existing bindings. Known keys always select their original literal providers. Only the compiler-only EVALUATION provenance role expands actual helper bodies for missing keys. The common Checker independently proves instruction substitutions, calls/effects/private permissions and complete instance reachability, and proves that the fixed caller/instruction/callee identifies an actual site, closed ordered arguments and an unbound real call. Purpose selects grammar and substitutes for no proof.

This role cannot enter ordinary Checked/Library transport, ordinary specialization, VM binding/execution/Program or native C emission. It uses the existing complete Lowered pipeline and sole CTFE. Original call, function-value, cleanup, data and execution admission remain mandatory; only the fixed missing helper may be an execution root. Owned batches and the ordinary literal writer independently receive genuine results after producer death, preserving original definitions, lexical owners, complete constraints and all template contracts. No per-instance AST interpretation, caller-supplied Value or fabricated initializer enters. Non-root selection and current root, purpose, body, source or packet tampering refuse.

Compiler-private packets use separate XRCEV grammar and revision1. Ordinary XRCHK remains strictly schema30/contract75 and refuses EVALUATION. The private64-byte header precedes three little-endian u32 caller/instruction/callee fields, followed by the common module traversal of the complete closed graph, EVALUATION provenance and complete Source. Nested Source provenance is at most ordinary TEMPLATE; closed or EVALUATION source chains refuse. Length covers the complete payload; SHA256 covers the first32 header bytes and the entire payload. Private reading publishes only after EOF, ownership, type, constraint, body, reachability and root proof. Lowered identity binds the whole private packet and rechecks the fixed root prefix on every operation. Changing magic/header, removing the prefix or changing provenance kind cannot grant ordinary transport or runtime authority.

The internal Source receiver accepts genuine Checked Program Source only, independently receives input on its original ledger, and repeatedly discovers actual missing keys, constructs compiler-only closed graphs, executes sole CTFE under original limits and receives providers through the ordinary AST-independent literal kernel. New keys enter original construction in common canonical order. Complete ordered type vectors are owned; every original site and existing key/provider meaning survives. Complete common checking precedes further discovery. No actual missing key, an uninstantiated site or an inner call eliminated by an outer literal fabricates evaluation. Existing providers may differ from current helper bodies, including a currently trapping helper; clearing tables or reevaluating known keys remains forbidden. Final Source retains original generics and TEMPLATE for ordinary packets, strict INSTANCE specialization, Lowered and VM/AOT pipelines.

Preparation, receiving, execution, relocation, budget and OOM failures publish no partial Source and never refund or reset the original ledger. Actual root-local CTFE failure reports original site and status without execution retries to guess its position. Global failures fabricate no root index. Original work128M, allocated64MiB, live8MiB, steps/frame65536, depth128, policy2/output8MiB, Value24/Call29/Program30 and153opcodes remain. Final destruction allocates nothing. This entry implements AST-independent Program Source missing-key evaluation and receiving, with Library relocation/public receiving following17.81, without granting full FI, VM/native/mixed or formal safety qualification.

### 17.81 Library canonical relocation and public future-key receiving

Library Source retains real open generic comptime helpers, symbolic calls, original generics/constraints/private witnesses and TEMPLATE, sealing canonical sites into final construction and independent query snapshots. A Library never becomes an executable Program. Already closed expressions still independently construct a genuine Program from the same immutable graph on the original finite ledger, execute sole CTFE and receive closed values. Symbolic expected/results use complete ordered binder identity, without zero-argument closed matching. Later closed arguments require no live Library AST, query or original session.

Ordinary Checked packet/Catalog receiving first completely checks the current artifact and construction. Import maps every function in actual selected module views, including providers referenced only by canonical bindings rather than ordinary CALL edges. Caller/helper/provider, module/nominal/interface owners, type heads and complete ordered arguments, private witnesses and exact materializer edges relocate. Instruction coordinates stay exact; types use common structural interning rather than arithmetic offsets. Builtin-only Libraries without a type pool still own metadata receiving. Helpers/providers/owners outside the actual selected closure refuse without fabricating initialization dependencies.

Imported tables and local open sites merge in caller/instruction order; existing bindings receive mapped sites and complete ordered key ordering. Collisions refuse without replacing existing providers. Construction independently owns all data. Complete common checking proves current tables, types, constraints, bodies/effects and lexical authority before publication. Open generic private member helpers correspond to actual canonical sites or result bindings. Closed comptime thunks have no generic site and enter only as private zero-runtime-argument non-generic functions without additional entry promises; ordinary lexical/call/effect checking remains. Libraries without any generic table follow the same complete flow without dereferencing an absent inventory. All other admission remains mandatory. Only canonical providers or exactly bound materializers proved by current complete construction, with private closed pure-data literal recipes without runtime parameters, generics, exports or root promises, may name described opaque substitution types. The original site and ordered result key from a genuine EVALUATION root enter construction before complete provider declaration checking. Missing sites, wrong purposes/sites, existing keys and copied result types provide no such proof. Current complete bodies remain restricted to ordinary literal opcodes and exact materializer calls. Complete type constraints, CFG, provenance/effects and every field/construction permission remain independently mandatory. Ordinary calls, field observation/writes, identity data and public entries gain no naming exception. Ordinary numeric/Rune closed arguments do not become unknown types merely because the old direct-signature import subset omitted them. Type arguments grant no field, method or execution authority.

Public Program entries use17.80's same missing-key pipeline for actual local and imported keys, without a second open-call result collector. Known keys retain original provider meaning even when current helper bodies differ. Uninstantiated sites and inner calls eliminated by outer literals fabricate no evaluation. Independent receiving of already closed expressions still completely checks symbolic occurrence inventory and the final query type prefix. Naming and lexical proofs for new closed types must close when result declarations are received, without exporting private types, fabricating dependencies, clearing TEMPLATE or weakening field access. Failures publish no partial Program; actual root failures retain original coordinates and CTFE status. Missing Library AST never permits fabricated syntax positions.

Relocation, ordering, complete verification, execution, failure and retries share the original ledger. Work128M, allocated64MiB, live8MiB, steps/frame65536, depth128, policy2/output8MiB and substitution depth128 stay without resets or increases. Ordinary schema30/contract75, construction C3, Value24/Call29/Program30,153opcodes and private XRCEV revision1 remain. Final destruction allocates nothing. Functionality, current complete type correspondence, full FI, original C0/C1, VM/native/mixed and formal safety/provider each require fixed evidence; focused receiving does not qualify complete P11.


### 17.82 Source failure diagnostics and editor publication

Source failure diagnostics retain one-based byte line/column coordinates. Editor positions do not change the original diagnostic or SourceContext/Final layout. The optional failure output uses an independently owned XrXirSourceFailure: an empty receiver obtains the canonical module path for an actual located failure, parser provenance and available zero-based UTF-16 scalars. The parameter cuts over atomically to this type without a legacy path-output signature alias. Path transfer and cleanup allocate no memory or work; explicit free releases receiving ownership.

The module graph copies the first actual parser callback message, module and original location, and projects UTF-16 while that exact text is alive on the original ledger. CRLF is one editor newline; standalone CR follows the existing compiler-byte and editor-row rules. Invalid boundaries are not clamped, and half-UTF8 or half-CRLF boundaries are not positions. Parse failures in later corpus inclusions retain their actual producer too. Resource failure never becomes a language error or partial success.

LSP only consumes those failure facts: open text authenticates its actual module and projection and retains its version; a closed dependency uses the canonical path encoded as a URI and a null version. It neither rereads changed disk bytes nor converts dependency bytes against entry text. The selected editor's independent syntax diagnostics keep precedence. Unknown provenance or coordinates fail rather than inventing position zero or empty success. These are display facts, with no type, call, effect or execution authority.


LSP document open, edit and diagnostics use the established limits of 64 MiB cumulative allocation, 8 MiB live storage and 128000000 work, without borrowing CLI defaults. Publication checks the server revision of the Source text snapshot and the open target version. An actual closed dependency retains a null version; an absent editor bucket does not discard existing parser facts.

The successful publisher owns complete empty-diagnostic params for that URI. This JSON independently owns its strings and explicitly transfers when the document Source owner is replaced, without borrowing dead source text or ledgers. A later publisher taking the same URI revokes the previous publisher's clearing right. A changed target URI clears the former recipient before publishing the new result. Both JSON envelopes and serialized bodies are ready before the first byte write. Preparation failure does not spend publication ownership. Bytes accepted by the operating system cannot be rolled back; a failed write terminates publication.

Document close clears its own publication and existing publications targeting that editor. Clear-all covers closed dependencies and open documents. A new language error without an authentic position only revokes the obsolete owned publication; it does not invent an empty successful result for current text. Ownership cleanup allocates and charges no further work. Explicit clear preparation and transport failures preserve prior ownership or enter terminal state, without creating partial JSON frames.
### 17.50 Receiving published Source definitions

A persistent Source owner supplies a candidate with only that owner's published, actual Checked Program and registered bindings. History uses an internal module representation distinct from Catalog Libraries. Receiving neither reparses nor concatenates prior Source, changes Program linkage, nor constructs function, generic or nominal identities from query names. It copies and relocates the complete Checked declaration closure through the single Built → Checked → specialization recheck → Lowered pipeline.

Lexical scope is separate from module birth identity. A zero `lexical_scope` owns an independent scope; a nonzero value is one plus its canonical module ordinal. References must remain in bounds and cannot refer to themselves or another reference. Current and accurately received historical session roots share a lexical scope; ordinary imports remain separate. This relation replaces only module-private visibility across inputs. It grants no missing dependency, private-member, initializer-call or runtime-storage permission. Functions, nominal types, slots and initialization keep their exact owning modules.

Owned declarations, Checked packets, specialization provenance matching, effect snapshots and Program proofs preserve and check the relation. All receiving families share the current authoritative protocol revisions and reject old layouts directly. Ordinary historical function, generic and nominal positive cases pass checking and return42 in the VM. These stateless cases do not prove old slot/cell reuse, initialization exactly once or paired REPL publication; runtime correspondence and complete fault and safety gates remain separate requirements.

Runtime receiving first binds a prepared Source record to an actual sealed Program. The ordinary compiler derives its exact specialized/Lowered proof again and compares the verified Program's retained proof digest and target. The record owns the actual receiving module, function, slot and type maps; Checked function ordinals are not assumed to be specialized function ordinals. The Source owner then retains its first actual runtime Domain and accepts subsequent Instance transactions only in that Domain. Sharing a Program does not authorize another Domain.

The receiving transaction owns budgeted module and slot routes to actual birth generations and flattens routes across generations. It inherits readiness only from an actually initialized birth module and skips that completed initializer; it neither copies old values nor substitutes empty initializers. Reads still require current static module permission, actual birth-slot publication and ordinary value admission. Received slots cannot be published again.

The actual Source receiving map and sealed Program proofs establish exact stored-type roots. Only those roots and their component types receive existing type identities. Type-graph checks validate this real correspondence; equal names, shapes or numeric identifiers never establish identity. A receiving type arena retains its birth arena in an acyclic ownership chain. Shared or already used targets cannot be changed, and failure publishes no partial binding. Values and compact-storage recovery retain the object's actual birth type and arena rather than relabeling old handles. Type identity grants no Domain, module-publication, borrow, construction or call permission.

Array length, capacity, indexed reads, reserve, indexed writes and push use the actual data owner arena for element types and layouts after receiving-identity validation. Read-only ROOT_SLOT paths still refer to actual birth slots and check their original publication state. Paths retain the arena of each data edge and match static and actual container types by exact identity. Compact-leaf packing, unpacking, graph scans and destruction recover actual object headers. Existing erased Error views keep their Error tag and actual enum owner rather than becoming concrete enum handles. An Array allocated in the receiving arena can occupy a birth-arena compact element; writes to shared subtrees still copy before mutation and preserve independent copies. These type-coordinate changes never alter object headers or replace Domain or loan authority.

Deep function admission uses the actual function object's birth type arena during its callback, checking the real retained gate, Program, entry, complete declared bounds and capture roles. The receiver context and original work ledger remain in scope; nested admission and failed returns restore the receiver arena. Explicit weakening first validates exact receiving identity and complete signature bounds. When canonical identity is unchanged, a newly constructed carrier without a producer stamp remains in the actual birth arena and retains the real birth gate, entry and captures. A changed bound can construct a receiving carrier only from a receiving body proved by the ordinary compiler; matching shapes or copying producer permission cannot establish this correspondence.

An indirect call in the root execution stream selects its birth Program's entries, arena, admission context and Cell roles from the actual function gate. Each frame retains its own metadata coordinates. The same Call keeps the original executor, frame stack, depth, resumes, cancellation, cleanup and cumulative ledger; failed argument preparation and child exit restore parent metadata without copying or resetting work. VM call arguments, indirect callees, RETURN and generated C RETURN/THROW retain actual object headers rather than reconstructing old values from receiving numeric type identifiers. A worker call across Programs still needs independent sealed producer and invocation correspondence and rejects without it; RootNone or Sendable cannot replace that proof.

A host call to an old function selects its birth generation only for that execution. Subsequent Source storage receiving starts at the exact published generation, never treating the most recently executed old Program as published Source identity. Pending candidates, foreign Instances and stopped owners still reject. Escaped functions retain the actual birth Program and owned captures after Source, Instance and caller Program references die; final drop releases those leases. These semantics do not establish complete closure families, extra function/generic type roots, full G2/G3, paired REPL coordination or complete resource and safety qualification.

Cell reads and writes use actual birth storage. Cross-arena write lookup charges a bounded walk on the original work ledger; the storage operation still checks its actual Domain and loan authority. Ordinary old-Cell side effects survive a later candidate failure; only new candidate bindings and owned storage are revoked. I64/String and Cell<i64> history, nested Cell/Array identities and writeback have been verified. Real Source Cell reads and writes cover VM, native and both mixed directions. Complete Class/Array operations, complete closure/call families, other historical type roots, full G2/G3, P14 coordination and all resource and safety gates remain unfinished.

A public Source REPL owner owns the real Compiler, its Catalog and one cumulative Instance. A complete MEMORY input must match the namespace supplied at construction. Its once-parsed, authentic AST enters the same paired Source transaction. Only normal return publishes; compile or runtime failure publishes no new declarations and preserves ordinary prior-state writes and spent resources. Poll/wait/resume/cancel use the real runtime driver, and mutation during an output callback returns BUSY. Results, read values and diagnostics own their actual data and survive destruction of the entire REPL and Compiler. If actual candidate retirement still reports LIMIT/OOM, the observed event reports CLEANUP_FAILED and stops the owner while preserving the original terminal result; no fresh allowance is granted.

The public owner applies the existing REPL parser rules before the common Source checker. A real inferred non-Unit tail creates an ordinary immutable declaration, actual slot and typed reader, whose origin remains the caller's unchanged AST node. The default Program entry still returns i64; the coordinator starts the authentic reader through ordinary specialization and lowering correspondence, and initialization evaluates the tail once. The shared formatter prepares complete display from the actual owned return value within the same cumulative output allowance before paired publication. Host display failure aborts the candidate and stops the owner while preserving ordinary old-state effects. In later inputs, it selects the exact published declaration and birth generation. Unit and failed candidates do not replace it; None suppresses display while publishing its actual optional value. Top-level it declarations are reserved, locals may shadow it, and historical functions retain their definition-time result binding. Functions use the existing canonical `<fn>` display. Ordinary and interactive histories cannot be mixed. File byte loading, CLI interaction, the original38 cases, extra generation cases, existing profile/TLS/scheduler behavior, complete fault/safety and SDK/provider gates remain separate completion requirements.

Rooted public REPL text requires a real absolute path and a NULL namespace. The original Compiler's Catalog, manifest limits and cumulative ledger discover the nearest project or SCRIPT authority, lockfile and ordinary relative imports; invalid nearer configuration never falls back to SCRIPT. Caller paths and bytes are borrowed only until begin returns. The original AST owner's descriptor stays exact; the authority-relative locator enters the common Source kernel separately, and the graph owns admitted authority and path copies. Fresh interactive module declarations use a length-delimited identity containing the authentic session namespace, input serial and original canonical identity. Resolver identities and physical I/O roots retain their actual values, while historical Checked names retain their birth values. Repeated input at one file and same-spelling, same-shape types still have distinct declaration births. Names and display ranges grant no historical storage permission. The real FILE entry resolves relative paths, admits the nearest authority and reads a regular-file snapshot on the original Compiler ledger. The same AST transaction owns its bytes after begin returns, even when the path or file changes; missing and nonregular files never fall back to MEMORY. Input completeness runs the real lexer on that same ledger. Open delimiters and unterminated literals require continuation, while other syntax errors remain for the parser; pending input, reentry and resource failure preserve the observation output. CLI repl --module-id uses this owner and retains all ten interactive commands. .load uses FILE intake, .vars reads real bindings and .type uses the ordinary nonpublishing query. Clock, UTC-offset and timer instructions in checked history Programs retain their actual host semantics and effects without widening ordinary library imports. Yield and timer readiness resume only the real epoch/wake; a Task subject observation grants no execution authority. The original 38 cases and every other complete exit gate still require migration and verification.

Struct field reads first resolve the birth arena and ordinal through the existing exact receiving table to obtain the current arena's local type, then apply ordinary value admission. Cross-arena lookup spends the current work allowance. It does not authorize by shape, relabel carriers or interpret a birth ordinal directly in a receiving pool. An unrelated lookalike arena, exhausted work and out-of-range field still reject while preserving empty output.

Visible REPL names and type-display facts are prepared from authentic Source declarations before candidate execution. Only paired publication replaces the public observations. Internal result and function-value slots are excluded from user declarations; the current it has an explicit marker. Root initialization constructs each ordinary function value once in an immutable private slot. Reading uses that slot's real birth reader and does not call the user's function body. Observed birth Source serials, names and type text grant no checking, construction or invocation authority. A type without an admitted display spelling has an absent observation; no replacement name is invented and a valid input is not rejected for that reason.

.type admits one once-parsed expression, evaluates it through the common Source checker and actual typeName logic, and returns an owned String. This temporary candidate can only be aborted; Source publication itself also refuses it. Ordinary old-state effects and cumulative charges remain, while visible metadata and it stay fixed. Assignment and Unit expressions follow actual typeName semantics without source concatenation or rendering. The CLI callers now use the real public owner. The original38 cases and complete profile, lifecycle, resource and safety qualification remain required; public observation/query tests do not discharge those gates.


Cross-input mutable Array push changes the actual Cell through an ordinary checked operation function in its birth Program. The receiver supplies only the exact element value evaluated once. That function performs SLOT_LOAD/CELL_PLACE/ARRAY_PUSH within its birth module; it returns no Cell, loads no foreign slot and creates no second mutable store. Ordinary readonly Array access calls the authentic birth reader, and const mutation still rejects. Operation ordinals and complete signatures come from the original Compiler-owned semantic record and actual Checked receiving table; they are deeply owned, metered and destroyed with that record. Display names grant no permission. This wiring does not complete all Array/struct paths, refs or additional callable families. Original REPL fixtures adopt current syntax: class fields omit var and constructors use init. An anonymous function with an exact Optional return context produces the absent result, preserving no display, an it binding and zero user bindings. Context-free null and the old field modifier still reject.

Public C writes borrow an authentic Value and execute the latest published mutable declaration's ordinary birth writer. Its exact Checked signature is registered through specialization and Lowered correspondence in the same Instance. Names select declarations; ordinary Instance admission decides argument types, arena identity, birth permission and runtime limits. Values are not converted or retagged, declarations are not created implicitly, and no input or replacement it is published. Const and function declarations, missing names, wrong types and unrelated same-shape arenas reject. Pending input and callback reentry return BUSY. Writes share the original cumulative ledger and retire the actual activation before return; failed cleanup stops the owner. Old functions still read the same birth Cell, and owned read values survive the entire owner. Original dictionary tests now begin with explicit typed declarations while retaining real C set/get, stable counts on overwrite and empty missing outputs. Corrupting the actual Checked type table or function bounds cannot authorize a later input.

Class field reads and immediate loans also retain authentic birth carriers. The VM admits against the current checked operand type, and value storage uses the original exact type receiving table to access the real owner arena. Existing Class loan, module storage, worker and field permissions remain authoritative. Historical Cell and Class carrier ordinals are not current-pool ordinals; no retagging or shape-based permission occurs.

Hosted products share the native Lowered target and Instance defaults. Initialization resets every trace/provider context and installs the real system time provider; callers then explicitly choose output and budget overrides. The Compiler stores its admitted target and the REPL reuses that value. Target/ABI observations and old profile names grant no permission: the real Catalog, Checked owner, sealed Program and Instance still decide admission. A missing target or wrong Value ABI rejects before Compiler construction without spending resources, and an invalid configuration prefix preserves output.

Public interactive operations always select their explicit owner instead of a thread's last-created VM. Concurrently live owners retain separate Compiler ledgers, Domains, executors, callback contexts and terminal lifetimes. A synchronous root with ordinary Array allocation uses the executor's authentic inline root Call without creating a child Task; go creates a real same-owner child and FIFO entry. Child yields are scheduled by the shared executor. An actual external root yield resumes only with its observed epoch/wake. Destroying one owner does not alter another owner's pending child; owned read values and results survive both. These entry checks do not replace complete worker/ref/Task, resource or safety qualification.


### 17.51 Public observation of terminal Task data

An owned public Task can copy its already completed actual outcome into an independently owned Result. Successful observation returns OK; callers then inspect the Result for RETURNED, THROWN, PANICKED, CANCELLED or another actual terminal state. A terminal LIMIT/OOM is distinct from a failed copy: publish only a complete outcome actually copied by the kernel, and preserve the empty output if copying or final wrapper allocation fails. Observation and copying continue to spend the original Task Domain and Compiler cumulative ledgers without resetting resources or accessing a dead Compiler.

Pending returns BAD_STATE without allocating a result wrapper, driving, waiting, cancelling or acquiring an executor lease. Repeated observation and aliases retain the same actual terminal outcome. Task, Program, Compiler and Instance may be released after success while the result keeps exact types, Error/Panic and UTF-8/NUL bytes. Owning this data grants no Task execution, cross-Instance, Class-member, loan or callable permission. The existence of trusted Array and nominal getters does not make them public authority; full access and progress leases still require separate actual-owner receiving and verification.

### 17.52 Public Source parser failure diagnostics

A valid host request with invalid source syntax returns INVALID from file, text and AST compilation, REPL input and type queries. Diagnostics receive the actual parser's first message, location and failed module path. An imported syntax error identifies the imported file; a MEMORY root without a physical path reports NULL. The diagnostic owns its message and path after caller input, AST, Compiler or REPL destruction. Requesting a diagnostic does not change syntax failure status, and parsing with a diagnostic consumer does not print additional process stderr.

Invalid host requests still return BAD_ARGUMENT. Actual OOM/BUDGET/IO during parsing or diagnostic receiving retain their resource failure classification. Syntax failure publishes no Program or new REPL declaration, and the same Compiler or REPL can accept subsequent valid input. Resource failure retains the existing cumulative limits and sticky state.

### 17.53 Public Source NUL-byte rejection

A NUL within an explicit input span or an actual source file is rejected before parsing; a valid host request returns INVALID. Diagnostics report the actual validator's one-based line and byte column, the fixed message `source text contains an embedded NUL`, and the owned failing file path. A MEMORY root has a NULL path. Import failure identifies the imported file. Diagnostic data survives caller bytes, paths, AST, Compiler and REPL destruction, and the same owner can accept subsequent valid input.

NUL validation carries a distinct SOURCE_INPUT origin. Root text, rooted overlays, actual files and AST/REPL scans retain their original cumulative ledgers. Diagnostic or path receiving retains actual OOM/BUDGET failures; an unrepresentable location returns BUDGET. Failure publishes no Program, declaration or authority, performs no SCRIPT fallback, and allocates nothing during cleanup. Run, check, check --syntax-only and REPL .load report the actual failing location; syntax-only checking still examines only the selected file.

### 17.54 Owned Program receiving for public Source

Public Source and REPL Program construction use the common owning receiver for the actual Lowered Input and Final. Internal transport moves physical ownership without saving semantic verification or granting execution permission. An external packet borrows only its synchronous input; the reader decodes the same kind of owned Input. Before preparation and again after its callbacks, the receiver independently verifies current semantics, complete declarations, body, layouts and actual descriptors. Only success transfers Input, entries and parameter tables together; refusal preserves caller ownership and an empty output. Program retains the received Input's canonical declarations directly. Destruction and failure cleanup request no fresh resources.

A birth function's Source correspondence follows the authentic specialization map and compares the new Lowered body and layouts against Program's owned Input and Final. Equal wire digests do not replace that receiving proof. Module lexical scope, storage and existing birth identities remain part of complete field comparison. Function, member, ref and Task execution permission still comes from the real Program, Instance and Call.

This receiving layout uses Program ABI33; Value24, Call29 and Checked30/semantic76 are unchanged. Program32 and earlier prefixes are rejected without a borrowed Proof/layout reader or compatibility alias. An independent declaration model and host C11 verify the actual Packet and ProgramSpec SDK layout; complete historical SDK vectors remain rejection inputs. Copies, deep reads, comparisons, failures and lifetimes continue to use the original cumulative ledger and first-failure state.


The combined Checked identity is wire32/semantic90. Lexical scope and module storage, CTFE dense denominators and complete materialization/site/binding facts coexist with Map/Set/View, Generator/Iterator and all eleven Channel operations. Type tags are Map9, Set10, Slice11, MutSlice12, Iterator13 and Channel14. CELL_STRING_APPEND is153, Map/Set154–175, View176–183, Generator/Iterator184–189 and Channel190–200. Value30/Call35/Program36 bind real object and loan retirement, YIELDED and Channel wait/time protocols, and owning Input/Generator reception. Scalars remain16 bytes and CallConfig with TimeProvider remains168 bytes. SDK SourceModule measurement IDs4600–4608 and HashRequest4700–4708 form380 independently modeled natural-layout fields. Complete packets from all five inputs are rejected before receiving allocation with empty and occupied outputs preserved. Complete historical bytes and independent field models remain; production writer output cannot replace goldens. Final alone owns roles, captures and conditional root facts. Nominal authority requires the actual canonical pool instance, never a declaration ordinal in place of generic arguments or pool identity. C11 policy and SDK identities bind32/90. Combining source does not transfer qualification from any parent.

### 17.83 Canonical Iterator and Generator body development slice

Iterator has one element descriptor, kind11, in the sole Type pool. Descriptor ordinals9/10 belong to the fixed Map/Set input and cannot name Iterator; this isolated input rejects them until their governed implementations are consumed. Operations153–175 remain reserved for that same fixed input and have no admitted stage while their implementation is absent; GENERATOR_YIELD is176. Parameters, result, flags and nominal fields are empty; parameter_span equals the actual element span. Unit and admitted ordinary elements are allowed; internal Cell, unknown types and self/forward edges reject. Equal element descriptors cannot be duplicated. Checked uses the existing kind/span/element fields. Independent decode, cloning, definition contexts, ordinary substitution/inference, access and Lowered verification still inspect the actual element. Protocol revisions are defined only by §17.6; this slice adds no public Value/Call/Program fields or layouts.

Source Iterator<T> binds the complete stdlib/types/iterator.xr declaration and its unique prelude registration. The shared generator owns real locations and source fingerprints; same-name user declarations and receiving contexts grant no native authority. The element gains no additional Sendable requirement. A hidden frame may retain a nonSendable environment, so a Sendable element never proves Iterator Sendable; Task<Iterator<T>> still rejects.

An Iterator<T> function with real yields acquires the Generator role from its own lexical body. The old analyzer is_generator flag grants no role, and nested function yields do not belong to an outer body. The role uses an independent GENERATOR bit in the existing FunctionIdentity. NoSuspend obligations inspect only their own bit. A synthetic defer helper never inherits its enclosing Generator role. Canonical GENERATOR_YIELD has Unit instruction type and an optional operand matching the actual Iterator element; Unit elements have no SSA payload. The declared result remains Iterator while normal body RETURN completes with Unit, so production differs from end of sequence. The qualified body subset covers real Source, independent Checked decode, specialization/Lowered, VM and execution of actual generated native C, including separate Coro.yield() scheduling and yield () production.

Authenticated owned Cell parameters, nth consumption and lexical loop close enter through an atomic Checked89/Call34 cutover. The fixed combination uses Wire30/Value27/Call34/Program31; the independent current metadata and common Call/Instance layout rules remain mandatory. The Iterator demand action, its four internal wait kinds and private single-consumer storage remain on the sole protocol. Complete retired Value24/26 Domain prefixes reject before accessing new fields. Complete semantic73, semantic74, semantic84, semantic85, semantic86, semantic87 and semantic88 packets reject at the header without allocation. Independent named-field models derive complete new Generator packets and precise role, element, Unit-payload, ref-parameter and reserved-bit refusals without using product writer output as expectations. A generator entry requires a closed Iterator result and transfers each produced owner through the common Call YIELDED state; normal completion returns Unit. Taking production readies the same frame without allocating a wake. Only actual scheduling suspension owns a wake; ordinary outcome take, Task completion and resume cannot consume a produced value. Cancellation releases any untaken owner.

A direct Source call to a real generator declaration becomes GENERATOR_NEW177; ordinary CALL/FUNCTION_REF/GO operations still cannot execute its body. Creation uses the authenticated current view and the sealed Program caller/instruction site to select the complete callee, result and argument count. The same latent certificate and independent provenance receiving preserve specialization identity; creation executes no body and inherits neither its immediate suspension nor its language errors. Each Iterator owns an independent nonmoving Call frame on the original Instance executor and budget. A parked producer does not block an ordinary root return. Releasing the last external owner only publishes a close signal; the common FIFO executor drains cancellation and cleanup iteratively. Instance close drains active producers before retiring code. Terminal Iterators retain only type Arena and Domain storage. An unstarted producer has not registered its defer, so close must not invent cleanup execution. No common Call/Instance fields are added.

Real yields in named nested and anonymous Source functions likewise belong to independent producer bodies. The closure value refers to an ordinary factory, which only creates the producer through the same sealed GENERATOR_NEW site. Calling the closure does not execute the producer body; a named closure rebuilds its self-reference against the factory. Owned constant String values and logical Array snapshots can remain in hidden producer parameters across suspension. Ordinary generic specialization preserves the same type and capture correspondence; mutation of the creator's Array does not change the captured snapshot. Lexical inventory reserves a separate factory for each closure that actually yields, without granting a role from the legacy analyzer flag. External ref captures still reject exactly. Internal views remain unimplemented.

Mutable captures retain their established shared Cell identity rather than becoming value snapshots. GENERATOR_NEW propagates real operand ownership origins to producer parameters. Only a Cell with the complete OWNED origin and OWNED_CAPTURE role can enter the hidden frame. SCOPED, MODULE, UNKNOWN and mixed origins reject; an unbound Cell parameter grants no ownership role. Direct Source ref parameters and external ref captures still reject. Program receiving derives roles again, the authentic Instance factory obtains its resolver from immutable permissions, and frame preparation rechecks that the Cell is unborrowed and not module storage. A public low-level constructor without that resolver cannot invent this authority. Owned parameters create no loan across suspension. Cleanup helpers retain the existing LEXICAL_CLEANUP protocol against their parent frame. Drain precedes code retirement; an escaped yield retains its own owner.

Source hasNext()/next() bind native identity8 from the complete governed declaration; identities6/7 remain reserved for the fixed Map/Set input. They produce ITERATOR_HAS_NEXT178 and ITERATOR_NEXT179: Unit control instructions with one actual Iterator operand and dedicated normal/error successors. INVOKE_RESULT receives bool or the element; Unit has no SSA payload. Both operations MAY_SUSPEND. Factory values carry latent producer Error facts, which consumption reads without making creation immediately throw. One Iterator admits only one bound consumer at a time; self, reentry and second drivers reject without changing the original wait.

The consumer retains an owned lease in its existing Call wait slot. The wake authenticates executor, activation, generation and ticket. hasNext preserves a cached yield; repeated probes do not advance production. next transfers its cached owner exactly once. Demand without a cache only queues the independent producer on the common FIFO executor; a callback never recursively drives a backend. Coro.yield schedules without producing an element or EOS. Terminal delivery follows all producer cleanup. Normal exhaustion or close makes hasNext false and next report the established E0432 panic. Actual producer Error/panic remains observable on later consumption. Consumer cancellation unlinks and requests producer close; final external drop and Instance close use the same drain.

A selected host wake belongs to the current root operation even when an independent producer or Task owns the actual external request. Successful root cancellation immediately revokes that host ticket. A still independent Task wait is selected again by a later poll with a new ticket; an old ticket cannot be accepted before producer cancellation drains. Fully authenticated self-demand is an execution failure and uses the original frame for structured registered cleanup. Wrong Domain/generation/identity remains a protocol rejection. Focused real Source time.sleep, two-level producer Timer waits, normal/cancel/stop/free/drop, forged tickets, self-demand and cyclic second-consumer cases have VM/native and both mixed-direction coverage. This never substitutes for complete external-event, concurrency, FI or safety matrices.

Source nth(index:i64) binds the same governed declaration and produces ITERATOR_NTH180: a Unit control instruction with Iterator and exact i64 operands and dedicated normal/error successors. It discards index produced values from the current position and transfers the next owner. Zero behaves as next; negative indices report E0430 before advancing the producer, and exhaustion during skipping reports E0432. Every discarded owner releases immediately; Unit still counts as one produced value. The same consumer remains bound while the existing FIFO executor advances each production without C recursion. Actual Timers retain their original wait requests. The existing WaitRequest.after_ms word holds a remaining discard count only for internal NTH waits; decrementing it invalidates the old token and never becomes a host Timer duration. Cancellation unlinks before producer cleanup. Errors and panics follow the existing successors, and terminal errors remain repeatably observable.

Source for-in over a built-in Iterator<T> evaluates its receiver once and obtains each owned value through the same canonical hasNext/next operations. Unit bindings have no SSA payload. Loop bindings stay readonly, and a closure captures the value from its own iteration. A real lexical cleanup helper registers before loop entry. Continue retains that registration; break, return, throw, panic and cancellation close through the existing cleanup frontier. Array snapshots and ranges retain their original path without an Iterator helper. Iterator<Unit> loops do not widen ordinary generic T argument domains.

A for-in over a custom value calls iterator() exactly once through ordinary method rules, then uses the same lexical loop on its canonical Iterator result. Nominal READ methods and generic witnesses from declared interfaces retain visibility, complete arguments and defaults, generic proofs, invocation effects and real Source references. A method spelling grants no authority. A ref receiver borrows its original writable path with each selector evaluated once; the ordinary factory return ends that loan, and no value copy recovers write authority. A method that actually yields still cannot retain external ref parameters. A yield in the method's own body installs the same Generator role. Every READ or static generator method exposes one ordinary creation factory while its original body becomes a private Generator entry. Direct calls, bound method values, static method values and declared-interface witnesses select that same public factory. Defaults belong to the factory; the lexical receiver and body locals retain their original method declaration. The factory only creates a parked producer through GENERATOR_NEW; ordinary CALL never executes production. A declared function-level no_suspend constrains creation, not a producer that may wait; parameter obligations retain their actual declared types. Verified custom entries cover ordinary and generator methods, escaping bound values, generic method values, explicit calls, declared-interface witnesses and witness values, static defaults, actual factory waits/Errors and ref factories. Prelude Iterable governance, complete remaining receiver/callable capture and worker contexts, labelled/tuple loop heads and remaining legal protocols are not yet complete. An ordinary user interface is not qualified as built-in Iterable.

Internal ITERATOR_CLOSE181 has one Iterator operand, a Unit result and dedicated normal/error successors. It adds no Source close() method. Close skips ordinary producer execution and uses the common FIFO executor to finish only already registered cleanup admitted to neither throw a language Error nor suspend in the language, then resumes the consumer. Internal WAIT_ITERATOR_CLOSE7 authenticates the complete identity in the existing Call wait slot. Cancellation preserves this join without duplicate enqueue or premature unlink. The operation has no language Error or suspension effect. User defer calls to hasNext/next, time.sleep or Coro.yield, and escaping Errors, retain the E0387/E0392 obligations. Closing an already terminal producer returns Unit without replaying its sticky body Error. Execution failures and panics retain the common exit protocol.

When an ordinary closure factory returns an Iterator or Task, the sole Error CFG keeps invocation escapes separate from the latent Errors carried by the returned value and solves them on the same sealed actual edges. A known empty set is not replaced by an unidentified Error from its physical type; unsafe or unknown sets still reject GO. Creating an unused producer in a Task activation does not reject the producer body's ROOT requirement early. Dropping it cold executes neither its body nor unregistered defer. Actual advancement checks both producer and consumer execution roles before an uncached hasNext/next and before each further advance after an intermediate nth discard. Cached or terminal delivery and internal close execute no ordinary body. For an admitted worker producer, actual inputs are rechecked after fallible frame preparation. The same sealed GENERATOR_NEW latent edge selects its complete context into the existing producer frame invocation field. Nominal worker eligibility cannot substitute for this proof. Cells must still have OWNED_CAPTURE roles, the same Domain, no active loan and no module storage. Precise static consumer-origin ROOT propagation remains incomplete; the runtime defense grants no static qualification.

When an ordinary Call in an authenticated Instance passes a more precise callable to a weaker physical formal of the same shape, the existing weakening relation and complete value/gate admission apply first. Only the actual live caller view may create a separately owned carrier for the unpublished callee frame. The caller value, declaration and effect classification remain unchanged. Promise strengthening, parameter/result/mode changes, malformed values and foreign Instance/Arena values still reject. Failure releases partial ownership before frame publication and preserves OOM/LIMIT. Host start and low-level Calls without an authenticated view still require exact physical types. This representation conversion never substitutes a stronger argument for callee execution permission; fixed/opaque origins and latent worker eligibility still pass the same actual proof.

When weakening in an authenticated Instance receives a private Fn creation origin, it must first reauthenticate the current Program/Effects owner, actual site, target, complete capture binding, and the one-way weakening relation from the original site type to the current carrier type before preserving that origin. Public construction without an origin cannot manufacture a site. The output carrier still uses the destination advertisement and the input remains unchanged. Origin identifies the real environment only: fixed UNKNOWN/ROOT and every original current SSA input still pass the same sealed equations and execution edge, without recovering stronger permission from an address. Relation and identity reads consume actual Call and Domain work; failure publishes no carrier or output and preserves OOM/LIMIT and code-owner cleanup.

Bound struct/Class method values retain their actual receiver environments. Class captures preserve the complete current ROOT/UNKNOWN/KNOWN relation on the same invocation equations. Execution receiving also checks actual module publication; a physical local object cannot erase UNKNOWN or select a historical smaller environment. For a directly allocated local callable Cell whose identity never escapes, its initializer and every write join genuine producers into the same SSA relation. Independent receiving replays every descending cause. Aliased or escaped Cells gain no precise origin from this rule. Original opaque callable promises remain, and actual return origins never strengthen an explicitly unresolved return type. The verified subset includes bound struct/Class receivers, binding after returning a receiver, PHI and parameter transport, and cold creation after Cell rebinding. Complete consumer ROOT, remaining hidden environments and borrowing rules still require independent closure.

These are development inputs for canonical types, bodies, factories, hasNext/next/nth and built-in Iterator loop close, not qualification of complete Generators or Channels. Program receiving still checks actual roles and its owned body proof; ordinary Instance.start/Function binding reject direct generator bodies. Low-level drivers never replace the authenticated factory. The current subset covers real VM/native and both mixed producer/consumer directions, started cleanup, multiple activations and root replacement. complete Iterable/custom protocols and loop heads, remaining hidden environments and internal views, complete wait races/cancellation/GC/code leases, all original FI/budget/safety and platform matrices remain open. No Source close() method is added.

This fixed combination keeps producer and Class discovery in Workspace only. Generator and Iterator origins, complete captured columns, Error bindings and runtime current-input matching consume the same immutable Final role and capture relations. No legacy coverage rank or constructor result grants authority. Earlier focused results describe their original fixed inputs; this receiving combination requires fresh directed verification and grants no complete capability qualification.

### 17.58 Ordinary READ argument expansion for governed library recipes

Admitted integer, Float/Bool/Rune and String methods, plus Array contains/indexOf/join/clear, get/set/push/reserve/withCapacity, pop/shift/unshift/reverse/resize/fill, entries and concat, receive READ arguments through the same authentic SourceCallSyntax, static Tuple expansion and ordered argument worker. Fixed declaration identity, receiver authority, signature and operation contracts remain mandatory. Concrete parameter types in the caller's pool are not reinterpreted as callee generic parameters. The shared indirect and variadic READ argument scopes preserve that type ownership only; it emits no indirect call and grants no Function or loan authority. Original conversions, type/access checks and ordinary recipes produce XIR without AST rewriting or synthetic syntax.

The receiver evaluates first, each spread source evaluates once, ordinary fields preserve static order and zero-field spreads still execute in place. An ordinary Unit argument retains one logical parameter and is never erased because it lacks an SSA payload. Tuple fields provide READ values rather than ref arguments; writable Array receivers retain authentic place/access checks. get, entries and concat preserve the original receiver snapshot when spread arguments may rebind the root. Mutation recipes read the current bound place after arguments complete; fill's omitted end uses that current value's length. concat's variadic READ formal repeats the receiver's already instantiated Array type. The common expander grows its private entry vector with the actual width and charges copies, without pre-evaluating spread sources or reserving the maximum arity. All argument snapshots complete before constructing the candidate result. Existing COW, UTF-8/NUL, nullable and caller-generic semantics remain.

All observation, plan storage and conversion consume the original Source ledger. Complete Checked/Lowered and CTFE closure/type/identity, steps/frame/output and original-budget verification remain. Ordinary Array callbacks may use authentic internal Functions and cleanup under 17.55/17.56; this does not complete unadmitted sort/iterator/pointer members, core intrinsics, ordinary Unit formals, complete library templates or P12. Runtime ordering in a script root grants neither compiler external-state access nor library private variables.

### 17.60 Ordered contextual arguments for Array callbacks

Ordinary READ arguments and Tuple spreads of map/filter/reduce/forEach/find/findIndex/every/some use the common CALL argument plan and retain the receiver snapshot first. map/filter/forEach preserve their existing element-only or element-plus-index shapes; other predicates take one element and reduce takes accumulator and element. Header observation evaluates neither captures nor bodies. A map callback's actual body decides its result without a synthetic generic U or treating a Unit placeholder as a fixed return. reduce obtains initial's type and valid automatic read layers from its authentic field plan while completing the callback value before initial.

Tuple literal fields keep their original syntax, owner and expression plans. Nested spreads receive the corresponding field contexts and evaluate in place; existing Tuple value sources evaluate once and supply authentic projections. The common completion worker consumes the same plans in order. Zero-field spreads retain effects and ordinary Unit retains logical arity. A closure parameter context may leave the result open; final conversion fills only the actual result while preserving parameter modes, the complete callable execution contract and effect/ROOT checks. Uncontextualized or open-result fields retain authentic ROOT join evidence. Original ledgers charge storage, observation, effects and conversion without pre-execution or synthetic AST evaluation.

Mutable local callback captures retain actual Cell/loan, cleanup and CTFE closure authority. Runtime script effects grant neither library private variables nor compiler external-state access. This argument path does not complete all library templates, unadmitted Array members, full resource/performance/safety gates, P12 or322 protection.
<!-- /xr-spec:en -->
