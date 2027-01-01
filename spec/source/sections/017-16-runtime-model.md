---
id: spec.16_runtime_model
order: 017
---

<!-- xr-spec:cn -->
---

## 16. 运行时模型 (Runtime Model)

本节定义运行时语言合同。各后端及具体类型族的当前实现资格见 §17。

### 16.1 值表示

值的机器表示属于实现。标量、struct、tuple、enum、可空值和定长数组可以使用寄存器、展平槽或聚合存储，语言不规定统一的值头、标签宽度或对象大小。静态类型、整数宽度、有符号性、值语义与身份语义在各后端保持一致。

`string`、`Array`、`Map` 和 `Set` 的 backing 可以共享并通过写时复制保持逻辑值独立。共享的物理表示不授予共享可变状态。具体后端与类型族的当前实现资格见 §17。

### 16.2 跨任务的值与身份

跨任务边界保留可复制 Sendable 值的逻辑副本，Sendable class 和同步句柄保持同一身份。值的后续修改互不影响，共享可变身份只能经其同步操作访问。物理复制、写时复制和引用计数带由实现选择，并满足 §16.3.1。当前跨任务实现资格见 §17。

### 16.3 对象生命周期与回收

普通对象由引用计数管理。最后一份强引用释放后销毁对象，并释放其拥有的出边。借用不会延长到 owner 之外。

class 对象、闭包和被捕获的变量可以成环，编译器不拒绝这样的类型。环里的对象互相持有，所以不会释放，它们的字段也不会释放。没有 tracing GC，没有后台收集，任务结束时也不清理。

断开一条引用，环就按普通引用计数释放：把这条引用改成 `Weak<T>`（§16.3.2），把字段设为 `null`，从容器里取出，或提供一个关闭用的方法。文件、连接这类资源不依赖对象释放，用 `defer` 关闭。

#### 16.3.1 引用计数带与执行内永生值

对象的有符号计数区分本地带与共享带。本地带用正数表示引用数，共享带用负数的幅值表示引用数。共享带使用原子 retain/release，本地带使用仅由一个任务访问的快速路径。

计数另保留一个永生值段，由 §16.9.4 的模块常量与字面量发布使用。永生对象的 retain 和 release 立即返回。永生对象始终按非独占值处理，写入须先建立副本，派生副本使用普通计数。

其他任务可观察一个值之前，发布方提升其可达的本地对象，并在已共享子图处停止。提升完成后才能发布。共享值对象不可原地修改。独占拥有一个计数为 −1 的值对象时，可仅将该对象降为 +1 后修改，子对象保持原带。其余修改先建立本地 COW 副本。仍由共享父对象公开持有的子对象不因计数为 −1 自动取得独占修改资格。锁的写回调是例外：回调期间只有一个任务能到达锁里的值，计数为 −1 的值对象可以留在共享带内原地修改，放进去的值先完成提升。

身份对象、驻留缓存和弱引用遵循同一发布不变量。发布一个弱引用时，它指向的对象若仍只属于本任务，也一起提升，因为拿到弱引用的任务可以由它取得对象。共享对象可由任意线程释放。实现可以复制无身份的小值，或将整体独占移交的对象图保持本地，但可观察行为与语言合同一致。提升点见 §16.9.4，当前实现资格见 §17。

#### 16.3.2 弱引用：`Weak<T>`

`Weak<T>` 是 prelude 类，它指向一个对象，但不让这个对象继续存活。`T` 必须是 class（约束 `Class`，§9.2），不能是接口、struct 或可空类型。

| 成员 | 含义 |
|---|---|
| `Weak(target)` | 指向 `target` 的弱引用。它不算对 `target` 的引用。 |
| `upgrade() -> T?` | 对象还在时返回它，返回值是一份普通引用；对象已经释放时返回 `null`。 |

<!-- xr-source:example runtime-weak-reference -->
```xray @id=runtime-weak-reference @run
class Node {
    name: string
    children: Array<Node> = []
    parent: Weak<Node>? = null
    init(name: string) { this.name = name }
    add(child: Node) {
        child.parent = Weak(this)
        this.children.push(child)
    }
}

fn parentOf(node: Node) -> string {
    const parent = node.parent?.upgrade()
    return parent == null ? "none" : parent!.name
}

const leaf = Node("leaf")
fn build() {
    const root = Node("root")
    root.add(leaf)
    print(parentOf(leaf))
}
build()
print(parentOf(leaf))
```
```output
root
none
```
<!-- /xr-source -->

- 最后一份普通引用释放时，对象当场销毁，它的字段随之释放。此后 `upgrade()` 总是返回 `null`，不会指向后来用了同一块内存的对象。
- `Weak<T>` 是普通的值，可以放进变量、字段、容器和闭包，也可以是 `Weak<T>?`。复制后的两份指向同一个对象。
- `T` 是 Sendable 时 `Weak<T>` 也是，可以传给其他任务。一个任务调用 `upgrade()`、另一个任务同时释放最后一份引用时，`upgrade()` 或者返回对象并使它继续存活，或者返回 `null`。

### 16.4 协程调度

- **并行**：协程可能在多个 OS 线程上并行运行，并可能在两个挂起点之间换到另一个线程；§16.9 的边 12 保证迁移前后的顺序。
- **协作式**：只在挂起点切换，不强制抢占；不含挂起点的循环会一直占用当前线程，也不响应取消（§10.1、§10.4）。
- **让出**：运行时可以在任何挂起点让出，包括本可立即完成的 Channel、I/O 与计时器操作；一个任务连续执行大量这类操作时，会暂时让给其它任务。
- **阻塞调用**：在 hosted 目标上，调用会阻塞 OS 线程的外部 C 函数或阻塞式系统调用时，同一线程上排队的其它协程转到别的线程继续运行。阻塞调用本身不是挂起点，期间不响应取消。为阻塞调用另开的线程有上限：达到上限时其它任务排队等待，持续得不到线程时程序以 `E0704` 结束，并列出正在阻塞的调用。调用返回后，任务在原线程上继续运行。freestanding 目标不提供这项保证。
- **系统拒绝新线程**：系统可能限制进程、用户或容器的线程数。建不起线程时运行时不断重试，普通任务由已有的线程执行，所以没有阻塞的普通任务仍能完成。`go(pinned)` 的任务、网络等待和域名查询要有自己的线程才能继续，它们等到线程建起来为止；程序因此持续没有进展时以 `E0708` 结束，并列出等待线程的工作和正在阻塞的调用。嵌入运行时不结束宿主进程，只继续重试。
- **长计算**：多个 worker 时，一个不让出的计算长时间占住 worker 而其它任务在等待，运行时可以另开线程运行这些任务。这只缓解等待：长计算本身仍不让出、不响应取消，程序不得依赖这项行为。
- **公平性**：调度顺序不暴露用户级优先级；程序不得依赖任务的启动顺序或完成顺序。
- **栈**：只有可能挂起的函数保存跨挂起点的状态；不挂起的调用使用普通调用栈，深递归受其容量限制。hosted 目标上每个任务的普通调用至少有 8 MiB 栈；Linux 的主线程跟随系统栈限制，低于 8 MiB 时启动打印警告。栈溢出打印 `stack overflow` 诊断与调用栈，然后以失败状态结束程序；它不展开，不可捕获。freestanding 目标的栈由目标清单给出。

### 16.5 进程与环境

进程自身的信息、环境变量和子进程都在 `os` 模块中（需 `import os`），没有全局的 `process` 对象。完整类型及操作族的当前实现资格见 §17。

> **命名约定**：`os.*` 使用 xray 的 camelCase 名称（`os.args()` / `os.env(name)` / `os.cwd()` / `os.pid()`），不沿用 POSIX 或 Node.js 的名称。

- **主机文本**：参数和环境变量的值来自主机，不保证是 UTF-8。`os.args()`、`os.env(name)` 和 `os.environment()` 遇到无效文本时抛出 `Utf8Error`；`os.argsBytes()` 和 `os.envBytes(name)` 返回原始字节。`os.args()` 不包含程序名。
- **启动程序**：`os.run(program, args)` 等待程序结束并返回 `Output`；`os.start(program, args)` 立即返回 `Process`；`os.startDetached` 启动的程序在本程序结束后继续运行。参数按原样传给程序，不经过 shell。需要 shell 语法时使用 `os.runShell(command)`，外部输入不应拼进命令。
- **查找程序**：不含分隔符的程序名只在子进程得到的 `PATH` 里查找，并跳过不是绝对路径的项。`env` 给出 `PATH` 时就用它，否则用本程序的。当前目录里的程序要写成 `./name`。其他相对路径从本程序的当前目录算起，不受 `cwd` 影响。Windows 在没有扩展名的名字后面加 `.exe`。
- **失败**：程序无法启动时抛出 `ProcessError`。程序启动后以非零码结束不是错误，由 `ExitStatus` 表示。
- **输出**：`Output` 的 `stdout` 和 `stderr` 是字节，各自最多保留 `maxOutputBytes` 字节，并用 `stdoutTruncated` / `stderrTruncated` 报告是否截断；`text()` / `errorText()` 校验 UTF-8。
- **生命周期**：`os.start` 启动的子进程在本程序结束时一并停止。等待子进程和读写管道是挂起点，不占用 worker。

<!-- xr-source:example runtime-child-processes -->
```xray @id=runtime-child-processes @check
import os
import path

const build = try! os.run("make", ["all"], cwd: path.Path("build"))
print(build.status().isSuccess())

const child = try! os.start("sleep", ["1"])
child.kill()
child.wait()
```
<!-- /xr-source -->

详见 `stdlib/os/`。

### 16.6 Panic 运行时

运行时只有一个 panic 致命出口。VM 与原生代码在故障点按 §8.2 打印诊断并结束进程。运行时不搜索处理器，不展开栈，也不执行尚未运行的清理。

### 16.7 值返回错误通道运行时

`throw <enum>` 交付业务错误值并返回错误状态。调用方按签名选择处理或向上传播。运行时状态只有 0（成功）、1（业务错误）和 2（取消）。取消由挂起点送达，不能由 `catch` 捕获。

### 16.8 绑定释放与临时值生命周期

所有离开作用域的路径先按 LIFO 执行该作用域的 `defer`，再按声明的逆序释放仍拥有值的局部绑定。已交出所有权的绑定不再释放原值。赋值在新值安装后释放被替换的旧值。

所有权可在拥有式存储、消费参数、返回、逃逸捕获、`go` 或发送处交出。编译器可在每条路径的最后一次拥有式使用处隐式移动，结果与显式 `move` 相同。只有部分路径交出时，其余路径仍在作用域退出时释放。不含可达身份的纯值在最后一次使用后可提前释放。class、同步句柄、Channel、Task、资源和函数值等可达身份保持上述可观察释放时机，未知泛型保守按含身份处理。

临时值在完整语句结束时释放，已经转移的除外。READ 和 `ref` 参数是借用，由原 owner 管理释放。消费参数在函数入口成为局部拥有式绑定，捕获随闭包环境存活，任务参数由任务拥有。最后一份强引用释放时进入普通 RC 销毁路径，环的边界见 §16.3。

`defer` 覆盖正常退出、返回、循环转移、错误传播、取消。取消在清理期间屏蔽；清理体可以挂起，生成器的清理体除外（§4.9）。本节释放优化的当前实现资格见 §17。语言没有用户定义的析构或 `Drop` 回调。标准库的资源句柄，以及用户以 C 释放函数包装的资源，由运行时在最后一个引用释放时关闭；这是运行时内部的类型析构，不运行 Xray 代码。句柄在引用环中时，于任务结束、回收域断环后关闭；在共享带上时，由最后释放它的任务在其线程上关闭。需要按顺序清理或取得关闭失败结果时，使用 `defer` 与显式 `close()`。资源句柄的当前实现资格见 §17。

### 16.9 并发内存模型

本节定义两个执行体对同一内存位置的访问何时是**有序的**。§10.9 的 `Ordering` 枚举只描述单个原子操作，不足以推导程序行为；能推导的是本节。

#### 16.9.1 基本定义

**执行体 (execution agent)**：协程与 OS 线程都是执行体。一个协程在其生命周期内可能被 work-stealing 调度器搬到不同的 worker 线程上，它仍然是同一个执行体（见边 12）。

**sequenced-before**：单个执行体内部的求值全序，由 §3.0 求值顺序给出。§3.0 不留未指定顺序，因此这个关系是全序而非偏序。

**synchronizes-with**：由 §16.9.2 的同步边表给出。**该表是穷举的**：表中没有的运行时行为不建立 synchronizes-with。

**happens-before**：(sequenced-before ∪ synchronizes-with) 的传递闭包。

**冲突访问**：两个执行体对同一内存位置的访问，其中至少一个是写。

**数据竞争 (data race)**：一对冲突访问，二者之间**不存在**任一方向的 happens-before，且二者**不都是**同一原子对象上的原子操作。

引用计数的更新本身就是内存访问：非原子 RC 上的并发 retain/release 是数据竞争，其后果是内存损坏而不仅仅是数值错误。RC 提升规则见 §16.9.4。

#### 16.9.2 同步边（穷举）

| # | 边 | 建立的关系 |
|--:|---|---|
| 1 | Channel send → recv | 第 k 次成功 `send(v)` **之前**发生的一切，happens-before 接收到 v 的那次 `recv` / `recvOr` / `tryRecv` / `for-in` 迭代**之后**发生的一切。有缓冲与无缓冲同规则 |
| 2 | Channel recv → 后续 send（容量边） | 容量为 N 的 channel 上，第 k 次 `recv` 完成 happens-before 第 (k + N) 次 `send` 完成。这条边是把 `Channel(N)` 当信号量/限流器使用的正确性基础 |
| 3 | Channel close | `close()` 之前发生的一切，happens-before 任何观测到 `Recv.Closed` 或 `isClosed() == true` 之后发生的一切 |
| 4 | `go` 启动 | `go expr` 处对实参、capture values 与 `move` 转移的求值，happens-before 协程体的第一条语句 |
| 5 | Task 完成 → 终态观察 | 任务体的最后一个动作，happens-before 等待者通过 `await t`、`awaitResult()` 或 `poll()` 成功观察到该终态后的操作；`poll()` 返回 `null` 不建立这条完成边，也不驱动子任务 |
| 6 | scope 退出 | scope 内全部子任务的完成，happens-before scope 块之后的语句。`Task.all` / `Task.first` / `Task.firstSuccess` 对它们实际观察到的每个终态建立第 5 条边；返回时仍在运行的余任务不建立边 |
| 7 | 模块 `const` 发布 | 顶层 `const` 的初始化与发布，happens-before 任何执行体对该绑定的首次读取 |
| 8 | Atomic release / acquire | `store(v, Release)` synchronizes-with 读到 v 的 `load(Acquire)`；RMW 构成 release sequence；`SeqCst` 操作另外参与一个单一全序。`AcquireRelease` 同时具备两侧 |
| 9 | 协程域锁 | `sync.Mutex` / `sync.RwLock`：一次 unlock synchronizes-with 后续成功的 lock |
| 10 | OS 线程域原语 | `sys.OsMutex` / `sys.OsRwLock` / `sys.OsCondvar` / `sys.OsBarrier`：同上；`sys.OsOnce` 的初始化 happens-before 所有观测到其已完成的调用 |
| 11 | `sys.Thread` | `spawn` 之前发生的一切 happens-before 线程体；线程体 happens-before `join` 返回之后 |
| 12 | 协程迁移 | 协程在 worker A 上挂起、在 worker B 上恢复：挂起前发生的一切 happens-before 恢复后发生的一切。这条边由运行时保证，用户代码看不见它，但**没有它，work-stealing 下的任何顺序推理都不成立** |
| 13 | `select` | 被选中的分支建立其对应 channel 操作的边（第 1 / 2 / 3 条） |

#### 16.9.3 非边（穷举地否定）

以下行为**不**建立 happens-before，不得用于同步：

- `Task.yieldNow()`：它是调度让出点，不是同步点。
- `Ordering.Relaxed` 的原子操作：保证该位置的访问不撕裂，不建立与其他位置的顺序关系。
- 对象回收 / RC 归零：回收点虽然精确（§16.8），但不建立跨执行体的顺序关系，因此不能用来承载同步语义。
- sysmon 心跳与任务的取消标记。
- 时间：`time.sleep` 与任何超时到期都不建立顺序关系。

#### 16.9.4 引用计数提升点

发布方在其他任务可观察之前完成可达本地对象的提升，已共享子图直接复用。共享可变身份在后续安装新值时也保持该不变量。计数带与独占修改规则见 §16.3.1。

| 提升点 | 发布边界 |
|--|--|
| `go` 实参与捕获 | 任务开始执行前 |
| Channel 发送，包括 `select` 发送分支 | 接收方可观察前 |
| Task / scope 结果 | 终态结果发布前 |
| 同步容器 | 新值对其他任务可见前；Mutex / RwLock 在释放锁之前 |
| 模块 `const` 与字面量 | 发布时把值语义部分标为本次执行内永生 |
| `provide` 提供给 ContextKey 的值 | 提供给任务前 |
| 继承到另一条 OS 线程的绑定（钉住任务、`sys.Thread` 及其子任务） | 子方启动前 |
| `Context` 快照链上的 key 与值 | 快照作为值发布时，随快照一起 |
| `sys.Thread` 体与 `CFn` 可达值 | 线程或外部回调可访问前 |

模块常量与字面量在发布时由同一次遍历完成提升与永生标记。标记沿值语义的拥有边传播，在 class 对象和同步句柄处停止，这些对象继续使用普通计数。模块 `var` 的发布不启用永生标记。每次执行登记自己的永生对象，执行结束时由该执行的模块状态统一释放并退还计费。执行中途的模块卸载与热重载不在此规则范围内。

这些规则不授予裸指针额外权限，§16.9.5 的安全边界继续适用。当前各发布入口的实现资格见 §17。

#### 16.9.5 数据竞争自由的保证与边界

**定理（安全子集的 DRF）**：不含 `unsafe` 块、且不使用下方"逃逸口"能力的程序，不存在数据竞争；其行为等价于某个顺序一致（sequentially consistent）的交错执行。这就是 SC-DRF：在安全子集里可以按"语句交错"来推理，不需要理解本节的 happens-before 细节。

**逃逸口（穷举）**：以下能力可以引入数据竞争。它们的后果是**实现定义的，可能包含内存损坏**，证明责任在使用者：

- `unsafe` 块内的一切原始内存访问，包括经 `unsafe fn` 和外部函数进行的访问
- `Array.mutPtr()` 产生的可写原始指针（指针作为**实参**跨协程边界时不经过值发布检查）
- `mem.volatileLoad` / `volatileStore` / `pageAlloc`
- `sys.Thread` 的线程体
- `CFn` C 回调体（可在任意线程被调用）

> 这是本语言"编译期消除数据竞争"这一说法的**准确形式**：它是一个带明确边界的定理，不是无条件断言。缩小逃逸口清单是语言演进的目标之一；每次缩小都必须同时给出该能力被纳入保证的机制。

#### 16.9.6 对编译器的约束

同步边不只是运行时承诺，它同时约束优化。当边的强度由运行期 `Ordering` 实参决定时，优化须按该操作可能承载的**最强**边处理，即 fail-closed 上界。

由此得到一条对所有 pass 的硬性规则：**别名不相交不构成重排许可**。两个内存操作即使已证明不相交，也不得跨越建立同步边或可挂起的操作移动。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 16. Runtime Model

This section defines runtime language contracts. Current qualification of each backend and type family is specified in §17.

### 16.1 Value Representation

Machine representation is implementation-defined. Scalars, structs, tuples, enums, nullable values and fixed arrays may use registers, flattened slots or aggregate storage. The language specifies no universal value header, tag width or object size. Static types, integer widths, signedness, value semantics and identity semantics remain consistent across backends.

The backing of `string`, `Array`, `Map` and `Set` may be shared with copy-on-write preserving independent logical values. Shared physical representation grants no shared mutable state. Current backend and type-family qualification is specified in §17.

### 16.2 Values and Identities Across Tasks

A cross-task boundary preserves logical copies of copyable Sendable values, while Sendable classes and synchronization handles retain identity. Subsequent value mutations are independent, and shared mutable identities are accessed through synchronized operations. Physical copying, copy-on-write and reference-count bands are implementation choices subject to §16.3.1. Current cross-task qualification is specified in §17.

### 16.3 Object Lifetime and Reclamation

Reference counting manages ordinary objects. Releasing the final strong reference destroys the object and releases its owned outgoing edges. A loan cannot outlive its owner.

Objects of classes, closures and captured variables can form a cycle, and the compiler does not refuse such types. The objects of a cycle hold each other, so neither they nor their fields are released. There is no tracing GC and no collection in the background, and the end of a task cleans nothing up.

Once one reference is gone, ordinary reference counting releases the cycle: make that reference a `Weak<T>` (§16.3.2), set the field to `null`, take the object out of its container, or offer a method that closes the group. Resources such as files and connections do not wait for an object to be released: close them in a `defer`.

#### 16.3.1 Reference-Count Bands and Execution-Lifetime Immortal Values

A signed object count distinguishes local and shared bands. Positive counts encode local references, and the magnitude of a negative count encodes shared references. The shared band uses atomic retain/release, and the local band uses a fast path accessed by one task.

The count also reserves an immortal value band for publication of module constants and literals under §16.9.4. Retain and release return immediately for immortal objects. An immortal object always follows the nonexclusive value rules. A write first creates a copy, which uses ordinary counting.

Before another task can observe a value, the publisher promotes reachable local objects, stopping at already-shared subgraphs. Publication follows completed promotion. Shared value objects are immutable. An exclusively owned value object with count −1 may be demoted to +1 for mutation, leaving its children in their existing bands. Other mutations first create a local COW copy. A child still publicly owned by a shared parent gains no exclusive mutation permission solely from a count of −1. The writing callback of a lock is an exception: only one task can reach the value in the lock while the callback runs, so a value object with count −1 may be mutated in place and stay in the shared band, and a value is promoted before it is put in.

Identity objects, intern caches and weak references obey the same publication invariant. When a weak reference is published, the object that it names is promoted with it if it still belongs to this task alone, because a task that has the reference can get the object from it. Shared objects may be released on any thread. An implementation may copy identity-free small values or keep a wholly exclusive transferred graph local, while preserving the observable language contract. Promotion points are specified in §16.9.4, and current qualification in §17.

#### 16.3.2 Weak References: `Weak<T>`

`Weak<T>` is a prelude class. It names an object without keeping it alive. `T` has to be a class (the constraint `Class`, §9.2), not an interface, a struct or a nullable type.

| Member | Meaning |
|---|---|
| `Weak(target)` | A weak reference to `target`. It does not count as a reference to it. |
| `upgrade() -> T?` | The object, as an ordinary reference, while the object exists; `null` once it has been released. |

<!-- xr-source:example runtime-weak-reference -->
```xray @id=runtime-weak-reference @run
class Node {
    name: string
    children: Array<Node> = []
    parent: Weak<Node>? = null
    init(name: string) { this.name = name }
    add(child: Node) {
        child.parent = Weak(this)
        this.children.push(child)
    }
}

fn parentOf(node: Node) -> string {
    const parent = node.parent?.upgrade()
    return parent == null ? "none" : parent!.name
}

const leaf = Node("leaf")
fn build() {
    const root = Node("root")
    root.add(leaf)
    print(parentOf(leaf))
}
build()
print(parentOf(leaf))
```
```output
root
none
```
<!-- /xr-source -->

- When the last ordinary reference goes, the object is destroyed there and then, and its fields are released. From then on `upgrade()` returns `null`; it never names an object that took the same memory later.
- A `Weak<T>` is an ordinary value. It can stand in a variable, a field, a container and a closure, and it can be a `Weak<T>?`. Two copies name the same object.
- A `Weak<T>` is Sendable when `T` is, and can then be passed to another task. When one task calls `upgrade()` while another releases the last reference, `upgrade()` either returns the object and keeps it alive, or returns `null`.

### 16.4 Coroutine Scheduling

- **Parallelism**: coroutines may run in parallel on several OS threads and may move to another thread between two suspension points; edge 12 of §16.9 orders everything across such a move.
- **Cooperative**: switches happen only at suspension points and nothing is preempted; a loop without a suspension point keeps its thread and does not observe cancellation (§10.1, §10.4).
- **Yielding**: the runtime may yield at any suspension point, including Channel, I/O and timer operations that could complete immediately; a task that performs many such operations in a row is temporarily set aside for other tasks.
- **Blocking calls**: on hosted targets, while an external C function or blocking system call blocks an OS thread, the other coroutines queued on that thread continue on another thread. The blocking call itself is not a suspension point and does not observe cancellation meanwhile. Threads opened for blocking calls have a limit: at the limit other tasks queue, and when they keep finding no thread the program ends with `E0704` and lists the blocking calls in flight. When the call returns, the task continues on the original thread. Freestanding targets do not provide this guarantee.
- **Refused threads**: a system may limit the threads of a process, a user or a container. When a thread cannot be started, the runtime keeps trying, and the threads it has run the ordinary tasks, so ordinary tasks that do not block still finish. A `go(pinned)` task, a wait for the network and a name lookup need a thread of their own to go on and wait until it starts; when the program makes no progress for that reason for some time, it ends with `E0708` and lists the work that waits for a thread and the blocking calls in flight. An embedded runtime does not end the process of its host and only keeps trying.
- **Long computations**: with several workers, when a computation that does not yield holds a worker for a long time while other tasks wait, the runtime may run those tasks on an extra thread. This only relieves the wait: the computation itself still does not yield or observe cancellation, and programs must not rely on this behavior.
- **Fairness**: scheduling order exposes no user-level priorities; programs must not rely on the order in which tasks start or finish.
- **Stack**: only functions that may suspend keep state across a suspension point; non-suspending calls use the ordinary call stack, so deep recursion is bounded by its capacity. On hosted targets every task's ordinary calls have at least 8 MiB of stack; the Linux main thread follows the system stack limit and warns at startup when that is below 8 MiB. A stack overflow prints a `stack overflow` diagnostic and the call stack, then ends the program with a failure status; it does not unwind and cannot be caught. On freestanding targets the target manifest gives the stack.

### 16.5 Processes and Environment

Information about the process itself, environment variables and child processes belong to the `os` module (requires `import os`). There is no global `process` object. Current implementation qualification of complete type and operation families is specified in §17.

> **Naming convention**: `os.*` uses Xray's camelCase names (`os.args()` / `os.env(name)` / `os.cwd()` / `os.pid()`) and follows neither POSIX nor Node.js names.

- **Host text**: arguments and environment values come from the host and need not be UTF-8. `os.args()`, `os.env(name)` and `os.environment()` throw `Utf8Error` for invalid text; `os.argsBytes()` and `os.envBytes(name)` return the original bytes. `os.args()` does not include the program name.
- **Starting programs**: `os.run(program, args)` waits for the end and returns an `Output`; `os.start(program, args)` returns a `Process` at once; a program started by `os.startDetached` goes on after this program ends. Arguments reach the program unchanged, without a shell. Use `os.runShell(command)` for shell syntax, and do not build the command from outside input.
- **Finding the program**: a program name without a separator is looked up only in the `PATH` that the child gets, and entries that are not absolute are skipped. A `PATH` in `env` decides; without one it is the `PATH` of this program. A program in the current directory is written `./name`. Any other relative path starts from the current directory of this program, whatever `cwd` says. Windows adds `.exe` to a name without an extension.
- **Failures**: a program that cannot be started throws a `ProcessError`. A program that started and ended with a nonzero code is not an error; its `ExitStatus` reports it.
- **Output**: `stdout` and `stderr` of an `Output` are bytes. Each keeps at most `maxOutputBytes` bytes, and `stdoutTruncated` / `stderrTruncated` report a cut; `text()` / `errorText()` validate UTF-8.
- **Lifetime**: a child started by `os.start` is stopped when this program ends. Waiting for a child and reading or writing a pipe are suspension points and do not hold a worker.

<!-- xr-source:example runtime-child-processes -->
```xray @id=runtime-child-processes @check
import os
import path

const build = try! os.run("make", ["all"], cwd: path.Path("build"))
print(build.status().isSuccess())

const child = try! os.start("sleep", ["1"])
child.kill()
child.wait()
```
<!-- /xr-source -->

See `stdlib/os/` for details.

### 16.6 Panic Runtime

The runtime has one fatal panic exit. At the fault, VM and native code report the diagnostic specified in §8.2 and terminate the process. The runtime does not search for handlers, unwind the stack or run pending cleanups.

### 16.7 Value-return Error Channel Runtime

`throw <enum>` delivers the business-error value and returns an error status. The caller handles or propagates it according to the signature. The only runtime statuses are 0 (success), 1 (business error) and 2 (cancellation). Suspension points deliver cancellation. A `catch` clause cannot intercept it.

### 16.8 Binding Release and Temporary Lifetimes

Every scope-exit path first runs that scope's `defer` bodies in LIFO order, then releases still-owning local bindings in reverse declaration order. A binding that transferred ownership no longer releases the transferred value. Assignment installs the new value before releasing the replaced value.

Ownership can transfer into owning storage, a consuming parameter, a return, an escaping capture, `go` or a send. The compiler may move implicitly at the last owning use on every path, with the same result as explicit `move`. When only some paths transfer ownership, the remaining paths release at scope exit. Values with no reachable identity may be released after their last use. Reachable identities such as classes, synchronization handles, Channels, Tasks, resources and function values preserve the observable release timing above. Unknown generics conservatively count as containing identity.

Temporaries are released at the end of the complete statement unless transferred. READ and `ref` parameters are loans whose original owners manage release. A consuming parameter becomes an owning local at function entry, captures live with the closure environment, and task arguments are owned by the task. Releasing the final strong reference starts ordinary RC destruction, with cycle boundaries specified in §16.3.

`defer` covers normal exit, return, loop transfers, error propagation and cancellation. Cancellation is masked during cleanup. A cleanup body may suspend, except in a generator (§4.9). Qualification of the release optimizations in this section is specified in §17. The language has no user-defined destructor or `Drop` callback. Standard-library resource handles, and resources a user wraps with a C release function, are closed by the runtime when their last reference is released; this is a runtime-internal type destructor and runs no Xray code. A handle inside a reference cycle closes when its task ends and the reclamation domain breaks the cycle; a handle in the shared band closes on the thread of the task that releases it last. Cleanup that must run in order, or that needs the result of closing, uses `defer` with an explicit `close()`. Current qualification of resource handles is specified in §17.

### 16.9 Concurrency Memory Model

This section defines when accesses by two execution agents to the same memory location are **ordered**. The `Ordering` enum in §10.9 describes one atomic operation; it is not enough to derive program behaviour. This section is.

#### 16.9.1 Basic definitions

**Execution agent**: coroutines and OS threads are both execution agents. A coroutine may be moved between worker threads by the work-stealing scheduler during its lifetime and remains the same agent (see edge 12).

**Sequenced-before**: the total order of evaluation within one agent, given by §3.0 Evaluation Order. Because §3.0 leaves no order unspecified, this relation is total rather than partial.

**Synchronizes-with**: given by the edge table in §16.9.2. **That table is exhaustive**: no runtime behaviour outside it establishes synchronizes-with.

**Happens-before**: the transitive closure of (sequenced-before ∪ synchronizes-with).

**Conflicting accesses**: accesses by two agents to the same memory location, at least one of which is a write.

**Data race**: a pair of conflicting accesses with **no** happens-before between them in either direction, where the two are **not both** atomic operations on the same atomic object.

Reference-count updates are themselves memory accesses: concurrent retain/release on a non-atomic RC is a data race whose consequence is memory corruption, not merely a wrong number. The promotion rules are in §16.9.4.

#### 16.9.2 Synchronisation edges (exhaustive)

| # | Edge | Relation established |
|--:|---|---|
| 1 | Channel send → recv | Everything sequenced **before** the k-th successful `send(v)` happens-before everything sequenced **after** the `recv` / `recvOr` / `tryRecv` / `for-in` iteration that receives v. Buffered and unbuffered channels follow the same rule |
| 2 | Channel recv → later send (capacity edge) | On a channel of capacity N, completion of the k-th `recv` happens-before completion of the (k + N)-th `send`. This edge is what makes `Channel(N)` correct as a semaphore or rate limiter |
| 3 | Channel close | Everything before `close()` happens-before everything after any observation of `Recv.Closed` or `isClosed() == true` |
| 4 | `go` spawn | Evaluation of the arguments, capture values and `move` transfers at the `go expr` happens-before the first statement of the coroutine body |
| 5 | Task completion → terminal observation | The task body's last action happens-before operations after a waiter successfully observes that terminal outcome through `await t`, `awaitResult()`, or `poll()`; a `null` poll establishes no completion edge and does not drive the child |
| 6 | scope exit | Completion of every child task in a scope happens-before the statements after the scope block. `Task.all` / `Task.first` / `Task.firstSuccess` establish edge 5 for every terminal outcome they actually observe; remaining tasks still running when they return establish no edge |
| 7 | Module `const` publication | Initialization and publication of a top-level `const` happens-before any agent's first read of that binding |
| 8 | Atomic release / acquire | `store(v, Release)` synchronizes-with the `load(Acquire)` that reads v; RMWs form a release sequence; `SeqCst` operations additionally participate in one single total order. `AcquireRelease` carries both sides |
| 9 | Coroutine-domain locks | `sync.Mutex` / `sync.RwLock`: an unlock synchronizes-with a later successful lock |
| 10 | OS-thread-domain primitives | `sys.OsMutex` / `sys.OsRwLock` / `sys.OsCondvar` / `sys.OsBarrier`: as above; a `sys.OsOnce` initialisation happens-before every call that observes it as complete |
| 11 | `sys.Thread` | Everything before `spawn` happens-before the thread body; the thread body happens-before everything after `join` returns |
| 12 | Coroutine migration | A coroutine suspended on worker A and resumed on worker B: everything before the suspension happens-before everything after the resumption. The runtime guarantees this edge; user code never names it, but **without it no ordering argument holds under work-stealing at all** |
| 13 | `select` | The selected arm establishes the edge of its channel operation (edges 1 / 2 / 3) |

#### 16.9.3 Non-edges (exhaustively denied)

The following establish **no** happens-before and must not be used to synchronise:

- `Task.yieldNow()`: a scheduling yield point, not a synchronisation point.
- Atomic operations with `Ordering.Relaxed`: they keep that location's accesses from tearing; they order nothing with respect to other locations.
- Object reclamation or an RC reaching zero establishes no synchronization edge. The release timing in §16.8 therefore cannot carry a cross-agent ordering relation.
- The sysmon heartbeat and the cancellation flag of a task.
- Time: neither `time.sleep` nor any timeout expiry establishes ordering.

#### 16.9.4 Reference-Count Promotion Points

The publisher promotes reachable local objects before another task can observe them, reusing already-shared subgraphs. Shared mutable identities preserve this invariant when installing new values later. Count bands and exclusive mutation follow §16.3.1.

| Promotion point | Publication boundary |
|--|--|
| `go` arguments and captures | Before the task begins execution |
| Channel sends, including `select` send arms | Before the receiver can observe the value |
| Task / scope results | Before publication of the terminal result |
| Synchronized containers | Before another task can observe the new value; for Mutex / RwLock, before the lock is released |
| Module `const` and literals | Mark the value-semantics portion immortal for this execution at publication |
| Values provided to a ContextKey by `provide` | Before provision to the task |
| Bindings inherited by a child on another OS thread (a pinned task, a `sys.Thread`, or a child of either) | Before the child starts |
| Keys and values on a `Context` snapshot's chain | With the snapshot, when it is published as a value |
| Reachable values of `sys.Thread` bodies and `CFn` callbacks | Before access by the thread or external callback |

Publication of a module constant or literal performs promotion and immortal marking in one traversal. The mark follows owned value-semantics edges and stops at class objects and synchronization handles, which continue to use ordinary counting. Publication of a module `var` does not enable immortal marking. Each execution registers its own immortal objects. Its module state releases them and refunds their allocation charges at execution end. Module unloading and hot reload during an execution are outside this rule's scope.

These rules grant no additional raw-pointer permission. The safety boundary in §16.9.5 continues to apply. Current qualification of each publication entry point is specified in §17.

#### 16.9.5 The data-race-freedom guarantee and its boundary

**Theorem (DRF for the safe subset)**: a program containing no `unsafe` block and using none of the escape hatches below has no data race, and its behaviour is equivalent to some sequentially consistent interleaving. That is SC-DRF: inside the safe subset you may reason in terms of interleaved statements and never need the happens-before detail in this section.

**Escape hatches (exhaustive)**: the following capabilities can introduce a data race. Their consequences are **implementation-defined and may include memory corruption**; the proof obligation is the user's:

- Any raw memory access inside an `unsafe` block, including one made through an `unsafe fn` or a foreign function
- The writable raw pointer from `Array.mutPtr()` (as an **argument** a pointer crosses a coroutine boundary without passing through value-publication checking)
- `mem.volatileLoad` / `volatileStore` / `pageAlloc`
- The body of a `sys.Thread`
- The body of a `CFn` C callback (which may be invoked on any thread)

> This is the **precise form** of the claim that xray eliminates data races at compile time: a theorem with a stated boundary, not an unconditional assertion. Shrinking the escape-hatch list is a goal of the language's evolution, and each shrink must come with the mechanism that brings that capability inside the guarantee.

#### 16.9.6 Obligations on the compiler

A synchronisation edge is not only a runtime promise; it also constrains optimisation. Where the edge's strength is chosen at run time by an `Ordering` argument, optimisation must assume the **strongest** edge that operation can carry, a fail-closed upper bound.

From this follows one hard rule for every pass: **alias disjointness is not a licence to reorder**. Two memory operations must not be moved across an operation that establishes a synchronisation edge or that may suspend, even when they are proven disjoint.
<!-- /xr-spec:en -->
