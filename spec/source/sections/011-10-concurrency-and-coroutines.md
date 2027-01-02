---
id: spec.10_concurrency_and_coroutines
order: 011
---

<!-- xr-spec:cn -->
---

## 10. 并发与协程 (Concurrency)

xray 的并发是**协程 (goroutine 风格) + Channel + 强静态约束**。设计目标：让 `go worker(args)` 与普通调用具有同一套显式参数和所有权边界，同时在语言的安全子集内**编译期保证不发生数据竞争**——这条保证的精确形式、它的边界，以及本节各构造建立的同步边，定义在 §16.9。

### 10.1 协程模型

| 维度 | 语言保证 |
|--|--|
| 函数着色 | 无。具名函数不写 `async` / `suspend`；编译器从函数体推导它能否挂起。只有函数类型、接口方法和可以覆写的方法才声明 `suspend`（§2.8、§5.2.11）。普通调用的合法性不依赖这个推导，只在要求不挂起的位置检查它 |
| 调度 | 协作式：只在挂起点（`await`、Channel、`select`、`Task.yieldNow()`、sleep、IO）切换；不保证抢占，循环后向跳转既不是让出点也不是取消检查点 |
| 并行 | 协程可能在多个 OS 线程上并行运行（M:N），也可能在两个挂起点之间换到另一个线程；程序不得依赖单线程执行顺序 |
| 栈模型 | 无栈：只有可能挂起的函数保存跨挂起点存活的状态，其余函数按普通调用执行；不能跨 C 回调挂起，`CFn` 回调从不挂起（§2.8） |

函数类型默认同步，调用可能挂起时写 `suspend fn`（§2.8）。不含挂起点的长循环不会把 CPU 让给同一线程上的其他协程，也不响应取消；需要时调用 `Task.checkpoint()` 或检查 `Task.isCancelled()`（§10.4、§10.10）。多个 worker 时，一个长计算占住 worker 而其它任务在等待，运行时可以另开线程运行它们（§16.4），程序不得依赖这一点。worker 线程数、帧布局和创建开销属于实现，本规范不作承诺。

经接口的调用按接口方法的声明处理，经父类引用的调用按父类方法处理：接口方法没有写 `suspend`，或者父类方法的函数体不挂起也没有写 `suspend` 时，这次调用从不挂起。实现和覆写在自己的定义处接受检查，因此增加一个实现不会改变别处调用的性质。规则见 [执行模型 §3.2](spec/source/accepted/335-coroutine-execution-and-scheduler-cn.md#32-动态派发的挂起推导c2)。

### 10.2 `go` — 启动协程

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-01 -->
```ebnf
GoExpr    ::= 'go' GoOptions? CallExpr
GoOptions ::= '(' GoOption (',' GoOption)* ')'
GoOption ::= 'name' ':' StringLiteral | 'main' | 'background' | 'pinned'
```
<!-- /xr-source -->

`go` 是**表达式**，返回 `Task<T, E>` 句柄。它只接受调用表达式；内联逻辑必须写成被立即调用的 lambda：

<!-- xr-source:example coro-go-forms -->
```xray @id=coro-go-forms @check
fn worker(id: i64, out: Sender<i64>) { _ = out.send(id) }
fn compute() -> i64 { return 42 }

const (channel, results) = Channel<i64>(2)
var payload = [21]

// 形式 1：调用一个已声明的函数
var t1 = go worker(0, channel)

// 内联逻辑：lambda 也必须形成完整调用，并显式传参
var t2 = go fn(d: Array<i64>) -> i64 {
    return d[0] * 2
}(payload)

// 无参数内联逻辑仍写成零参 lambda 调用；不存在 go { ... } 语法
var t3 = go fn() -> i64 {
    return compute()
}()

// 可选调试名称
var named = go(name: "worker-1") worker(1, channel)
```
<!-- /xr-source -->

**按声明传值**：可复制且 Sendable 的实参形成拥有式逻辑副本，无需额外复制标记；形参声明为 `move` 时，已有的容器按 §5.2.4 写 `move` 或 `copy`。不可复制且 Sendable 的资源仅按消费参数接管；可选 `move resource` 标记同一转移，不是 `go` 的选项。Task 结果必须可复制且 Sendable，资源不成为 Task 结果：

<!-- xr-source:example coro-move-argument -->
```xray @id=coro-move-argument @check
var data = [10]
var task = go fn(d: Array<i64>) -> i64 {
    return d[0] + 1
}(data)            // 保存逻辑副本，调用方 data 仍可使用
```
<!-- /xr-source -->

`go { ... }` 不是语法。这个单一调用形式保证所有入口都经过同一套参数求值、capture plan 与跨协程 transfer plan；需要内联逻辑时使用 lambda 调用，参数按声明的 READ 或消费模式处理：

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-003 -->
```xray @check
var n = 10
var task = go fn(x: i64) -> i64 {
    return x + 1
}(n)
```
<!-- /xr-source -->

**语义**：
- 每个 `go` 表达式都返回一个 `Task<T, E>`，其中 `T` 是被调函数的返回类型，`E` 是其声明的错误类型，默认 `Never`。返回 Unit 的任务仍保留 Unit 成功值，不把它映射成 `null`。
- 协程由运行时调度，可能与启动它的代码并行运行（§10.1）。
- `go(name: ...)` 只设置调试名称，不影响调度顺序。
- `go(background)` 启动后台任务：根任务与全部非后台任务到达终态后，运行时向仍在运行的后台任务发出取消请求，等它们执行完 `defer` 到达终态，再结束程序（§10.12）。后台任务启动的任务，包括 `go(main)` 任务与 `scope` 成员，都是后台任务。`background` 可以与 `main`、`name:` 组合，决定的是程序结束时是否等待该任务，与在哪条线程上运行无关。`scope` 体中的 `go(background)` 是编译错误：scope 结束前本来就等待全部成员。同一选项写两次是语法错误。
- `go(pinned)` 启动钉住线程的任务：任务独占一条新的 OS 线程，可以挂起，每次都在这条线程上恢复；任务结束后线程销毁、不复用，运行时也不在这条线程上创建新线程。它运行的代码可以调用 `pinned fn`，不能调用 `main fn`，`Task.isMain()` 在其中为 false（§5.2.11）。`pinned` 可以与 `background`、`name:` 组合，可用于 `scope` 成员；与 `main` 同写是编译错误，因为 `go(main)` 已经固定在主线程上。
- `go(main)` 启动主线程上的任务，只能由主线程上的代码写出（§5.2.11）。它的实参和结果不离开主线程，可以是普通的可变对象。
- `go(main)` 任务与 `go(pinned)` 任务只能在各自的线程上运行，因此就绪后不等待普通任务的计算结束或让出：主线程和每条钉住的线程都不占用普通 worker 的名额，反过来也不借给普通任务。
- 协程内**未捕获**异常存在 `Task` 中，由 `await` 时重抛。
- 参数、拥有式捕获和结果均按真实类型检查 Sendable；普通泛型在定义处按约束检查，Checked 特化后复验。可复制值按声明保留逻辑副本，复制在 class 与同步身份边界停止；Array 的资格由全部元素决定，const、COW、引用计数或单 worker 不额外授予 Sendable。借用 ref、Slice/MutSlice、Cell 与非 Sendable 值不能跨此边界。不可复制且 Sendable 的资源仅可按消费参数转移，不进入普通可复制捕获或 Task 结果。
- 普通外层 `var` 禁止被 `go` 运行的闭包或函数使用，读和写都一样，经别的函数间接使用也算（§5.2.8）；这条规则不依赖协程数量或调度时序。多个协程的共享可变状态必须通过 `Channel`、`Atomic` 或 `sync` 的受审计句柄传递，直接捕获修改时报编译错误。

**没有观察者的失败**：作为语句的 `go f()` 丢弃句柄。`E` 不是 `Never` 时这是编译错误 `E0705`，因为业务错误没有观察者；应绑定句柄后等待、在 `scope` 中启动，或写 `_ = go f()` 显式放弃。观察指 `await`、`awaitResult()`，或 `poll()` 返回了终态；取消不是失败，不报告。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-015 -->
```xray @error=E0705
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() {
    go fail()    // error: E0705
}
main()
```
<!-- /xr-source -->

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-016 -->
```xray @check
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() throws(Failure) {
    const task = go fail()
    await task
    scope { go fail() }
    _ = go fail()
}
```
<!-- /xr-source -->

- 句柄已释放、从未被观察的任务以业务错误结束时，运行时在标准错误上报告 `[Unobserved Error]` 与任务的启动位置，程序照常继续。
- 任一任务 panic 都在故障点结束进程，与句柄是否还在使用、任务是否属于 scope 无关（§8.2）。

### 10.3 `await` — 等待结果

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-02 -->
```ebnf
AwaitExpr ::= 'await' UnaryExpr
```
<!-- /xr-source -->

`await` 只作用于 `Task<T, E>`，成功时得到 `T`。等待可能挂起，但不阻塞 OS 线程。非 `Never` 的业务错误 `E` 在等待处传播，由普通 catch 或当前函数签名覆盖。

<!-- xr-source:example coro-await-forms -->
```xray @id=coro-await-forms @check
enum FetchErr { Offline }

fn compute(n: i64) -> i64 { return n * 2 }
fn fetch(url: string) throws(FetchErr) -> string { return url }

fn run(a: string, b: string, c: string) throws(Error) {
    var job = go compute(1)            // Task<i64, Never>
    var n = await job                  // 不抛业务错误

    var task = go fetch(a)             // fetch 声明了 throws(FetchErr)
    var result = await task

    var tasks = [go fetch(a), go fetch(b), go fetch(c)]
    var results = Task.all(tasks)
    var first = Task.first(tasks)
    var bounded = Task.timeout(task, 1000)
}
```
<!-- /xr-source -->

<!-- xr-source:example coro-first-success -->
```xray @pending
fn fetch(url: string) -> string { return url }

var tasks = [go fetch("a"), go fetch("b")]
var firstOk = Task.firstSuccess(tasks)
```
<!-- /xr-source -->

- 等待的业务错误类型就是 Task 的 `E`，无需从任务创建点或函数体反推错误集合。取消不是业务错误，不进入这个类型。
- 子任务的 enum 错误按签名传播。成功的 `null` 是真实的 Optional 结果。任务 panic 在故障点结束进程。
- Task 结果必须可复制且 Sendable；重复等待产生独立的逻辑值副本，class 与同步身份保持其身份。某次结果复制失败不消费或修改任务的终态。
- **等待已取消的任务**：被等待的任务以 `Cancelled` 结束时，等待方自身在这个 `await` 处进入取消展开（§10.4）：执行 `defer`，不能被 `catch (e)` 捕获，自身也以 `Cancelled` 结束，并按同一规则继续影响等待它的任务。取消因此沿等待链向上传播，不进入任何函数的错误签名。等待方自身已被请求取消时，同样在这个挂起点按 §10.4 展开。
- 需要观察取消而不传播时，使用 `t.awaitResult()` 或 `t.poll()`，它们以 `TaskResult.Cancelled` 值报告（§10.4）。

多个任务的等待使用挂起库函数，前面不再写 `await`：

| 函数 | 返回 | 业务错误类型 | 其余任务 |
|--|--|--|--|
| `Task.all(ts)` | `Array<T>`，与输入顺序一致 | `E` | 失败时先请求取消其余，再传播；不等待清理 |
| `Task.first(ts)` | 最先结束任务的值，或传播它的失败 | `E` | 先请求取消其余，再返回或传播；不等待清理 |
| `Task.firstSuccess(ts)` | 第一个成功值 | 全部失败时 `TaskFailures<E>` | 先请求取消其余，再返回或传播；不等待清理 |
| `Task.timeout(t, ms)` | `T` | `E \| Timeout` | 超时后取消 `t` |

输入任务以 `Cancelled` 结束、且这次取消不是该聚合调用自己请求的，按上面的等待规则使调用方进入取消展开：`Task.all` 在任一输入被取消时如此，`Task.first` 在最先结束的输入是取消时如此，`Task.timeout` 在 `t` 于超时前被取消时如此。被取消的输入如何参与 `Task.firstSuccess` 的结果，随下述混合结果仲裁一并冻结。

`Task.first`、`Task.firstSuccess` 及 `Task.all` 的失败分支，按各自规则选定结果后，先向其余尚未结束的输入任务发出取消请求，再返回或传播所选结果；余任务终结及其 `defer` 完成不是返回的前置条件。`Task.all` 的成功分支仍等全部输入任务成功，按输入顺序返回结果。

余任务保持原有 scope 与执行器归属，由执行器继续持有并驱动至终态。聚合调用不将 scope 成员脱离所属 scope；scope 退出前仍等待全部成员终结和清理完成。因此，调用返回后的代码可以与余任务的取消和清理重叠，而 scope 出口仍是完整退场边界。合作式取消不保证抢占或固定返回时限，整个程序对宿主报告完成仍遵守执行器的收尾规则。当前等待者自己的取消展开规则不变。

已返回的聚合结果不由余任务的后续结局追溯改写；余任务的后续业务错误和取消仍按原有归属与各自通道处理，不能因聚合调用先返回而丢弃。任一任务 panic 都结束进程。这里规定返回与清理的时机，不补定下述 `Task.firstSuccess` 的混合结果仲裁，也不改变 `Task.timeout` 的规则。

前三者接受同构的 `Array<Task<T, E>>`，不隐式擦除异构结果或错误类型。类型不同的任务用 scope 加逐个等待。`TaskFailures<E>` 只汇总业务失败任务的调试名称、位置以及错误值 E，不包含 `Cancelled`；scope 的位置是实际成员注册序号，库聚合函数的位置是输入位置。类型声明见 §10.7。`Task.firstSuccess` 全部未成功时的混合选择仍须单独规定。

### 10.4 `Task<T, E>` 句柄

`go f(...)` 得到 `Task<T, E>`；`T` 是返回类型，`E` 是声明错误类型，默认 `Never`。句柄 API：

| 方法 | 类型 | 说明 |
|--|--|--|
| `t.cancel()` | `fn()` | 幂等地请求合作式取消 |
| `t.poll()` | `fn() -> TaskResult<T, E>?` | 非阻塞；未完成时返回 `null` |
| `t.awaitResult()` | `fn() -> TaskResult<T, E>` | 挂起等待终态，以值报告而不重抛子任务的错误 |

这三个方法作用于任务，不改变句柄本身，所以 `const`、形参、字段和 `for` 的变量都可以调用。

<!-- xr-source:example coro-task-handle -->
```xray @id=coro-task-handle @check
fn fetch(url: string) -> string { return url }

const t = go fetch("https://a")
if (t.poll() == null) { print("running") }
const outcome = t.awaitResult()
```
<!-- /xr-source -->

`TaskResult<T, E>` 只有三种终态，分别为 `Success(T)`、`Error(E)`、`Cancelled`。括号表示载荷类型，不是构造语法或字段名声明；未完成由 `poll()` 的外层 Optional 表达，超时由 `Task.timeout` 的错误表达。`awaitResult()` 返回终态不意味着当前等待者免于取消展开。

跨 Task 发布和重复观察要求 T、E 可复制且 Sendable；仅把绑定设为只读不满足这个要求。任务保留其终态，每个观察者取得独立逻辑快照；值复制与身份引用各遵守其拥有规则，不能借用已退出的执行器帧。

**取消语义**：只在挂起点检查，包括 `await`、Channel、`select`、`Task.yieldNow()`、sleep、IO、`scope` 末尾对成员的等待（§10.7）和 `parallel` 的批次等待（§15.10）。被取消的任务执行 `defer` 并展开，`catch` 不能捕获，也不把这种取消写进任务函数的错误签名。用 `await` 或聚合函数等待它的一方按 §10.3 同样进入取消展开；`awaitResult()` 与 `poll()` 以 `TaskResult.Cancelled` 报告而不传播。取消展开到达逻辑根任务时程序结束：独立程序在 stderr 打印 `[Uncaught Cancellation]` 诊断并以退出码 1 退出（与 §8 的未捕获错误、panic 一致），嵌入宿主只结束本次执行。

`Task.checkpoint()` 是供长计算使用的挂起点，不能在要求从不挂起的函数中调用。有待处理的取消请求时，它从原请求位置开始取消展开，即使这次并未让出；否则，只有当前任务已连续运行较长时间才让出执行权，其余情况立即返回。让出的时机属于实现。

同步调用不会被取消：从不挂起的函数总是返回，请求保留到调用者的下一个挂起点。执行 `defer` 及其调用的函数时屏蔽当前任务的取消请求，即使清理跨越挂起点也如此。

`Task.isCancelled()` 返回当前任务是否已收到取消请求，或宿主是否已撤销本次执行。它不挂起、不送达取消，可以在要求从不挂起的函数中调用；请求被 `defer` 屏蔽时照常返回 `true`。

嵌入宿主可以撤销一次执行。撤销相当于向这次执行的每个任务发出取消请求，主流程和此后启动的任务也在内：任务在下一个取消点或正在进行的等待中开始取消展开，`defer` 照常屏蔽它，清理里的等待照常完成。主流程的取消展开结束后，本次执行以取消告终。`Thread` 的函数体没有取消点，照常运行到结束。

循环后向跳转不是取消检查点。长循环可以通过 `Task.isCancelled()` 主动检查并收尾，或插入 `Task.checkpoint()` 提供调度与取消机会；`Task.yieldNow()` 每次都让出。运行时心跳或看门狗的观测不改变这些语言级检查点；取消请求也不保证能抢占不挂起的 native/FFI 调用。

### 10.5 Channel

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-03 -->
```ebnf
ChannelEndpointType ::= ('Sender' | 'Receiver') '<' Type '>'
ChannelNew ::= 'Channel' ('<' Type '>')? '(' Expression? ')'
```
<!-- /xr-source -->

`Channel<T>(n)` 是构造函数，返回发送端与接收端组成的元组 `(Sender<T>, Receiver<T>)`。两端都可复制，同一端的全部副本共享身份。端点可绑定到 `const`，其同步操作仍可改变受保护的内部状态。

<!-- xr-source:example channel-decl-variants -->
```xray @id=channel-decl-variants @check
const (tx, rx) = Channel<i64>(10)    // 有缓冲，capacity = 10
const (tx0, rx0) = Channel<i64>(0)     // 无缓冲（同步握手）
const pair: (Sender<i64>, Receiver<i64>) = Channel(3)   // 元素类型由类型上下文给出
```
<!-- /xr-source -->

容量默认为零。构造时必须能确定元素类型：写 `Channel<T>(n)`，或由类型上下文给出；不从后续 `send` 推断。

**API**（注意全部为 **camelCase**）：

| 方法 | 签名 | 行为 |
|--|--|--|
| `send(v)` | `(move T) -> SendResult<T>` | 阻塞发送；满则等待消费者；送出返回 `Sent`，通道已关闭返回 `Closed`，其中带回消息 |
| `recv()` | `() -> Recv<T>` | 阻塞接收；关闭且缓冲为空时返回 `Recv.Closed` |
| `recvOr(default)` | `(T) -> T` | 阻塞接收；收到值时直接返回 `T`，关闭且缓冲为空时返回 `default`，不分配 `Recv<T>` 包装 |
| `trySend(v)` | `(move T) -> TrySendResult<T>` | 非阻塞发送；返回 `Sent` / `Closed` / `Full`，后两者带回消息 |
| `tryRecv()` | `() -> Recv<T>` | 非阻塞接收；空时返回 `Recv.Empty` |
| `sendTimeout(v, ms)` | `(move T, i64) -> TrySendResult<T>` | 带超时发送；到期仍没有空位时返回 `TrySendResult.Full`，带回消息 |
| `recvTimeout(ms)` | `(i64) -> Recv<T>` | 带超时接收；超时返回 `Recv.Timeout` |
| `close()` | `() -> ()` | 关闭本端；同一端的别名可见；幂等 |
| `isClosed()` | `() -> bool` | 两端均支持；结果只作提示 |
| `capacity` | `i64`（属性） | 两端均可读取容量 |

**超时语义**：`ms` 是 `i64` 毫秒。零或负数表示已经到期，只尝试一次队列操作，因此可以直接传入剩余时间。时长没有上限，超出单调时钟范围的按它能表示的最长时长等待。`Task.timeout`、`select` 的 `after` 和 `time.sleep` 对时长采用同一规则；已经到期的 `after` 是一个就绪分支，与其他就绪分支一起随机选择（§10.6）。正毫秒从首次尝试记录单一单调截止时间，反复等待或重新登记不能延长期限；宿主必须提供有效时钟，读数失败、为零或倒退产生 `HostError`，不冒充超时。发送关闭返回 `TrySendResult.Closed`，接收关闭且排空返回 `Recv.Closed`。receiver、消息和毫秒表达式按源码顺序各求值一次，Unit 消息也保留求值副作用；等待期间复用原值。peer 完成与 timeout/cancel 的首个原子终态决定结果，已提交交付不可撤回。两方法保守视为可能挂起，零毫秒不改变这一静态效果。

完整类型及操作族的当前实现资格见 §17。

**载荷所有权**：两端均要求 copyable、storable、Sendable 的 `T`。发送普通值保持逻辑副本，Array 后续修改相互隔离；class 和同步句柄保持其共享身份，不复制对象身份，也不以 `const` 代替 Sendable 证明。`send(move x)`、`trySend(move x)` 和 `sendTimeout(move x, ms)` 交出 `x` 本身，不复制内容，此后 `x` 不可用；没有送出的消息由返回值带回。发送任务在等待中被取消时，撤销这次登记，消息随之释放一次。`select` 的发送分支见 §10.6。

函数参数、字段和返回类型写 `Sender<T>` 或 `Receiver<T>`。发送方法仅属于发送端，接收方法及迭代仅属于接收端。

**发送的结果**：发送要么恰好交接一次，要么把消息还给调用者。`send` 返回 `enum SendResult<T> { Sent, Closed { value: T } }`；`trySend` 和 `sendTimeout` 返回 `enum TrySendResult<T> { Sent, Closed { value: T }, Full { value: T } }`，到期与没有空位都是 `Full`。发送端已关闭、接收端已关闭或全部释放时，返回的都是 `Closed`；通道关闭不引发 panic，不取消发送任务，也不抛业务错误。正在等待的发送遇到关闭时，同样以 `Closed` 带回消息。

这个结果必须处理：检查它，返回它，或者用 `_ =` 写明丢弃（§4.1）。单独一句 `tx.send(v)` 报 `E0706`。

<!-- xr-source:example channel-send-closed -->
```xray @id=channel-send-closed @run
fn deliver(tx: Sender<string>, text: string) -> string {
    return match (tx.send(text)) {
        SendResult.Sent => "sent",
        SendResult.Closed { value } => "kept " + value,
    }
}

const (tx, rx) = Channel<string>(1)
print(deliver(tx, "first"))
rx.close()
print(deliver(tx, "second"))
_ = tx.send("third")        // 明确丢弃：不关心是否送达
```
```output
sent
kept second
```
<!-- /xr-source -->

<!-- xr-source:example channel-param-type -->
```xray @id=channel-param-type @check
fn producer(tx: Sender<i64>) {
    _ = tx.send(42)
}
```
<!-- /xr-source -->

**语义**：
- **MPMC**（多生产者多消费者）。
- 有缓冲 ch：满则发送方挂起，空则接收方挂起。
- 无缓冲 ch：发送/接收必须同时握手（rendezvous）。
- 任一端的最后一份副本释放时，等同关闭该端。发送方可用 `tx.close()` 提前宣告结束，消费方可用 `rx.close()` 宣告不再接收。任一端关闭后，三种发送都返回 `Closed` 并带回消息，发送任务继续执行；接收端关闭时，还在缓冲里的消息随即释放。
- 所有发送端释放或关闭后，`recv` 返回剩余 buffered value 的 `Recv.Value { value: v }`，取完后返回 `Recv.Closed`；`recvOr(default)` 返回剩余 buffered value，取完后返回 `default`；`tryRecv` 在空且未关闭时返回 `Recv.Empty`。
- `for (msg in rx)` 等价于阻塞接收直到 channel 关闭且 drained；循环变量类型为 `T`。接收端不支持 key-value 迭代。
- 局部绑定持有引用直到作用域结束，已交出的引用除外（§16.8）。`go producer(tx)` 让任务另外持有一份引用，调用者仍持有自己的一份；形参写成 `out: move Sender<T>`、调用写成 `go producer(move tx)`，才把它交出去。
- 有的接收循环只有通道关闭才能结束：`for (msg in rx)`，收到 `Recv.Closed` 才退出的循环，以及直接调用一个这样使用其接收端形参的函数。这样的循环或调用开始时，当前函数不能还持有同一通道的发送端。到达它的每条路径上，都必须已经交出或释放全部发送端，或者已经关闭其中一个，否则是 `E0340`。别名、结构、容器、闭包和 `var` 里的发送端都算持有。函数接收发送端后，若返回值或写入 `ref` 的值可能带回它，该值也算持有。`defer { tx.close() }` 在循环之后才执行，不算已经关闭。循环另有 `break` 或 `return` 出口时不作此检查，只通向错误或 Panic 的路径不算出口。
- 此检查只看当前函数。对象的字段、模块级绑定和其他函数留下的发送端，以及经函数值、接口或覆写方法的调用，由运行时的死锁诊断 `E0701` 报告。库模块的常量和入口文件中有函数使用的绑定一直持有端点，需要显式 `close()`。

<!-- xr-source:example channel-drain-handed-over -->
```xray @id=channel-drain-handed-over @run
fn producer(out: move Sender<i64>) {
    for (i in 1..4) { _ = out.send(i) }
}

const (tx, rx) = Channel<i64>(1)
go producer(move tx)
var sum = 0
for (x in rx) { sum += x }
print(sum)
```
```output
6
```
<!-- /xr-source -->

<!-- xr-source:example channel-drain-own-sender -->
```xray @id=channel-drain-own-sender @error=E0340
fn producer(out: Sender<i64>) { _ = out.send(1) }

const (tx, rx) = Channel<i64>(1)
go producer(tx)
for (x in rx) { print(x) }    // error: E0340
```
<!-- /xr-source -->

单生产者、单消费者的按需值流使用生成器（§3.16）：消费者提前退出或丢弃迭代器会关闭生产者，已登记的 `defer` 恰好执行一次。生成器不另开任务，按消费速度推进。需要生产者并发预取时，`produce<T>(capacity: i64, source: Iterator<T>) -> Receiver<T>` 将迭代器移入内部泵任务。迭代器及 `T` 都须 Sendable，迭代器的业务错误类型须是 `Never`。迭代耗尽时自动关闭；所有接收端释放后，泵的发送得到 `Closed`，随即关闭迭代器并结束。泵发生 panic 时，与其他任务一样在故障点结束进程（§8.2），不会传给消费者。创建者只持有接收端。`merge(receivers) -> Receiver<T>` 将多个接收端合流。多对多通信、actor 邮箱和请求应答可以直接使用两端通道。

<!-- xr-source:example coro-produce-worker-pool -->
```xray @id=coro-produce-worker-pool @check
fn jobs(n: i64) -> Iterator<i64> {
    for (i in 0..n) { yield i }
}
fn worker(id: i64, jobs: Receiver<i64>) {
    for (job in jobs) { print("worker-${id}: ${job}") }
}
const queue = produce(10, jobs(9))
scope {
    for (id in 1..4) { go worker(id, queue) }
}
```
<!-- /xr-source -->

### 10.6 `select`

`select` 在多个 channel 操作中多路复用；非阻塞分支用 `_` 占位。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-04 -->
```ebnf
SelectStmt ::= 'select' '{' SelectArm+ '}'
SelectArm ::= RecvArm | SendArm | ClosedArm | TimeoutArm | DefaultArm
RecvArm    ::= Identifier 'from' Expression '=>' Block
SendArm    ::= Expression 'to' Expression '=>' Block
ClosedArm  ::= 'closed' Expression '=>' Block
TimeoutArm ::= 'after' Expression '=>' Block
DefaultArm ::= '_' '=>' Block
```
<!-- /xr-source -->

<!-- xr-source:example coro-select -->
```xray @id=coro-select @check
const (tx1, rx1) = Channel<i64>(2)
const (tx2, rx2) = Channel<i64>(2)

select {
    msg from rx1 => { print("got from rx1:", msg) }      // 接收分支
    msg from rx2 => { print("got from rx2:", msg) }      // 接收分支
    100  to   tx1 => { print("sent 100 to tx1") }        // 发送分支
    closed rx1 => { print("rx1 closed") }
    closed tx1 => { print("tx1 closed") }
    _ => { print("no channel ready") }                   // 默认分支（非阻塞）
}
```
<!-- /xr-source -->

**语义**：
- 接收分支 `name from rx => body` 要求 `Receiver<T>`，收到数据时将载荷绑定到 `name`。通道关闭且缓冲排空后，此分支不再就绪。
- `closed rx => body` 在通道已关闭且缓冲已排空时就绪；`closed tx => body` 在这个发送端已不能再送出时就绪，即任一端已关闭或接收端全部释放。两者都不绑定载荷。`closed` 在此为上下文标记，可在其他位置用作标识符。
- 发送分支 `value to tx => body` 要求 `Sender<T>`，只在消息能够送出时就绪；通道关闭后不再就绪。
- 每个发送目标都要有 `closed tx => body` 分支，缺少时报 `E0707`；默认分支和 `after` 不能代替它。同一目标的多个发送分支共用一个 `closed` 分支。目标须写成变量或由变量开始的字段路径，使两个分支能指同一个端点；其他表达式先存入 `const`。
- 可复制的 Sendable 值保留逻辑副本，身份类型保持身份。`move data to tx` 只在这个分支被选中时移走 `data`；其他分支里 `data` 仍可使用。
- 默认分支 `_ => body` 在没有其他就绪操作时立即执行。省略默认分支时等待就绪操作；若所有分支永久不可能触发，则 panic。
- 在后台任务（§10.2）里，永久不可能触发的 `select` 只在程序还要继续时 panic：根任务正在等待就立即报，否则等根任务下一次等待时报。根任务结束后，它停着等待任务被取消；因此程序正常结束时，不会因为最后一个发送端先释放而失败。有两种情况仍会 panic：某个非后台任务离开它就永远无法结束；或者它写在清理代码里，因为清理不受取消打断。
- 多个分支同时就绪时随机选择一个。

### 10.7 `scope` — 结构化并发

`scope` 只表示结构化并发；普通词法作用域直接写 `{ ... }`。scope 子任务是在该块中、不含嵌套函数正文的 `go` 所启动的任务。块内没有这样的 `go` 时编译报错并提示改用普通块。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-05 -->
```ebnf
ScopeStmt ::= 'scope' ('(' 'isolated' ')')? Block
```
<!-- /xr-source -->

两种 scope 都是语句，退出前等待所有成员终结并完成清理。业务错误在退出边界默认传播，由外层普通 catch 或函数签名覆盖。主体调用也按相同规则处理。普通 catch 的保护范围属于其主体，嵌套函数和闭包按自己的签名检查。

任何成员发生 panic 都在故障点结束进程（§8.2）。下表规定业务错误的处理。

| 形式 | 子任务抛出业务错误时 | 结束时 |
|--|--|--|
| 默认 `scope` | 取消其余兄弟任务 | 传播首个成功发布的主体或子任务业务错误 |
| `scope(isolated)` | 兄弟继续执行 | 优先直接传播主体业务错误，没有主体业务错误时才以 `TaskFailures<E>` 汇总子业务错误 |

设 B 为主体经过局部 catch 后仍会逃逸的业务错误集合（包括 handler 自己抛出的错误），E 为直接 go 子任务声明错误类型的 union。默认 scope 的完整业务错误类型为 `B | E`；isolated 为 `B | TaskFailures<E>`，其中 E=Never 时不产生子业务汇总通道。B、E 都为 Never 时，两种 scope 的业务错误类型均为 Never。这个空通道规则不为所有类型位置定义 `TaskFailures<Never> = Never`。`try?` / `try!` 可以消去相应业务逃逸，不能捕获 panic。最终完整逃逸集合仍须属于所在函数声明。

主体正常结束时，先执行主体的 `defer`，再释放所有主体局部绑定，最后等待成员（包括 `defer` 内启动的成员）。因此在 scope 中持有最后一份发送端的 worker 池可以自动关闭并结束。此顺序只规定引用释放时机。主体发生业务错误或向外 return/break/continue 时，两种 scope 都取消并 drain 已接管成员。isolated 的子失败本身不取消兄弟。待履行的正常控制转移必须拥有其值并保活主体帧和有效借用；只有 drain 后没有更高优先级失败才履行。其余失败保留原始载荷用于次级诊断并按唯一拥有责任释放。isolated 主体错误直接传播时，子业务错误仅作次级诊断，不隐式包装主体错误。

`TaskFailures<E>` 是内建类型，声明如下：

<!-- xr-source:example coro-task-failures -->
```xray @id=coro-task-failures @fragment
export struct TaskFailure<E: Error> {
    name: string
    position: i64
    error: E
}
export enum TaskFailures<E: Error> { Failed { errors: Array<TaskFailure<E>> } }
```
<!-- /xr-source -->

每个业务失败的成员占一项，按 `position` 升序。`position` 从 0 起计 scope 接管的全部成员，成功和取消的成员也占号。`name` 是 `go(name: ...)` 给出的名称，没有时是函数名。它只有一个变体，`catch` 绑定的值可以直接用 `e.errors` 取列表，不必先写 `match`。

<!-- xr-source:example coro-scope-isolated -->
```xray @id=coro-scope-isolated @run
enum Refused { Missing, Limit { most: i64 } }
fn load(part: i64) throws(Refused) {
    if (part == 1) { throw Refused.Missing }
    if (part == 2) { throw Refused.Limit { most: 8 } }
}
fn loadAll() throws(TaskFailures<Refused>) {
    scope(isolated) {
        go load(0)
        go(name: "second") load(1)
        go load(2)
    }
}
fn main() {
    try { loadAll() } catch (e) {
        for (failure in e.errors) {
            print(failure.position, failure.name)   // 1 second，然后 2 load
        }
    }
}
main()
```
```output
1 second
2 load
```
<!-- /xr-source -->

<!-- xr-source:example coro-scope -->
```xray @id=coro-scope @check
fn worker(n: i64) -> i64 { return n + 1 }
fn main() {
    var x = 1
    { var x = 10; print(x) }
    print(x)
    scope {
        go worker(1)
        go worker(2)
    }
}
main()
```
<!-- /xr-source -->

完整类型及操作族的当前实现资格见 §17。

scope 自身引起的子任务取消不算失败，独立取消的成员也不被包装成业务错误或汇总项。主体正常结束后对成员的等待是挂起点：开始等待时检查取消请求，等待期间也能被取消唤醒。父任务在这里或在主体内进入取消展开时，scope 取消并等待全部成员，然后继续不可捕获的父取消；此后出现的成员失败仅作次级诊断。单纯取消请求不直接改变帧、恢复位置或终态。

默认 scope 以最先确定的退出原因为准。成员失败先被记录时，之后到达主体或等待处的取消展开止于 scope 边界，不论它来自被 scope 取消的兄弟成员、别的已取消任务（§10.3）还是对父任务的请求：scope 照常取消并 drain 其余成员，再按上表传播首个失败。对父任务的请求仍然有效，在 scope 之后的下一个挂起点生效。

因错误、`return`、`break`、`continue` 或取消离开主体时的等待属于清理，屏蔽取消；`defer` 中的 scope 同样等到成员结束。cleanup 逃逸 panic 始终遵守 §8.2.5 的终止规则。需要结果时保留句柄逐个等待或使用 §10.3 的库函数。scope 外的 `go` 是独立任务。

### 10.8 `move` — 所有权转移

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-06 -->
```ebnf
MoveExpr ::= 'move' Identifier
```
<!-- /xr-source -->

`move x` 保证转移时不复制，并使源绑定失效。允许的源是当前函数已初始化的局部变量、局部常量和消费参数，且不能穿过活动借用。字段、索引、调用结果、模块绑定及 READ/ref 参数不能作为源。被拒绝的移动保持源状态。

可复制 Sendable 值跨任务保留逻辑副本。不可复制 Sendable 资源经消费参数转移。移动不要求对象图只有一份物理引用，接收后的修改仍遵循值语义及 COW。编译器的隐式最后使用移动与显式移动具有相同可观察结果，见 §2.14.5、§7.3 和 §16.8。当前实现资格见 §17。

### 10.9 同步原语

`const` 固定绑定及其值语义部分，可达 class 和同步句柄保持身份。共享可变身份通过其同步操作访问。协程域使用显式导入的 `sync`，OS 线程域使用 `sys.Os*`。

| 原语 | 合同 |
|--|--|
| `Sender<T>`、`Receiver<T>` | 同步发送或接收 Sendable 值 |
| `Atomic<T>` | 经受控原子方法修改内部值 |
| `sync.Mutex<T>` | `lock<U>(body: fn(ref T) -> U) -> U`；`tryLock` 相同，但返回 `U?`；`snapshot() -> T where T: Copyable`；`exchange(next: move T) -> T` |
| `sync.RwLock<T>` | `read<U>(body: fn(T) -> U) -> U`；`write<U>(body: fn(ref T) -> U) -> U`；`tryRead`、`tryWrite` 相同，但返回 `U?`；`snapshot` 和 `exchange` 与 `Mutex` 相同 |
| `sys.OsMutex` | `withLock(body: fn())`，`tryWithLock(body: fn()) -> bool` |
| `sys.OsRwLock` | `read(body: fn())`，`write(body: fn())` |
| `sys.OsCondvar` / `sys.OsBarrier` / `sys.OsOnce` | 阻塞 OS 线程的等待与一次性执行 |

`Mutex<T>` 与 `RwLock<T>` 保护一个 `Sendable` 值，只能用上表的方法使用它：

- 写回调的 `ref T` 就是锁里的值，可以就地修改，也可以整个换掉。读回调只能读。两种借用都在回调返回时结束，不能保存或返回。要带走内容，在回调里写 `copy`，或者用 `snapshot` 取一份副本；`exchange` 放进新值，返回原来的值。
- 回调不能挂起，所以里面不能 `await`、`sleep`、等待 Channel 或再取一把 `sync` 锁，否则编译时报错。需要等待时，先从锁里取出要用的内容，回调返回后再等。锁在回调返回时释放，没有单独的加锁或解锁操作。
- 等锁的任务会挂起，不占用 worker，等待时可以取消；取消不影响锁和其他等待者。锁归先取到的任务，不按到达的先后。有写者在等待时，后来的读者排在它后面。
- `tryLock`、`tryRead`、`tryWrite` 不等待，取不到时不运行回调，返回 null。另一个任务正在取锁或放锁时，它们也可能取不到。

`sys.Os*` 锁的回调同样不能挂起。这些锁不持有数据，等待者占用所在的 OS 线程，锁也在回调返回时释放。具体入口的当前实现资格见 §17。

持有 OS 锁的线程不能再等待别的线程，否则两个线程可能互相等待，都无法继续。`OsMutex`、`OsRwLock` 的回调（包括读回调）和 `OsOnce.call` 的回调都算持锁。这些回调不能挂起，因此里面也不能调用 `parallel`（§15.10），编译时报错。持锁时调用下列操作触发 panic（`E0445`），不论这一次是否真的需要等待：

- 取任何 OS 锁：`withLock`、`read`、`write`，包括已经持有的那一把
- `OsOnce.call`，包括回调已经执行完的情况
- `OsBarrier.wait`
- `Thread<T>.join()`，包括线程已经结束的情况

`tryWithLock` 不等待，任何时候都可以调用。`OsCondvar.wait` 和 `waitFor` 在等待期间放开参数中的 mutex，因此要求它是当前线程持有的唯一一把 OS 锁，否则触发同样的 panic。

`OsBarrier.wait`、`OsCondvar.wait` 和 `waitFor` 要等别的调用者做完一件事才能继续，等待时占住 OS 线程。普通任务共用少数几个 OS 线程，都这样等下去，要做那件事的任务就可能没有线程可用。因此只有独占 OS 线程的代码可以调用它们：主程序、`sys.Thread` 和 `go(pinned)` 任务。在普通 `go` 任务和 `parallel` 的回调里调用时触发 panic（`E0445`）；任务之间的等待使用 `sync.Barrier` 和 `sync.Condvar`。其他 OS 锁只等待已经在运行、又不能挂起的回调，任务可以使用。

#### `Atomic<T>` — 无锁原子类型

`Atomic<T>` 包装 `i64`、`f64` 或 `bool`，在系统堆上分配，底层使用 C11 原子指令，无需锁即可跨协程安全读写。

**声明约束**：`Atomic<T>` 句柄以 `const` 命名；其原子方法来自受审计的同步内部可变能力。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-010 -->
```xray @check
const counter = Atomic(0)         // Atomic<i64>
const flag = Atomic(false)        // Atomic<bool>
const rate = Atomic(3.14)         // Atomic<f64>
```
<!-- /xr-source -->

**方法一览**（完整签名见 §14.19）：

| 方法 | 说明 |
|---|---|
| `load(ord?)` | 原子读取 |
| `store(val, ord?)` | 原子写入 |
| `add(val, ord?)` / `sub(val, ord?)` | 原子加减（i64/f64） |
| `fetchAdd(val, ord?)` / `fetchSub(val, ord?)` | 原子加减并返回旧值 |
| `swap(val, ord?)` | 原子交换，返回旧值 |
| `compareExchange(expected, desired, ord?)` | CAS，返回 `(old, bool)` |
| `toggle(ord?)` | 原子取反（bool），返回旧值 |
| `toString()` | 返回当前值的字符串表示 |

#### `Ordering` 枚举

所有接受 `ord?` 参数的方法均可传入 `Ordering` 枚举指定内存序，默认 `SeqCst`（最强保证）。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-011 -->
```xray @fragment
enum Ordering {
    Relaxed,          // 无跨线程排序保证
    Acquire,          // 读屏障
    Release,          // 写屏障
    AcquireRelease,   // 读写屏障
    SeqCst,           // 顺序一致（默认）
}
```
<!-- /xr-source -->

`Ordering` 枚举由编译器自动注入（prelude），无需 import；底层 intrinsic 读取声明顺序 tag，不依赖用户可见 backing value。

复制 `Atomic` 句柄共享同一个原子对象；每次构造产生一个独立对象，同一程序的不同实例不共享模块初始化产生的对象。值原子操作保证无锁（lock-free），不保证 wait-free，也不以互斥锁实现。

| 操作 | 合法内存序 |
|---|---|
| load | Relaxed / Acquire / SeqCst |
| store | Relaxed / Release / SeqCst |
| add/sub/fetchAdd/fetchSub/swap/toggle/compareExchange | 五种 Ordering |

省略 ordering 时使用 `SeqCst`。只接受 prelude 的 `Ordering` 值，同名的用户 enum 是不同类型，不能作为内存序。编译期已知的非法内存序（例如 `load(Ordering.Release)`）是编译错误；运行时传入的非法内存序在接收者和全部实参按原顺序求值后、任何原子读写之前终止本次执行，不修改原子状态，`catch` 不能捕获。

compareExchange 是 strong CAS，公开结果 `(T, bool)` 是真正 Tuple，不可见虚假失败。单个 ordering 决定成功/失败序：

| ordering | 成功 | 失败 |
|---|---|---|
| Relaxed | Relaxed | Relaxed |
| Acquire | Acquire | Acquire |
| Release | Release | Relaxed |
| AcquireRelease | AcquireRelease | Acquire |
| SeqCst | SeqCst | SeqCst |

失败时返回实际观察到的旧值且不写入；成功时返回写入前的旧值。CAS 成功之后才发生的失败或取消不回滚这次写入。

i64 的加减按 §2.3.1 模 2^64 环绕。f64 的构造、load、store、swap 和 compareExchange 保留完整 binary64 位型；compareExchange 在观察比较时先规范化 NaN 再比较位型：正零与负零不同，任意 NaN 符号和载荷按同一正 canonical quiet NaN 匹配。该观察规则不要求普通复制、参数和存储逐次规范化。这不改变普通浮点 `==` 的规则。f64 的加减按 §2.3.2 的舍入规则计算，与其他写入竞争时按最新值重算直到成功。`toString()` 读取一次 `SeqCst` 快照。

目标平台不能为所需宽度提供无锁原子操作时，含 `Atomic` 的程序在构建或加载时被明确拒绝，不退化为加锁实现。

> `Ordering` 只描述**单个原子操作**的内存序，不足以推导程序行为。这些值与 Channel、`go`、`await`、`scope`、`const` 发布等语言级同步边如何共同构成 happens-before，定义在 §16.9；不写 `Ordering` 的普通并发代码同样受 §16.9 约束。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-012 -->
```xray @check
const counter = Atomic(0)
counter.store(42, Ordering.Release)
var val = counter.load(Ordering.Acquire)
```
<!-- /xr-source -->


### 10.10 `Task.yieldNow()` — 让出 CPU

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-07 -->
```ebnf
TaskYieldCall ::= 'Task' '.' 'yieldNow' '(' ')'
```
<!-- /xr-source -->

<!-- xr-source:example coro-yield-loop -->
```xray @id=coro-yield-loop @check
fn do_chunk(i: i64) { }

for (i in 0..1000) {
    do_chunk(i)
    Task.yieldNow()                // 主动 safepoint，让其他协程有机会跑
}
```
<!-- /xr-source -->

`Task.yieldNow()` 是协作式调度让出点，等价于显式 safepoint，让调度器有机会运行其他协程并响应取消。`yield expr` 已专用于生成器产值；裸 `yield` 被拒绝。

此调用不接收值参数或类型实参，结果为 unit；普通函数不需要 async 标注。词法绑定若遮蔽 `Task`，仍按该绑定解析，不能偷偷调用调度原语。

两者共用词根但不是同一种挂起：`Task.yieldNow()` 让出给调度器（可换 OS 线程、是取消点、沿调用边向调用方传播），`yield expr` 对称转移回驱动方（以上三条都不成立）。逐条对照见 §3.16.1。生成器的挂起与关闭规则见 §3.16.2–§3.16.3。

### 10.11 并发安全模型

安全子集的数据竞争自由保证与显式逃逸口见 §16.9.5。跨任务数据传递遵循以下语言规则，各入口的当前实现资格见 §17。

| 规则 | 合同 |
|--|--|
| Sendable | 跨任务的完整类型满足 Sendable，可复制值保留逻辑副本，身份类型保持身份 |
| `go` 捕获 | 不得捕获外层 `var`，需要的值作为显式参数传入 |
| 共享可变身份 | 经 Channel、Atomic 或锁等同步操作访问 |

#### 10.11.1 安全边界与 C 回调

裸内存访问、`Ptr<T>` / `MutPtr<T>` 的地址有效性、对齐和别名正确性仍由 `unsafe` 使用者负责。`mem.volatileLoad`、`volatileStore` 和 `pageAlloc` 不授予所有权或同步保证。

`sys.Thread` 体与 `CFn` 回调可能运行在任意 OS 线程。可达 Xray 值遵循相同的 Sendable 与发布规则，在其他线程访问前完成 §16.9.4 的提升。裸指针的外部并发访问仍由调用方负责。外部回调不能假定存在当前协程、worker 或调度器。上述接口的安全边界与实现资格见 §16.9.5 和 §17。

### 10.12 逻辑根任务与可达运行时能力

程序只有一个逻辑根任务，即入口模块的顶层代码。不可挂起的函数始终按普通调用执行，不隐式增加协程上下文、帧、安全点或当前任务查询。

- 普通（非根）函数结束时不等待它用 `go` 启动的任务；`scope` 的结构化等待按 §10.7。
- 丢弃最后一个 `Task` 句柄不取消、不阻塞该任务，任务照常运行到终态。
- 根任务的正文结束后，程序先把所有已经启动的非后台任务运行到终态，然后取消仍在运行的后台任务（§10.2）并等它们到达终态，再对外报告完成；普通子任务的失败不改写根任务的结果。因退出而取消的后台任务不算没有观察的失败。
- 仍有非后台任务未到达终态，而剩余任务全部在等待、且没有任何外部事件能唤醒它们时，程序以错误结束，不会无限挂起。只剩后台任务在等待时按上一条结束，不是错误。
- 根任务结束后程序仍在等待任务时，收到 SIGINT（Ctrl-C）会先列出让程序继续运行的任务（编号、名字、启动处，以及挂起处或正在运行），再按 SIGINT 原有的处置结束；继承了忽略 SIGINT 的进程照旧忽略。环境变量 `XRAY_ALIVE_REPORT_MS` 为正数时，等待达到该毫秒数也列出一次，程序继续运行。
- 跨 Task 边界发布的完整终态都必须满足拥有式与 Sendable 规则，不只检查成功值 `T`：业务错误按其 enum 全部变体的载荷检查，而不是只看实际抛出的变体；泛型错误类型须在定义处同时约束为 `Error` 与 `Sendable`。
- `class` 默认不是 Sendable。显式写 `implements Sendable` 的 class，其全部字段都须是 Sendable，构造后字段不可重新绑定（标准库的 `unsafe` 字段除外，见 §5.2）；复制这样的对象保留其身份。普通的同名接口不能冒充 Sendable。

runtime capability 只从 executable entry、manifest C export 等最终 artifact roots 传播。不可达的 `go` / `await` / Channel helper 不会迫使产物链接 scheduler、timer、netpoll 或 hosted runtime。

Hosted target 按 verified entry plan 选择 NONE / SINGLE / MULTI scheduler。Freestanding target 若可达代码只需要 core，则保持零 coroutine runtime；若需要 task、frame、submit、park/wake、timer、interrupt completion 或 executor pump，target manifest 必须提供版本化 provider ABI 及所需 hooks，缺失能力在生成或链接前硬失败。provider 是 target/build 契约，不引入 `async main`、`static main` 或 freestanding 专用源语言关键字。
### 10.13 任务上下文：`ContextKey` 与 `provide`

请求 ID、追踪 span、日志字段这类值要穿过整条调用链和派生的子任务，又不宜加在每个函数的参数上。这类值放在任务上下文里，跟着任务走：用 `ContextKey<T>` 声明 key，用 `provide` 在一个块内为它提供值，用 `get()` 读取。

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-08 -->
```ebnf
ProvideStmt ::= 'provide' '(' ProvideEntry (',' ProvideEntry)* ','? ')' Block
             // provide is recognized at the start of a statement when '(' follows
             // and the matching ')' is followed by '{' on the same line.
ProvideEntry ::= KeyPath ':' Expression | '...' Expression
KeyPath ::= Identifier ('.' Identifier)?
```
<!-- /xr-source -->

- **声明**：`ContextKey<T>(默认值)` 以 `const` 命名，`T` 须是 Sendable。`ContextKey` 对象本身是身份（key），构造参数是没有提供值时 `get()` 返回的默认值，不是 key 的名字。
- **识别**：`provide` 是上下文关键字，只在语句开头、后跟 `(`、且与之匹配的 `)` 后在同一行紧跟 `{` 时识别；其它位置的 `provide` 是普通标识符。
- **条目**：key 路径必须解析到 `ContextKey<T>` 的 `const` 绑定，可以是本地、本模块、按名字导入或带模块限定的导出常量；参数、`var` 与表达式结果都不行。值的类型为 `T`。`...e` 条目展开一个 `Context` 快照，`e` 的类型须是 `Context`。允许尾逗号，条目可以跨行；空列表是编译错误。
- **重复**：同一语句头中两个显式条目指向同一 key 是编译错误。展开与显式条目、展开与展开之间重叠时，后写的覆盖先写的。
- **求值与生效**：条目从左到右在外层上下文中全部求值（含 `...` 的操作数），任一项失败时照常传播，一个绑定都不生效；全部成功后按书写顺序一起生效，所以 `provide (a: 10, b: a.get())` 中 `b` 得到 `a` 在外层的值。
- **块内与离开**：块内的调用与块内启动的任务读到这些值；块内 `return`、`break`、`continue`、`try`、`defer` 照常，块内的 `go` 仍属于外层 `scope`。离开块（包括展开）时恢复进入前的上下文，嵌套的 `provide` 只影响内层块。
- **读取**：`k.get()`，没有绑定时得到默认值。绑定不可修改，没有 `set`；按请求累计的可变状态，绑定一个可变的 Sendable 对象。`ContextKey` 没有字符串显示，读值须写 `k.get()`。
- **继承**：`go`（含各选项）、`scope` 成员与 `sys.Thread.spawn` 在启动时复制当前绑定；之后父方重新绑定不影响已经启动的子方。
- `sys.ThreadLocal` 跟着线程走，用于 `sys.Thread` 与运行时组件；跟着任务走的上下文用 `ContextKey`。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-017 -->
```xray @run
const trace = ContextKey<i64>(7)
fn report(out: Sender<i64>) { _ = out.send(trace.get()) }
fn main() {
    const (tx, rx) = Channel<i64>(1)
    provide (trace: 10) {
        go report(tx)
    }
    print(trace.get())
    print(match (rx.recv()) { Recv.Value { value: n } => n, _ => -1 })
}
main()
```
```output
7
10
```
<!-- /xr-source -->
**快照**：把一个任务的上下文交给另一个任务处理时，用 `Context` 快照。

- **`Context`**：prelude 的类，实现 Sendable。不能构造，没有公开成员，也没有字符串显示。
- **`Context.current()`**：捕获当前任务的整条绑定链，耗时为常数。快照只含被 `provide` 过的条目，不含默认值。
- **展开**：`provide (...ctx) { }` 把快照中每个 key 的最内层条目叠加到当前上下文上；快照没有涉及的 key 保持当前值。
- 快照是 Sendable 值，可以交给其他任务或线程，在那里展开。读值只有 `k.get()`，设值只有 `provide`；没有 `ctx.get(k)` 或 `ctx.with(k, v)`。

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-018 -->
```xray @run
const traceId = ContextKey<string>("-")
const region = ContextKey<string>("-")

fn show() {
    print("${region.get()} ${traceId.get()}")
}

fn work(request: Context) {
    provide (traceId: "idle", region: "eu") {
        provide (...request) {
            show()
        }
        show()
    }
}

fn accept() {
    const request = Context.current()
    const handler = go work(request)
    await handler
}

provide (traceId: "req-7") {
    go accept()
}
```
```output
eu req-7
eu idle
```
<!-- /xr-source -->

### 10.14 交给主线程的工作：`inbox`

窗口、对话框或程序本身拥有一个 `Inbox`，在主线程上登记怎样处理送来的值。其他任务只拿到交值的端点，拿不到处理函数，也拿不到它用到的对象。需显式 `import { Inbox } from inbox`。

<!-- xr-source:example coro-inbox -->
```xray @id=coro-inbox @run
@entry(main)
import { AskResult, Inbox } from inbox

class Output { lines: Array<string> = [] }

const inbox = Inbox()
const output = Output()
const lines = inbox.onMessage<string>(64, fn(text) { output.lines.push(text) })
const progress = inbox.onLatest<i64>(fn(percent) { output.lines.push("${percent}%") })
const confirm = inbox.onRequest<string, bool>(8, fn(path) { return path != "keep.txt" })

fn work(lines: Sender<string>) -> i64 {
    _ = lines.send("first")
    _ = lines.send("second")
    return 2
}
print(await go work(lines))

_ = progress.publish(10)
_ = progress.publish(90)
print(match (confirm.ask("keep.txt")) {
    AskResult.Answered { value } => value,
    _ => false,
})

inbox.close()
print(lines.isClosed(), progress.isClosed())
```
```output
2
false
true true
```
<!-- /xr-source -->

| 登记 | 得到 | 登记有效期间 |
|--|--|--|
| `onMessage<T>(capacity, handler)` | `Sender<T>` | 按到达顺序逐个处理；最多 `capacity` 个在等，满了以后发送者等待 |
| `onLatest<T>(handler)` | `Latest<T>` | 只留一个在等的值，新发布的取代旧的，最后一次发布总会送到 |
| `onRequest<Q, R>(capacity, handler)` | `Requests<Q, R>` | 按到达顺序逐个回答，处理函数的返回值就是回答 |

- **谁能做什么。** `onMessage`、`onLatest`、`onRequest` 和 `close` 是 `main fn`；三种端点是 Sendable，可以交给任何任务。`T`、`Q`、`R` 须 Sendable 并可复制。
- **处理函数。** 类型是 `escaping suspend main fn`：在主线程上运行，可以等待，可以改主线程的对象，不能抛出错误。同一个登记同时只运行一个处理函数，它等待时后面的值排队，其他登记照常进行。处理函数不能等待自己所在登记的新请求，那样报 `E0701`。
- **`publish(value)`。** 从不等待，得到 `SendResult<T>`。发送成功只表示值已交出，不表示已经处理，这三种端点都一样。
- **`ask(question)`。** 等待排队和回答，得到 `AskResult<Q, R>`：`Answered { value }` 是处理函数的返回值；`Closed { question }` 表示关闭前没有收下，问题原样退回；`Abandoned` 表示收下后、回答前关闭了，处理函数可能已经开始。提问的任务在处理开始前被取消时，这个问题跳过。
- **关闭。** `close()` 立即生效：不再开始任何处理，还在等的值释放，等位置的发送者拿回自己的值，正在等待的处理函数在那里取消并运行它的 `defer`。处理函数可以关闭运行它的 `Inbox`，自己继续到下一个挂起点。关闭以后再登记，得到的端点一开始就是关闭的。处理函数另外启动的任务不受影响。
- **有效期。** 登记随 `Inbox` 结束，与谁还留着端点无关。最后一个发送端释放后，处理完已经收下的值，那个登记也结束。登记不会让程序继续运行：其他任务都结束后，程序照常退出。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 10. Concurrency and Coroutines

xray's concurrency model is **goroutine-style coroutines + channels + strong static guarantees**. The design makes `go worker(args)` use the same explicit argument and ownership boundary as an ordinary call, while the **compiler guarantees no data race** within the language's safe subset. The precise form of that guarantee, its boundary, and the synchronisation edges each construct in this section establishes are defined in §16.9.

### 10.1 Coroutine model

| Dimension | Language guarantee |
|--|--|
| Function colouring | None. Named functions carry no `async` / `suspend` marker; the compiler infers from the body whether a function can suspend. Only function types, interface methods and methods that can be overridden declare `suspend` (§2.8, §5.2.11). Ordinary calls never depend on that inference for legality; only places that require non-suspension check it |
| Scheduling | Cooperative: switches happen only at suspension points (`await`, channel operations, `select`, `Task.yieldNow()`, sleep, IO). Preemption is not guaranteed; a loop backedge is neither a yield point nor a cancellation checkpoint |
| Parallelism | Coroutines may run in parallel on several OS threads (M:N) and may move to another thread between two suspension points; programs must not rely on single-threaded ordering |
| Stack model | Stackless: only functions that may suspend keep state that lives across a suspension point; every other function runs as an ordinary call. Suspension cannot cross a C callback, so a `CFn` callback never suspends (§2.8) |

A function type is synchronous; write `suspend fn` when a call can suspend (§2.8). A long loop without a suspension point neither yields the CPU to other coroutines on the same thread nor observes cancellation; call `Task.checkpoint()` or check `Task.isCancelled()` where needed (§10.4, §10.10). With several workers, when a long computation holds a worker while other tasks wait, the runtime may run them on an extra thread (§16.4); programs must not rely on this. Worker thread counts, frame layout and creation cost are implementation properties that this specification does not promise.

A call through an interface goes by the declaration of the interface method, and a call through a parent reference goes by the parent method. The call never suspends when the interface method does not say `suspend`, or when the body of the parent method does not suspend and the method does not say so either. Implementations and overrides are checked at their own definitions, so adding one never changes a call elsewhere. See [execution model §3.2](spec/source/accepted/335-coroutine-execution-and-scheduler-cn.md#32-动态派发的挂起推导c2).

### 10.2 `go` — start a coroutine

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-01 -->
```ebnf
GoExpr    ::= 'go' GoOptions? CallExpr
GoOptions ::= '(' GoOption (',' GoOption)* ')'
GoOption ::= 'name' ':' StringLiteral | 'main' | 'background' | 'pinned'
```
<!-- /xr-source -->

`go` is an **expression** returning a `Task<T, E>` handle. It accepts only a call expression; inline logic must be an immediately invoked lambda:

<!-- xr-source:example coro-go-forms -->
```xray @id=coro-go-forms @check
fn worker(id: i64, out: Sender<i64>) { _ = out.send(id) }
fn compute() -> i64 { return 42 }

const (channel, results) = Channel<i64>(2)
var payload = [21]

// Form 1: call an existing function
var t1 = go worker(0, channel)

// Inline logic: a lambda must still form a complete call with explicit arguments
var t2 = go fn(d: Array<i64>) -> i64 {
    return d[0] * 2
}(payload)

// Parameterless inline logic is still a zero-argument lambda call; go { ... } does not exist
var t3 = go fn() -> i64 {
    return compute()
}()

// Optional debugging name
var named = go(name: "worker-1") worker(1, channel)
```
<!-- /xr-source -->

**Pass according to the declaration**: copyable Sendable arguments retain owned logical copies, without an additional copying marker; for a `move` parameter, a container that exists already takes `move` or `copy` as §5.2.4 says. A noncopyable Sendable resource transfers only to a consuming parameter; optional `move resource` marks that same transfer, not a `go` option. Task results must be copyable and Sendable; resources are not Task results:

<!-- xr-source:example coro-move-argument -->
```xray @id=coro-move-argument @check
var data = [10]
var task = go fn(d: Array<i64>) -> i64 {
    return d[0] + 1
}(data)            // retain a logical copy; the caller can still use data
```
<!-- /xr-source -->

`go { ... }` is not syntax. The single call form guarantees that every entry passes through the same argument evaluation, capture plan, and cross-coroutine transfer plan. Use a lambda call for inline logic and handle arguments through their declared READ or consuming mode:

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-003 -->
```xray @check
var n = 10
var task = go fn(x: i64) -> i64 {
    return x + 1
}(n)
```
<!-- /xr-source -->

**Semantics**:
- Every `go` yields `Task<T, E>` where `T` is the return type and `E` is the declared error type, defaulting to `Never`. A Unit result stays Unit, not `null`.
- The runtime schedules the coroutine; it may run in parallel with the code that started it (§10.1).
- `go(name: ...)` only sets the debugging name and does not affect scheduling order.
- `go(background)` starts a background task: once the root task and every non-background task have reached a terminal state, the runtime requests cancellation of the background tasks still running, waits for them to run their `defer` and reach a terminal state, and then ends the program (§10.12). Every task a background task starts, including `go(main)` tasks and `scope` members, is a background task. `background` combines with `main` and `name:`; it decides whether the end of the program waits for the task, not which thread runs it. `go(background)` directly in a `scope` body is a compile error, because the scope already waits for all its members. Writing the same option twice is a syntax error.
- `go(pinned)` starts a task pinned to a thread: the task owns a new OS thread, may suspend, and always resumes on that thread; when the task ends the thread is destroyed and never reused, and the runtime never creates a thread from it. The code that it runs may call a `pinned fn` but no `main fn`, and `Task.isMain()` is false in it (§5.2.11). `pinned` combines with `background` and `name:` and may start a `scope` member; writing it with `main` is a compile error, because `go(main)` already fixes the main thread.
- `go(main)` starts a task on the main thread, and only code on the main thread may write it (§5.2.11). Its arguments and result do not leave the main thread and may be ordinary mutable objects.
- A `go(main)` task and a `go(pinned)` task can run on one thread only, so once ready they never wait for an ordinary task to finish or yield its computation: the main thread and each pinned thread take no ordinary worker's place, and are not lent to ordinary tasks either.
- Uncaught exceptions are stored in the `Task` and rethrown when `await` is called.
- Arguments, owned captures and results must satisfy Sendable by their actual types. Ordinary generics are checked by constraints at the definition and reverified after Checked specialization. Copyable values retain declared logical copies, stopping at class and synchronization identities. Array qualification depends on every element; const, COW, reference counts and a single worker grant no additional Sendable authority. Ref, Slice/MutSlice, Cell and non-Sendable values cannot cross this boundary. Noncopyable Sendable resources transfer only through consuming parameters and do not enter ordinary copyable captures or Task results.
- What `go` runs, a closure or a function, may never use an ordinary outer `var`, for either reads or writes, and a use through another function counts as well (§5.2.8). This rule does not depend on coroutine count or scheduling. Mutable state shared across coroutines must flow through audited `Channel`, `Atomic`, or `sync` handles; direct captured mutation is a compile error.

**Failures with no observer**: `go f()` written as a statement drops its handle. When `E` is not `Never` this is compile error `E0705`, because the business error would have no observer; bind the handle and await it, start the task in a `scope`, or write `_ = go f()` to abandon it explicitly. Observing means `await`, `awaitResult()`, or a `poll()` that returned a terminal state; cancellation is not a failure and is not reported.

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-015 -->
```xray @error=E0705
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() {
    go fail()    // error: E0705
}
main()
```
<!-- /xr-source -->

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-016 -->
```xray @check
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn main() throws(Failure) {
    const task = go fail()
    await task
    scope { go fail() }
    _ = go fail()
}
```
<!-- /xr-source -->

- When a task whose handle was released without being observed ends with a business error, the runtime reports `[Unobserved Error]` and the task's start location on standard error, and the program continues.
- A panic in any task terminates the process at the fault, regardless of handle lifetime or scope membership (§8.2).

### 10.3 `await` — wait for a result

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-02 -->
```ebnf
AwaitExpr ::= 'await' UnaryExpr
```
<!-- /xr-source -->

`await` accepts only `Task<T, E>` and produces `T` on success. Waiting may suspend without blocking an OS thread. An error `E` other than `Never` propagates at the await and must be covered by an ordinary catch or the current function signature.

<!-- xr-source:example coro-await-forms -->
```xray @id=coro-await-forms @check
enum FetchErr { Offline }

fn compute(n: i64) -> i64 { return n * 2 }
fn fetch(url: string) throws(FetchErr) -> string { return url }

fn run(a: string, b: string, c: string) throws(Error) {
    var job = go compute(1)            // Task<i64, Never>
    var n = await job                  // no business error

    var task = go fetch(a)             // fetch declares throws(FetchErr)
    var result = await task

    var tasks = [go fetch(a), go fetch(b), go fetch(c)]
    var results = Task.all(tasks)
    var first = Task.first(tasks)
    var bounded = Task.timeout(task, 1000)
}
```
<!-- /xr-source -->

<!-- xr-source:example coro-first-success -->
```xray @pending
fn fetch(url: string) -> string { return url }

var tasks = [go fetch("a"), go fetch("b")]
var firstOk = Task.firstSuccess(tasks)
```
<!-- /xr-source -->

- The business error type is exactly the Task's `E`; no inference from the spawn site or worker body is needed. Cancellation is not a business error and never enters this type.
- A child propagates enum errors as declared. A successful `null` is a real Optional result. A task panic terminates the process at the fault.
- Task results must be copyable and Sendable. Repeated waits produce logical value copies while preserving class and synchronization identities. Failure to copy a result does not consume or modify the task's terminal outcome.
- **Waiting on a cancelled task**: when the awaited task ends `Cancelled`, the waiter itself enters cancellation unwinding at that `await` (§10.4). It runs its defers, no `catch` clause intercepts the unwinding, the waiter also ends `Cancelled`, and the same rule then applies to whoever waits on it. Cancellation therefore propagates up the chain of waiters and never enters any function's error signature. A waiter whose own cancellation was already requested unwinds at that suspension point under §10.4 as well.
- To observe cancellation without propagating it, use `t.awaitResult()` or `t.poll()`, which report it as the value `TaskResult.Cancelled` (§10.4).

Multiple-task waits use suspending library functions without an `await` prefix:

| Function | Result | Business error type | Other tasks |
|--|--|--|--|
| `Task.all(ts)` | `Array<T>` in input order | `E` | Request cancellation before propagating failure; do not wait for cleanup |
| `Task.first(ts)` | Value or failure of the first task to finish | `E` | Request cancellation before returning or propagating; do not wait for cleanup |
| `Task.firstSuccess(ts)` | First successful value | `TaskFailures<E>` if all fail | Request cancellation before returning or propagating; do not wait for cleanup |
| `Task.timeout(t, ms)` | `T` | `E \| Timeout` | Cancel `t` on timeout |

When an input task ends `Cancelled` and that cancellation was not requested by the aggregate call itself, the waiting rule above makes the caller enter cancellation unwinding: `Task.all` does so when any input is cancelled, `Task.first` when the first input to finish is a cancellation, and `Task.timeout` when `t` is cancelled before the timeout. How cancelled inputs take part in the outcome of `Task.firstSuccess` is frozen together with its mixed-outcome arbitration below.

After selecting an outcome under its own rules, `Task.first`, `Task.firstSuccess`, and the failure branch of `Task.all` request cancellation of the remaining unfinished input tasks before returning or propagating the selected outcome. Their return does not wait for those tasks to terminate or finish their defers. Successful `Task.all` still waits for every input to succeed and returns results in input order.

Remaining tasks retain their original scope and executor ownership. The executor continues to own and drive them to terminal states. An aggregate call does not detach members from their scopes; a scope still waits for all members to terminate and finish cleanup before exit. Code after the aggregate call may therefore overlap cancellation and cleanup, while scope exit remains a complete lifetime boundary. Cooperative cancellation guarantees neither preemption nor a fixed return deadline. External program completion still follows the executor shutdown rules. Cancellation unwinding of the current waiter is unchanged.

Later outcomes of the remaining tasks do not retroactively replace an aggregate result already returned. Their subsequent business errors and cancellation continue through their original owners and applicable channels; early aggregate return cannot discard them. A panic in any task terminates the process. This rule specifies return and cleanup timing. It does not settle the mixed-outcome arbitration for `Task.firstSuccess` described below or change `Task.timeout`.

The first three functions accept homogeneous `Array<Task<T, E>>`, without implicit erasure of heterogeneous result or error types. Use a scope and individual waits for different types. `TaskFailures<E>` records only business failures: task debug names, positions, and error values E. It contains no `Cancelled`. A scope position is the actual member registration ordinal; a library aggregate position is the input position. §10.7 declares the type. Mixed outcomes when no task succeeds in `Task.firstSuccess` require a separate decision.

### 10.4 The `Task<T, E>` handle

`go f(...)` yields `Task<T, E>` where `T` is the return type and `E` is the declared error type, defaulting to `Never`. Handle API:

| Method | Type | Meaning |
|--|--|--|
| `t.cancel()` | `fn()` | Idempotently request cooperative cancellation |
| `t.poll()` | `fn() -> TaskResult<T, E>?` | Nonblocking; `null` while unfinished |
| `t.awaitResult()` | `fn() -> TaskResult<T, E>` | Suspend until terminal; report child business errors as values |

These methods act on the task and leave the handle as it is, so a `const`, a parameter, a field and the variable of a `for` can call them.

<!-- xr-source:example coro-task-handle -->
```xray @id=coro-task-handle @check
fn fetch(url: string) -> string { return url }

const t = go fetch("https://a")
if (t.poll() == null) { print("running") }
const outcome = t.awaitResult()
```
<!-- /xr-source -->

`TaskResult<T, E>` has exactly three terminal variants, `Success(T)`, `Error(E)` and `Cancelled`. Parentheses describe payload types, not construction syntax or field names. The outer Optional of `poll()` represents unfinished work; `Task.timeout` represents timeout as an error. Returning a terminal outcome does not exempt the waiter from its own cancellation unwinding.

Task publication and repeated observation require copyable, Sendable T and E. The task retains its terminal outcome, and each observer receives an independent logical snapshot. Value copies and identity references follow their ownership rules without borrowing a retired executor frame.

**Cancellation** is checked only at suspension points, including `await`, Channel operations, `select`, `Task.yieldNow()`, sleep, IO, the wait for the members at the end of a `scope` (§10.7) and the wait for a `parallel` batch (§15.10). A cancelled task runs its defers and unwinds. No `catch` clause intercepts this, and it does not enter the task function's error signature. A task that waits on it with `await` or an aggregate function enters cancellation unwinding as well (§10.3); `awaitResult()` and `poll()` report `TaskResult.Cancelled` without propagating it. When cancellation unwinding reaches the logical root task the program ends: a standalone program prints an `[Uncaught Cancellation]` diagnostic to stderr and exits with code 1 (matching uncaught errors and panic in §8), while an embedding host ends only the current execution.

`Task.checkpoint()` is a suspension point for long computations and cannot be called in a function that must never suspend. With a pending cancellation request it starts cancellation unwinding from the original request location, even when it does not yield. Otherwise it yields only after the current task has run for a while and returns immediately in every other case. When it yields is an implementation property.

A synchronous call is never cancelled: a function that never suspends always returns, and the request waits for the next suspension point of its caller. A `defer` and the functions it calls mask the current task’s cancellation request, including across suspension during cleanup.

`Task.isCancelled()` returns whether the current task was asked to cancel or its host withdrew the execution. It neither suspends nor delivers the cancellation, so a function that must never suspend may call it, and it still returns `true` while a `defer` masks the request.

An embedding host may withdraw an execution. That asks every task of the execution to cancel, the top-level code and the tasks started afterwards included: a task starts to unwind at its next cancellation point or in the wait it is in, a `defer` masks the request as usual, and a wait during cleanup completes as usual. Once the top-level code has unwound, the execution ends cancelled. The body of a `Thread` has no cancellation points and runs to its end.

Loop backedges are not cancellation checkpoints. Long loops may check `Task.isCancelled()` and finish cooperatively, or call `Task.checkpoint()` to allow scheduling and cancellation; `Task.yieldNow()` yields every time. Runtime heartbeat or watchdog observations do not change these language-level checkpoints; a cancellation request does not guarantee preemption of a non-suspending native/FFI call.

### 10.5 Channel

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-03 -->
```ebnf
ChannelEndpointType ::= ('Sender' | 'Receiver') '<' Type '>'
ChannelNew ::= 'Channel' ('<' Type '>')? '(' Expression? ')'
```
<!-- /xr-source -->

`Channel<T>(n)` constructs a pair of endpoints, `(Sender<T>, Receiver<T>)`. Both endpoints are copyable. All copies of an endpoint share its identity. A `const` binding permits synchronized operations on the protected internal state.

<!-- xr-source:example channel-decl-variants -->
```xray @id=channel-decl-variants @check
const (tx, rx) = Channel<i64>(10)    // buffered, capacity = 10
const (tx0, rx0) = Channel<i64>(0)     // unbuffered (synchronous handshake)
const pair: (Sender<i64>, Receiver<i64>) = Channel(3)   // element type from the type context
```
<!-- /xr-source -->

Capacity defaults to zero. The element type must be known at construction: write `Channel<T>(n)` or provide a type context. It is never inferred from a later `send`.

**API** (note that all method names are **camelCase**):

| Method | Signature | Behaviour |
|--|--|--|
| `send(v)` | `(move T) -> SendResult<T>` | Blocking send; waits for a consumer when full; returns `Sent` once handed over, or `Closed` with the message when the channel is closed |
| `recv()` | `() -> Recv<T>` | Blocking receive; returns `Recv.Closed` when closed and drained |
| `recvOr(default)` | `(T) -> T` | Blocking receive; returns the payload directly, or `default` when closed and drained, without allocating a `Recv<T>` wrapper |
| `trySend(v)` | `(move T) -> TrySendResult<T>` | Non-blocking send; returns `Sent` / `Closed` / `Full`, the last two with the message |
| `tryRecv()` | `() -> Recv<T>` | Non-blocking receive; returns `Recv.Empty` when empty |
| `sendTimeout(v, ms)` | `(move T, i64) -> TrySendResult<T>` | Send with timeout; returns `TrySendResult.Full` with the message when no room appeared in time |
| `recvTimeout(ms)` | `(i64) -> Recv<T>` | Receive with timeout; timeout returns `Recv.Timeout` |
| `close()` | `() -> ()` | Close this endpoint for all aliases; idempotent |
| `isClosed()` | `() -> bool` | Available on both endpoints; advisory only |
| `capacity` | `i64` (property) | Capacity, readable on either endpoint |

**Timeout semantics**: `ms` is a number of milliseconds in an `i64`. Zero or a negative value is already due and performs one queue attempt, so the time left can be passed as it is. There is no upper limit; a duration beyond the range of the monotonic clock waits for the longest duration it can express. `Task.timeout`, the `after` arm of `select`, and `time.sleep` read a duration the same way; an `after` arm already due is a ready arm and takes part in the random choice among ready arms (§10.6). A positive duration establishes one monotonic deadline at the first attempt; repeated waits or registration cannot extend it. The host must supply a valid clock; a failed, zero or backward reading raises `HostError` rather than becoming a timeout. A closed send returns `TrySendResult.Closed`; a closed and drained receive returns `Recv.Closed`. Evaluate the receiver, message and duration once in source order, including Unit message side effects, and retain those values across waits. The first atomic terminal transition arbitrates peer completion against timeout/cancellation; a committed delivery cannot be withdrawn. Both methods conservatively may suspend, including a statically zero duration.

Current implementation qualification of complete type and operation families is specified in §17.

**Payload ownership**: Both endpoints require copyable, storable, Sendable `T`. Sending an ordinary value preserves a logical copy, including independent later Array mutations. Class and synchronization handles retain their shared identity; sending does not clone identity, and `const` never substitutes for Sendable evidence. `send(move x)`, `trySend(move x)` and `sendTimeout(move x, ms)` hand over `x` itself without copying its contents, and `x` is unavailable afterwards; a message that was not sent comes back in the result. When the sending task is cancelled while it waits, the send is withdrawn and the message is released once with it. For a send arm of `select`, see §10.6.

Parameters, fields and return types use `Sender<T>` or `Receiver<T>`. Send methods belong to the sender. Receive methods and iteration belong to the receiver.

**The result of a send**: a send either hands the message over exactly once or gives it back to the caller. `send` returns `enum SendResult<T> { Sent, Closed { value: T } }`; `trySend` and `sendTimeout` return `enum TrySendResult<T> { Sent, Closed { value: T }, Full { value: T } }`, where running out of time and having no room are both `Full`. A closed sender, a closed receiver and the release of every receiver all give `Closed`. A closed channel causes no panic, does not cancel the sending task and throws no business error. A send that is already waiting when the channel closes gets its message back in `Closed` as well.

The result must be used: check it, return it, or discard it explicitly with `_ =` (§4.1). A bare `tx.send(v)` statement is rejected with `E0706`.

<!-- xr-source:example channel-send-closed -->
```xray @id=channel-send-closed @run
fn deliver(tx: Sender<string>, text: string) -> string {
    return match (tx.send(text)) {
        SendResult.Sent => "sent",
        SendResult.Closed { value } => "kept " + value,
    }
}

const (tx, rx) = Channel<string>(1)
print(deliver(tx, "first"))
rx.close()
print(deliver(tx, "second"))
_ = tx.send("third")        // dropped on purpose: delivery does not matter
```
```output
sent
kept second
```
<!-- /xr-source -->

<!-- xr-source:example channel-param-type -->
```xray @id=channel-param-type @check
fn producer(tx: Sender<i64>) {
    _ = tx.send(42)
}
```
<!-- /xr-source -->

**Semantics**:
- **MPMC** (multi-producer, multi-consumer).
- Buffered channel: senders suspend when full; receivers suspend when empty.
- Unbuffered channel: send and receive must rendezvous (synchronous handshake).
- Releasing the last copy of an endpoint closes that end. A sender can call `tx.close()` to finish early; a receiver can call `rx.close()` to announce it will receive no more. Once either end is closed, all three sends return `Closed` with the message and the sending task goes on; messages still in the buffer are released when the receiver closes.
- Once all senders have been released or closed, `recv` returns remaining buffered values as `Recv.Value { value: v }`, then `Recv.Closed`; `recvOr(default)` returns remaining buffered values, then `default`; `tryRecv` returns `Recv.Empty` when empty and not closed.
- `for (msg in rx)` is equivalent to blocking receive until the channel is closed and drained; the loop variable has type `T`. Receivers do not support key-value iteration.
- A local binding retains its reference until scope exit unless ownership has already been handed off (§16.8). `go producer(tx)` gives the task a reference of its own, and the caller keeps its one. With a parameter `out: move Sender<T>` and the call `go producer(move tx)` the caller hands it over.
- Some receive loops end only when the channel is closed: `for (msg in rx)`, a loop that leaves only on `Recv.Closed`, and a direct call of a function that uses its receiver parameter like this. When such a loop or call starts, the current function must not still have a sender of the same channel. On every path that leads there it must have handed over or released all of them, or have closed one; otherwise it is `E0340`. A sender in an alias, a struct, a container, a closure or a `var` counts. When a function receives a sender, any result or value written through `ref` that can carry the sender back also counts. `defer { tx.close() }` runs after the loop, so it does not count as closed. A loop that has another way out, a `break` or a `return`, is not checked; a path that only leads to an error or a panic is no way out.
- The check looks at the current function only. Senders kept in the fields of an object, in module-level bindings or by another function, and calls through a function value, an interface or an overriding method, are left to the deadlock diagnostic `E0701` at run time. Constants of a library module, and bindings of the entry file that a function uses, retain endpoints until the program ends and need an explicit `close()`.

<!-- xr-source:example channel-drain-handed-over -->
```xray @id=channel-drain-handed-over @run
fn producer(out: move Sender<i64>) {
    for (i in 1..4) { _ = out.send(i) }
}

const (tx, rx) = Channel<i64>(1)
go producer(move tx)
var sum = 0
for (x in rx) { sum += x }
print(sum)
```
```output
6
```
<!-- /xr-source -->

<!-- xr-source:example channel-drain-own-sender -->
```xray @id=channel-drain-own-sender @error=E0340
fn producer(out: Sender<i64>) { _ = out.send(1) }

const (tx, rx) = Channel<i64>(1)
go producer(tx)
for (x in rx) { print(x) }    // error: E0340
```
<!-- /xr-source -->

Use a generator (§3.16) for an on-demand stream with one producer and one consumer. Early loop exit or dropping the iterator closes the producer and executes its registered `defer` blocks exactly once. Consumption drives production without another task. For concurrent prefetch, `produce<T>(capacity: i64, source: Iterator<T>) -> Receiver<T>` moves the iterator into an internal pump task. The iterator and `T` must be Sendable, and the iterator’s business error type must be `Never`. Exhaustion closes the stream automatically. After every receiver is released, the pump's send gets `Closed`, and the pump closes the iterator and ends. A panic in a pump terminates the process at the fault, as in any other task (§8.2); it is not delivered to the consumer. The creator receives only the receiver. Use `merge(receivers) -> Receiver<T>` to combine streams. The raw endpoint pair supports many-to-many communication, actor mailboxes and request/reply.

<!-- xr-source:example coro-produce-worker-pool -->
```xray @id=coro-produce-worker-pool @check
fn jobs(n: i64) -> Iterator<i64> {
    for (i in 0..n) { yield i }
}
fn worker(id: i64, jobs: Receiver<i64>) {
    for (job in jobs) { print("worker-${id}: ${job}") }
}
const queue = produce(10, jobs(9))
scope {
    for (id in 1..4) { go worker(id, queue) }
}
```
<!-- /xr-source -->

### 10.6 `select`

`select` multiplexes multiple channel operations. The non-blocking default branch uses `_`.

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-04 -->
```ebnf
SelectStmt ::= 'select' '{' SelectArm+ '}'
SelectArm ::= RecvArm | SendArm | ClosedArm | TimeoutArm | DefaultArm
RecvArm    ::= Identifier 'from' Expression '=>' Block
SendArm    ::= Expression 'to' Expression '=>' Block
ClosedArm  ::= 'closed' Expression '=>' Block
TimeoutArm ::= 'after' Expression '=>' Block
DefaultArm ::= '_' '=>' Block
```
<!-- /xr-source -->

<!-- xr-source:example coro-select -->
```xray @id=coro-select @check
const (tx1, rx1) = Channel<i64>(2)
const (tx2, rx2) = Channel<i64>(2)

select {
    msg from rx1 => { print("got from rx1:", msg) }      // receive arm
    msg from rx2 => { print("got from rx2:", msg) }      // receive arm
    100  to   tx1 => { print("sent 100 to tx1") }        // send arm
    closed rx1 => { print("rx1 closed") }
    closed tx1 => { print("tx1 closed") }
    _ => { print("no channel ready") }                   // default arm (non-blocking)
}
```
<!-- /xr-source -->

**Semantics**:
- A receive arm `name from rx => body` requires a `Receiver<T>` and binds the received payload to `name`. It can no longer become ready once the channel is closed and drained.
- A `closed rx => body` arm is ready when the channel is closed and drained. A `closed tx => body` arm is ready when that sender can no longer hand a message over: either end is closed, or every receiver is released. Neither binds a payload. The contextual marker `closed` remains available as an identifier elsewhere.
- A send arm `value to tx => body` requires a `Sender<T>` and is ready only when the message can be handed over. It is never ready once the channel is closed.
- Every send target needs a `closed tx => body` arm; leaving it out is rejected with `E0707`. The default arm and `after` do not replace it. Several send arms on one target share one `closed` arm. Write the target as a variable or as a field path that starts at a variable, so that both arms can name the same endpoint; store any other expression in a `const` first.
- Copyable Sendable values retain logical copies and identity types retain identity. `move data to tx` moves `data` only when that arm is selected; the other arms can still use `data`.
- The default arm `_ => body` runs immediately when no other operation is ready. Without a default, selection waits for readiness. If every arm is permanently impossible, selection panics.
- In a background task (§10.2), a permanently impossible selection panics only while the program goes on: at once when the root task is waiting, otherwise when the root task next waits. Once the root task has ended, the selection waits for the cancellation of the task, so a program that ends normally does not fail because its last sender is released first. It still panics when a non-background task can never finish without it, and in cleanup code, which cancellation does not interrupt.
- When multiple arms are ready, one is selected randomly.

### 10.7 `scope` — structured concurrency

`scope` means structured concurrency only; use `{ ... }` for ordinary lexical scope. Member tasks are started by `go` within the block, excluding nested function bodies. A block with no such `go` is a compile error with a suggestion to use an ordinary block.

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-05 -->
```ebnf
ScopeStmt ::= 'scope' ('(' 'isolated' ')')? Block
```
<!-- /xr-source -->

Both forms are statements and wait for all members to terminate and finish cleanup before exit. Business errors propagate at the exit boundary and must be covered by an enclosing ordinary catch or function signature. Calls within the body follow the same rule. An ordinary catch protects its lexical body. Nested functions and closures use their own signatures.

A panic in any member terminates the process at the fault (§8.2). This table specifies business-error handling.

| Form | On child business error | On exit |
|--|--|--|
| Default `scope` | Cancel remaining siblings | Propagate the first successfully published business error from the body or a child |
| `scope(isolated)` | Let siblings continue | Propagate a body business error directly, or aggregate child business errors as `TaskFailures<E>` when no body business error exists |

Let B be the business errors escaping the body after local catches, including errors raised by handlers, and E the union of the declared error types of direct go children. Default scope has complete business error type `B | E`; isolated scope has `B | TaskFailures<E>`, with no child business aggregate channel when E=Never. Both forms have business error type Never when B and E are Never. This empty-channel rule does not define `TaskFailures<Never> = Never` in every type position. `try?` / `try!` can remove business escape, but cannot intercept a panic. The full escaping set must still fit the enclosing function's declaration.

On normal completion, execute the body’s `defer` blocks, then release its local bindings, then join the members, including any started by a body `defer`. A worker pool whose scope holds the last sender can therefore terminate through automatic closure. This order governs the timing of reference release. A body error or an outward return/break/continue cancels and drains accepted members in both forms. An isolated child failure alone does not cancel siblings. A pending normal control transfer must own its value and retain the body frame and valid loans; it is fulfilled only after draining finds no higher-priority failure. Other failures retain their original payloads for secondary diagnostics and release under unique ownership. When an isolated body error propagates directly, child business errors are secondary diagnostics; the body error is not implicitly wrapped.

`TaskFailures<E>` is a built-in type with this declaration:

<!-- xr-source:example coro-task-failures -->
```xray @id=coro-task-failures @fragment
export struct TaskFailure<E: Error> {
    name: string
    position: i64
    error: E
}
export enum TaskFailures<E: Error> { Failed { errors: Array<TaskFailure<E>> } }
```
<!-- /xr-source -->

Each member that ended with a business error has one entry, in the order of `position`. `position` counts every member that the scope took on from 0, including those that succeeded or were cancelled. `name` is the name given by `go(name: ...)`, or that of the function without one. The type has a single variant, so `e.errors` reads the list of a caught value without a `match`.

<!-- xr-source:example coro-scope-isolated -->
```xray @id=coro-scope-isolated @run
enum Refused { Missing, Limit { most: i64 } }
fn load(part: i64) throws(Refused) {
    if (part == 1) { throw Refused.Missing }
    if (part == 2) { throw Refused.Limit { most: 8 } }
}
fn loadAll() throws(TaskFailures<Refused>) {
    scope(isolated) {
        go load(0)
        go(name: "second") load(1)
        go load(2)
    }
}
fn main() {
    try { loadAll() } catch (e) {
        for (failure in e.errors) {
            print(failure.position, failure.name)   // 1 second，然后 2 load
        }
    }
}
main()
```
```output
1 second
2 load
```
<!-- /xr-source -->

<!-- xr-source:example coro-scope -->
```xray @id=coro-scope @check
fn worker(n: i64) -> i64 { return n + 1 }
fn main() {
    var x = 1
    { var x = 10; print(x) }
    print(x)
    scope {
        go worker(1)
        go worker(2)
    }
}
main()
```
<!-- /xr-source -->

Current implementation qualification of complete type and operation families is specified in §17.

Scope-induced child cancellation is not a failure, and independently cancelled members are not wrapped as business errors or aggregate items. The wait for the members after a body completes normally is a suspension point: it checks for a cancellation request before it begins, and a cancellation can end it while it lasts. When the parent enters cancellation unwinding there or in the body, the scope cancels and drains all members and then continues the uncatchable parent cancellation; a member failure that appears after that is a secondary diagnostic. A cancellation request alone does not mutate frames, resume positions or terminal state.

A default scope ends for the reason that was established first. Once a member failure is recorded, cancellation unwinding that then reaches the body or the wait goes no further than the scope boundary, whether it came from a sibling that the scope cancelled, from another cancelled task (§10.3) or from a request to the parent: the scope still cancels and drains the remaining members and then propagates the first failure under the table above. A request to the parent stays in force and takes effect at the next suspension point after the scope.

The wait on leaving the body through an error, `return`, `break`, `continue` or a cancellation is cleanup and is shielded from cancellation. A scope inside a `defer` also waits until its members have ended.

Panic escaping cleanup always follows the terminal rule in §8.2.5. Keep handles for individual waits or use §10.3 library functions when values are needed. A `go` outside a scope starts an independent task.

### 10.8 `move` — Ownership Transfer

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-06 -->
```ebnf
MoveExpr ::= 'move' Identifier
```
<!-- /xr-source -->

`move x` guarantees transfer without copying and invalidates the source binding. Sources are initialized local variables, local constants and consuming parameters of the current function, with no active loan crossed. Fields, indices, call results, module bindings and READ/ref parameters cannot be sources. A rejected move preserves source state.

Copyable Sendable values crossing tasks preserve logical copies. Noncopyable Sendable resources transfer through consuming parameters. Movement requires no single physical reference to the graph, and subsequent mutations still obey value semantics and COW. Implicit last-use movement and explicit movement have the same observable result, as specified in §2.14.5, §7.3 and §16.8. Current implementation qualification is specified in §17.

### 10.9 Synchronization Primitives

`const` fixes the binding and its value-semantic components, while reachable classes and synchronization handles retain identity. Shared mutable identities are accessed through synchronized operations. Explicitly imported `sync` serves coroutines, and `sys.Os*` serves OS-thread contexts.

| Primitive | Contract |
|--|--|
| `Sender<T>`, `Receiver<T>` | Synchronized sending or receiving of Sendable values |
| `Atomic<T>` | Internal mutation through controlled atomic methods |
| `sync.Mutex<T>` | `lock<U>(body: fn(ref T) -> U) -> U`; `tryLock` is the same but returns `U?`; `snapshot() -> T where T: Copyable`; `exchange(next: move T) -> T` |
| `sync.RwLock<T>` | `read<U>(body: fn(T) -> U) -> U`; `write<U>(body: fn(ref T) -> U) -> U`; `tryRead` and `tryWrite` are the same but return `U?`; `snapshot` and `exchange` are those of `Mutex` |
| `sys.OsMutex` | `withLock(body: fn())`, `tryWithLock(body: fn()) -> bool` |
| `sys.OsRwLock` | `read(body: fn())`, `write(body: fn())` |
| `sys.OsCondvar` / `sys.OsBarrier` / `sys.OsOnce` | Waiting and one-time execution that block an OS thread |

`Mutex<T>` and `RwLock<T>` guard one `Sendable` value, and only the methods in the table can use it:

- The `ref T` of a writing callback is the value in the lock. The callback can edit it in place or replace it whole. A reading callback can only read. Both borrows end when the callback returns and cannot be stored or returned. To take content away, write `copy` in the callback or call `snapshot`, which returns a copy; `exchange` puts a new value in and returns the one that was there.
- The callback cannot suspend. It therefore cannot `await`, `sleep`, wait for a Channel or take another `sync` lock, which is a compile-time error. To wait, first take what you need out of the lock, let the callback return, and then wait. The lock is released when the callback returns; there is no separate lock or unlock operation.
- A task that waits for a lock is suspended and leaves its worker available. It can be cancelled while it waits, which affects neither the lock nor other waiters. The lock goes to whichever task takes it first, not in order of arrival. While a writer waits, later readers queue behind it.
- `tryLock`, `tryRead` and `tryWrite` do not wait. When they cannot have the lock, they do not run the callback and return null. They may also fail while another task is just taking or releasing the lock.

A callback of a `sys.Os*` lock cannot suspend either. These locks hold no data, a waiter keeps its OS thread, and the lock is released when the callback returns. Current entry-point qualification is specified in §17.

A thread that holds an OS lock must not wait for another thread, because the two could wait for each other and neither would go on. The callbacks of `OsMutex` and `OsRwLock`, the reading one included, and the callback of `OsOnce.call` hold a lock. These callbacks cannot suspend, so they cannot call `parallel` (§15.10) either, which is a compile-time error. While a lock is held, these operations panic (`E0445`), whether or not they would have to wait this time:

- Taking any OS lock with `withLock`, `read` or `write`, including the one already held
- `OsOnce.call`, even after its callback has ended
- `OsBarrier.wait`
- `Thread<T>.join()`, even after the thread has ended

`tryWithLock` does not wait and is allowed anywhere. `OsCondvar.wait` and `waitFor` let go of the mutex they name while they wait. That mutex must therefore be the only OS lock the thread holds, and they panic in the same way when it is not.

`OsBarrier.wait`, `OsCondvar.wait` and `waitFor` go on only when another caller has done something, and they keep their OS thread until then. Ordinary tasks share a few OS threads. If they all waited like this, the task that should do it could be left without a thread. Only code with an OS thread of its own may therefore call them: the main program, a `sys.Thread` and a `go(pinned)` task. In an ordinary `go` task and in a callback of `parallel` they panic (`E0445`); tasks wait for each other with `sync.Barrier` and `sync.Condvar`. The other OS locks wait only for a callback that is already running and cannot suspend, so tasks may use them.

#### `Atomic<T>` — lock-free atomic type

`Atomic<T>` wraps `i64`, `f64`, or `bool`, allocated on the system heap, using C11 atomic instructions for lock-free cross-coroutine reads and writes.

**Declaration constraint**: name an `Atomic<T>` handle with `const`; its atomic methods come from an audited synchronized interior-mutation capability.

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-010 -->
```xray @check
const counter = Atomic(0)         // Atomic<i64>
const flag = Atomic(false)        // Atomic<bool>
const rate = Atomic(3.14)         // Atomic<f64>
```
<!-- /xr-source -->

**Method overview** (full signatures in §14.19):

| Method | Description |
|---|---|
| `load(ord?)` | Atomic read |
| `store(val, ord?)` | Atomic write |
| `add(val, ord?)` / `sub(val, ord?)` | Atomic add/subtract (i64/f64) |
| `fetchAdd(val, ord?)` / `fetchSub(val, ord?)` | Atomic add/subtract returning old value |
| `swap(val, ord?)` | Atomic swap, returns old value |
| `compareExchange(expected, desired, ord?)` | CAS, returns `(old, bool)` |
| `toggle(ord?)` | Atomic negate (bool), returns old value |
| `toString()` | Returns string representation of current value |

#### `Ordering` enum

All methods accepting an `ord?` parameter take an `Ordering` enum to specify memory ordering. Default is `SeqCst` (strongest guarantee).

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-011 -->
```xray @fragment
enum Ordering {
    Relaxed,          // No cross-thread ordering guarantee
    Acquire,          // Read barrier
    Release,          // Write barrier
    AcquireRelease,   // Read-write barrier
    SeqCst,           // Sequential consistency (default)
}
```
<!-- /xr-source -->

The `Ordering` enum is automatically injected by the compiler (prelude); no import is needed. Low-level intrinsics read the declaration-order tag and do not rely on user-visible backing values.

Copies of an `Atomic` handle share one atomic object; each construction creates an independent object, and different instances of one program do not share objects created by module initialization. Value atomic operations are guaranteed lock-free, not wait-free, and are never implemented with a mutex.

| Operation | Legal memory orders |
|---|---|
| load | Relaxed / Acquire / SeqCst |
| store | Relaxed / Release / SeqCst |
| add/sub/fetchAdd/fetchSub/swap/toggle/compareExchange | All five Ordering variants |

Omitting the ordering selects `SeqCst`. Only prelude `Ordering` values are accepted; a user enum with the same name is a different type and cannot act as a memory order. A memory order known to be invalid at compile time (for example `load(Ordering.Release)`) is a compile error. An invalid order supplied at run time ends the current execution after the receiver and all arguments are evaluated in source order and before any atomic read or write; atomic state is unchanged, and no `catch` clause intercepts it.

compareExchange is strong CAS and returns a real `(T, bool)` Tuple without visible spurious failure. One ordering determines the success/failure pair:

| ordering | Success | Failure |
|---|---|---|
| Relaxed | Relaxed | Relaxed |
| Acquire | Acquire | Acquire |
| Release | Release | Relaxed |
| AcquireRelease | AcquireRelease | Acquire |
| SeqCst | SeqCst | SeqCst |

On failure the operation returns the value actually observed and writes nothing; on success it returns the value before the write. A failure or cancellation that happens after a successful CAS does not roll the write back.

i64 addition and subtraction wrap modulo 2^64 as in §2.3.1. f64 construction, load, store, swap and compareExchange preserve all binary64 bits; compareExchange normalizes NaNs at the observed comparison before comparing bits: positive and negative zero differ, while every NaN sign/payload matches the same positive canonical quiet NaN. This observation rule does not canonicalize ordinary copying, parameters or storage on every step. This does not change ordinary floating-point `==`. f64 addition and subtraction round as in §2.3.2 and, when racing other writes, recompute from the latest value until they succeed. `toString()` reads one `SeqCst` snapshot.

When the target cannot provide lock-free atomics of the required width, a program that uses `Atomic` is rejected at build or load time; it never falls back to a locking implementation.

> `Ordering` describes the memory order of **one atomic operation**; that alone is not enough to derive program behaviour. How these values combine with the language-level synchronisation edges of channels, `go`, `await`, `scope` and `const` publication into happens-before is defined in §16.9, which also governs ordinary concurrent code that never mentions `Ordering`.

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-012 -->
```xray @check
const counter = Atomic(0)
counter.store(42, Ordering.Release)
var val = counter.load(Ordering.Acquire)
```
<!-- /xr-source -->


### 10.10 `Task.yieldNow()` — yield the CPU

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-07 -->
```ebnf
TaskYieldCall ::= 'Task' '.' 'yieldNow' '(' ')'
```
<!-- /xr-source -->

<!-- xr-source:example coro-yield-loop -->
```xray @id=coro-yield-loop @check
fn do_chunk(i: i64) { }

for (i in 0..1000) {
    do_chunk(i)
    Task.yieldNow()                // explicit safepoint, lets other coroutines run
}
```
<!-- /xr-source -->

`Task.yieldNow()` is a cooperative scheduling point, equivalent to an explicit safepoint where the scheduler can run other coroutines and observe cancellation. `yield expr` is reserved for generator value production; bare `yield` is rejected.

The call accepts no value or type arguments and returns unit; ordinary functions need no async annotation. A lexical binding shadowing `Task` is resolved normally and cannot silently invoke the scheduling primitive.

The two share a word root but are not the same suspension: `Task.yieldNow()` yields to the scheduler (can migrate OS threads, is a cancellation point, propagates to callers along call edges), while `yield expr` transfers symmetrically back to the driver (none of those hold). See §3.16.1 for the point-by-point comparison. Generator suspension and close follow §3.16.2–§3.16.3.

### 10.11 Concurrency Safety Model

The data-race-freedom guarantee of the safe subset and its explicit escape hatches are specified in §16.9.5. Cross-task data transfer obeys the language rules below, with current entry-point qualification in §17.

| Rule | Contract |
|--|--|
| Sendable | The complete cross-task type satisfies Sendable, copyable values preserve logical copies and identity types retain identity |
| `go` captures | Outer `var` bindings cannot be captured, so required values pass as explicit arguments |
| Shared mutable identities | Access uses synchronized operations such as Channels, Atomics or locks |

#### 10.11.1 Safety Boundary and C Callbacks

Raw memory access and the address validity, alignment and aliasing of `Ptr<T>` / `MutPtr<T>` remain the responsibility of the `unsafe` author. `mem.volatileLoad`, `volatileStore` and `pageAlloc` grant no ownership or synchronization guarantee.

`sys.Thread` bodies and `CFn` callbacks may execute on arbitrary OS threads. Reachable Xray values obey the same Sendable and publication rules, completing promotion under §16.9.4 before another thread accesses them. External concurrent raw-pointer access remains the caller's responsibility. An external callback cannot assume a current coroutine, worker or scheduler. The safety boundaries and implementation qualification of these interfaces are specified in §16.9.5 and §17.

### 10.12 Logical root task and reachable runtime capabilities

A program has one logical root task: the top-level code of its entry module. A function that cannot suspend always runs as an ordinary call and never gains a hidden coroutine context, frame, safepoint or current-task query.

- An ordinary (non-root) function does not wait for the tasks it started with `go` when it returns; structured waiting in `scope` follows §10.7.
- Dropping the last `Task` handle neither cancels nor blocks the task; it runs to its terminal state.
- After the root task's body ends, the program runs every non-background task already started to its terminal state, then cancels the background tasks still running (§10.2) and waits for them to reach a terminal state, and only then reports completion; an ordinary child failure does not replace the root outcome. A background task cancelled because the program ends is not an unobserved failure.
- While a non-background task has not reached a terminal state, and every remaining task is waiting with no external event able to wake any of them, the program ends with an error instead of hanging. When only background tasks are left waiting, the program ends as the previous rule says, without an error.
- While the program waits for tasks after the root task ended, SIGINT (Ctrl-C) first lists the tasks keeping the program running (number, name, start, and where each waits or that it runs), then takes SIGINT's own action; a process that inherited SIGINT as ignored keeps ignoring it. When the environment variable `XRAY_ALIVE_REPORT_MS` is a positive number, the same list is also written once the wait has lasted that many milliseconds, and the program goes on.
- The complete terminal outcome published across a Task boundary must satisfy the owned and Sendable rules, not only the success value `T`: a business error is checked across the payloads of every variant of its enum, not only the variant actually thrown; a generic error type must be constrained to both `Error` and `Sendable` at its definition.
- A `class` is not Sendable by default. A class that explicitly writes `implements Sendable` must have only Sendable fields, and those fields cannot be rebound after construction, except for the `unsafe` fields of the standard library (§5.2); copying such an object preserves its identity. An ordinary interface with the same name cannot stand in for Sendable.

Runtime capabilities propagate only from final artifact roots such as the executable entry and manifest-selected C exports. An unreachable helper containing `go`, `await`, or Channel operations does not force the artifact to link a scheduler, timer, netpoll, or hosted runtime.

A hosted target selects a NONE / SINGLE / MULTI scheduler from the verified entry plan. A freestanding target remains coroutine-runtime-free when reachable code needs only core. If reachable code needs task/frame allocation, submit, park/wake, timer, interrupt completion, or an executor pump, the target manifest must provide a versioned provider ABI and the required hooks; missing capabilities fail before generation or linking. The provider is a target/build contract and introduces no `async main`, `static main`, or freestanding-only source-language keyword.
### 10.13 Task context: `ContextKey` and `provide`

Values such as a request ID, a tracing span or log fields must reach through a whole call chain and the tasks it starts, without becoming a parameter of every function. Such values live in the task context, which travels with the task: a `ContextKey<T>` declares a key, `provide` supplies its value within a block, and `get()` reads it.

<!-- xr-source:grammar 011-10-concurrency-and-coroutines-grammar-08 -->
```ebnf
ProvideStmt ::= 'provide' '(' ProvideEntry (',' ProvideEntry)* ','? ')' Block
             // provide is recognized at the start of a statement when '(' follows
             // and the matching ')' is followed by '{' on the same line.
ProvideEntry ::= KeyPath ':' Expression | '...' Expression
KeyPath ::= Identifier ('.' Identifier)?
```
<!-- /xr-source -->

- **Declaration**: `ContextKey<T>(default)` is named by a `const`; `T` must be Sendable. The `ContextKey` object itself is an identity (the key); the constructor argument is the default value `get()` returns when nothing is provided, not the key's name.
- **Recognition**: `provide` is a contextual keyword recognized only at the start of a statement when `(` follows and the matching `)` is followed by `{` on the same line; elsewhere `provide` is an ordinary identifier.
- **Entries**: a key path must resolve to a `const` binding of a `ContextKey<T>`: a local, a binding of the current module, a name-imported export or a module-qualified export. Parameters, `var` bindings and expression results are rejected. The value has type `T`. A `...e` entry spreads a `Context` snapshot; `e` must have type `Context`. A trailing comma is allowed and entries may span lines; an empty list is a compile error.
- **Duplicates**: two explicit entries for the same key in one statement header are a compile error. Where a spread overlaps an explicit entry or another spread, the later entry overrides the earlier one.
- **Evaluation**: entries, including the operands of `...`, are evaluated left to right in the outer context. If any fails, the error propagates as usual and no binding takes effect; after all succeed they take effect together in written order, so in `provide (a: 10, b: a.get())`, `b` receives the outer value of `a`.
- **Inside and leaving the block**: calls inside the block and tasks started inside it read these values; `return`, `break`, `continue`, `try` and `defer` behave as usual, and a `go` in the block still belongs to the enclosing `scope`. Leaving the block, including by unwinding, restores the context in effect on entry, and a nested `provide` affects only its inner block.
- **Reading**: `k.get()` gives the default when no binding is in effect. Bindings cannot be modified and there is no `set`; for mutable per-request state, bind a mutable Sendable object. A `ContextKey` has no string display; read the value with `k.get()`.
- **Inheritance**: `go` (with any options), `scope` members and `sys.Thread.spawn` copy the current bindings when they start; a later rebinding in the parent does not affect children already started.
- `sys.ThreadLocal` travels with the thread and serves `sys.Thread` and runtime components; context that travels with the task uses `ContextKey`.

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-017 -->
```xray @run
const trace = ContextKey<i64>(7)
fn report(out: Sender<i64>) { _ = out.send(trace.get()) }
fn main() {
    const (tx, rx) = Channel<i64>(1)
    provide (trace: 10) {
        go report(tx)
    }
    print(trace.get())
    print(match (rx.recv()) { Recv.Value { value: n } => n, _ => -1 })
}
main()
```
```output
7
10
```
<!-- /xr-source -->
**Snapshots**: to hand one task's context to another task, use a `Context` snapshot.

- **`Context`**: a prelude class that implements Sendable. It cannot be constructed, has no public members and has no string display.
- **`Context.current()`**: captures the current task's whole binding chain in constant time. A snapshot holds only entries bound by `provide`, never defaults.
- **Spreading**: `provide (...ctx) { }` lays the innermost entry of each key in the snapshot over the current context; keys the snapshot does not mention keep their current values.
- A snapshot is a Sendable value: it can be handed to another task or thread and spread there. Values are read only with `k.get()` and set only with `provide`; there is no `ctx.get(k)` or `ctx.with(k, v)`.

<!-- xr-source:example 011-10-concurrency-and-coroutines-example-018 -->
```xray @run
const traceId = ContextKey<string>("-")
const region = ContextKey<string>("-")

fn show() {
    print("${region.get()} ${traceId.get()}")
}

fn work(request: Context) {
    provide (traceId: "idle", region: "eu") {
        provide (...request) {
            show()
        }
        show()
    }
}

fn accept() {
    const request = Context.current()
    const handler = go work(request)
    await handler
}

provide (traceId: "req-7") {
    go accept()
}
```
```output
eu req-7
eu idle
```
<!-- /xr-source -->

### 10.14 Work handed to the main thread: `inbox`

A window, a dialog or the program itself owns an `Inbox` and registers on the main thread what it does with the values that arrive. Other tasks only get an endpoint to hand values over, and neither the handler nor the objects that it uses. It needs `import { Inbox } from inbox`.

<!-- xr-source:example coro-inbox -->
```xray @id=coro-inbox @run
@entry(main)
import { AskResult, Inbox } from inbox

class Output { lines: Array<string> = [] }

const inbox = Inbox()
const output = Output()
const lines = inbox.onMessage<string>(64, fn(text) { output.lines.push(text) })
const progress = inbox.onLatest<i64>(fn(percent) { output.lines.push("${percent}%") })
const confirm = inbox.onRequest<string, bool>(8, fn(path) { return path != "keep.txt" })

fn work(lines: Sender<string>) -> i64 {
    _ = lines.send("first")
    _ = lines.send("second")
    return 2
}
print(await go work(lines))

_ = progress.publish(10)
_ = progress.publish(90)
print(match (confirm.ask("keep.txt")) {
    AskResult.Answered { value } => value,
    _ => false,
})

inbox.close()
print(lines.isClosed(), progress.isClosed())
```
```output
2
false
true true
```
<!-- /xr-source -->

| Registration | Gives | While it lasts |
|--|--|--|
| `onMessage<T>(capacity, handler)` | `Sender<T>` | handles the values one by one in the order of arrival; `capacity` of them can wait, and then a sender waits |
| `onLatest<T>(handler)` | `Latest<T>` | keeps one waiting value, which a new one replaces; the last one published always arrives |
| `onRequest<Q, R>(capacity, handler)` | `Requests<Q, R>` | answers one by one in the order of arrival with what the handler returns |

- **Who may do what.** `onMessage`, `onLatest`, `onRequest` and `close` are `main fn`. The three endpoints are Sendable, so every task may have them. `T`, `Q` and `R` have to be Sendable and copyable.
- **Handlers.** Their type is `escaping suspend main fn`: they run on the main thread, may wait, may change the objects of the main thread and may not throw. One handler of a registration runs at a time. While it waits, the values after it queue and other registrations go on. A handler cannot wait for a new request of its own registration, which ends with `E0701`.
- **`publish(value)`** never waits and gives a `SendResult<T>`. That a value was sent says that it was handed over and not that it was handled, which holds for all three endpoints.
- **`ask(question)`** waits for a place and for the answer and gives an `AskResult<Q, R>`: `Answered { value }` with what the handler returned, `Closed { question }` with the question when the Inbox closed before it took it, and `Abandoned` when it closed before the handler returned, which may have begun. A question whose task is cancelled before the handler begins is skipped.
- **Closing.** `close()` takes effect at once: no handler begins any more, the values that wait are released, a sender that waits for a place gets its value back, and a handler that waits is cancelled there and runs its `defer`. A handler may close the `Inbox` that runs it and goes on to its next suspension point. What is registered afterwards has an endpoint that is closed from the start. Tasks that a handler started go on.
- **Lifetime.** A registration ends with its `Inbox`, whoever still keeps an endpoint. When its last sender is released it handles what it has taken and ends as well. A registration does not keep the program running: once all other tasks have ended, the program exits as usual.
<!-- /xr-spec:en -->
