---
id: spec.15_standard_library
order: 016
---

<!-- xr-spec:cn -->
---

## 15. 标准库概览 (Standard Library)

> 实现参考：`stdlib/defs/*.def`、纯 Xray `stdlib/<module>/<module>.xr` export、`stdlib/types/*.xr` native type 声明，以及合并这些来源的 `scripts/gen_api_inventory.py`。
> MCP knowledge 和 API inventory 使用 source-derived inventory。
> 详见 [附录 D stdlib 模块索引](#d-stdlib-模块索引)。

> **真实 stdlib 模块清单**（26 个，源码：`stdlib/<module>/*.xr`）：
>
> `base64`、`cluster`、`compress`、`crypto`、`csv`、`datetime`、`encoding`、`http`、`inbox`、`io`、`log`、`math`、`mem`、`net`、`os`、`parallel`、`path`、`runtime`、`sync`、`sys`、`time`、`toml`、`url`、`ws`、`xml`、`yaml`。
>
> 无需显式导入的 prelude 名称包括 `Array`、`Atomic`、`OsBarrier`、`Channel`、`OsCondvar`、`TestFailure`、`JSON`（含 `JSON.Value` / `JSON.Object`）、`Map`、`OsMutex`、`OsOnce`、`Path`、`Range`、`Regex`、`OsRwLock`、`Set`、`Thread`。`Array<u8>` 是 `Array` 的具体化；`DateTime`、`Logger`、`NetConn`、`NetListener` 等模块类型需要从对应模块导入。详见 §1.5.6 / §2.2。

### 15.1 文件 IO 与系统

| 模块 | 主题 | 关键 API |
|--|--|--|
| `io` | 文件 IO + 文件系统 | `readFile` `writeFile` `lines` `readLines` `readFileBytes` `writeFileBytes` `exists` `mkdir` `mkdirp` `remove` `readDir` `stat` `readStdin` `File` `BufReader` `BufWriter` `IoError` |
| `path` | 路径操作 | `Path`（方法 `join` `parent` `name` `stem` `extension` `normalize` `relativeTo` `resolve` `isAbsolute` `hasRoot` `hash` `toString`）；`separator` `isSeparator` `splitList` `joinList` |
| `os` | 操作系统接口、环境与子进程 | `platform()` `arch()` `eol` `args()` `argsBytes()` `env()` `envBytes()` `environment()` `setEnv()` `unsetEnv()` `exit()` `pid()` `parentPid()` `cwd()` `homeDir()` `tempDir()` `hostname()` `username()` `cpuCount()` `run()` `runShell()` `start()` `startDetached()` `pipe()` `kill()` |

> xray **没有**独立的 `fs` 模块，文件系统操作在 `io` 中；进程参数、环境变量和子进程在 `os` 中（见 §16.5）；改变工作目录使用 `io.chdir`。
> `os.platform()` / `os.arch()` 报告程序的目标平台；`os.eol` 和 `path.separator()` 由平台派生。

#### 15.1.1 文件操作的失败

`io` 的操作失败时抛出 `io.IoError`，不用返回值表示失败。`IoError` 的变体有 `NotFound`、`PermissionDenied`、`IsDirectory`、`NotDirectory`、`InvalidUtf8`，以及覆盖其余原因的 `Failed`。每个变体都带被拒绝的路径；`Failed` 另有操作名和可读的原因。`io.describe(e)` 给出一行说明。`os.chdir` 使用同一错误类型。

只有 `exists`、`isFile`、`isDir`、`isSymlink` 以 bool 回答，查询不到时为 `false`。

- `File.open(path, mode)` 的模式为 `Read`、`Truncate` 或 `Append`，默认 `Read`。`read(maxBytes)` 返回至多 `maxBytes` 个字节，空数组表示到达末尾。`write` 写完全部字节才返回。
- `File` 声明为 `move struct`（§5.4.3）：一个打开的文件只有一个持有者，借给别的函数用时直接传入。读取期间不能在同一次调用中把这个文件交给另一个形参或借给它改写。`File.close(move file)` 关闭它，并在最后一部分没有写成功时抛出错误；之后原名字不能再用。直接丢弃的文件也会关闭，但不报告错误，所以写过的文件应当显式关闭。关闭 `File.stdin()`、`File.stdout()`、`File.stderr()` 得到的文件不会关闭进程的标准流。
- `BufReader` 与 `BufWriter` 接管文件：`BufReader(move file)`。它们的 `close()` 关闭文件，可重复调用。
- `BufReader(file).readLine()` 在末尾返回 `null`，行尾的 `\n` 或 `\r\n` 不属于行内容。不是合法 UTF-8 的行抛出 `InvalidUtf8`。
- `io.lines(path)` 返回 `Iterator<string, io.IoError>`。首次推进迭代器时才打开文件。每次按 `readLine()` 的规则读一行，保留空行。文件末尾的换行不额外产生一行。打开或读取失败时，迭代抛出带路径的 `IoError`。读完或丢弃迭代器会关闭文件。需要全部行时用 `io.readLines(path)`。
- `BufWriter(file, capacity)` 的字节在 `flush()` 或 `close()` 之后才全部交给文件。写入失败后，后续操作抛出同一错误。没有 `flush` 或 `close` 就丢弃的缓冲不会写出。
- `copyFile` 在源打开之后才触碰目标，权限位随内容一起复制。源不可读，或源和目标是同一个文件时，目标不变；复制中途失败时，目标可能只写入了一部分。
- `stat` 返回 `FileStat`，其中时间以毫秒计，从 1970-01-01 起算；`mode` 为 12 个权限位。
- `print` 与 `io.writeStdout` 写入同一条 stdout，先后次序与调用次序一致。

### 15.2 网络

| 模块 | 主题 | 关键 API |
|--|--|--|
| `net` | TCP / UDP / TLS socket + DNS | `listen` `dial` `accept` `readInto` `readBytes` `writeBytes` `copy` `copyBidirectional` `setDeadline` `lastError` `lookup` `TlsClientContext` `TlsServerContext` `NetConn` `NetListener` |
| `http` | HTTP / HTTPS 客户端 + 服务端 + HTTP/2 | `request` `h2Request` `listen` `router` `routeHandler` `requestText` `responseText` `parseResponseText` |
| `ws` | WebSocket | `connect` `serve` `send` `recv` `recvTimeout` `close` `parseFrame` `parseUrl` `parseUpgradeRequest` `clientHandshakeRequest` |
| `url` | URL 解析、查询参数与百分号编码 | `Url` `QueryParams` `encode` `encodeForm` `decode` `decodeForm` `decodeLossy` `decodeFormLossy` |

> DNS 查询通过 `net.lookup(host)` 完成；没有独立的 `dns` 模块。

#### 15.2.1 TCP 数据路径

`net` 的 TCP API 明确区分三类数据路径：

- `read(conn)` / `write(conn, data)`：消息型路径，把 payload 暴露为 Xray `string`，适合协议解析、文本处理和需要检查内容的逻辑。
- `readInto(conn, bytes, maxlen?)` / `writeBytes(conn, bytes)`：可复用 `Array<u8>` buffer 路径，适合二进制协议热路径，避免为每个包创建临时字符串。
- `net.copy(src, dst)` / `copyBidirectional(a, b)`：流式 native 路径，payload 保持在可复用 C buffer 中，适合 proxy、relay、`net.copy(conn, conn)` echo 和其他不需要语言层查看每个字节的高吞吐场景。

设计原则：raw stream 不应为了“经过语言层”而创建临时字符串；只有业务逻辑需要看数据时才使用字符串 API。

TCP 等待操作使用协程友好的 netpoll 路径。`setReadDeadline(conn, deadline)`、`setWriteDeadline(conn, deadline)`、`setDeadline(conn, deadline)` 和 `setAcceptDeadline(listener, deadline)` 接受 `time.monotonic()` 毫秒 deadline；超时后操作按自身返回形态返回 `null` 或 `-1`，并通过 `lastError(handle)` / `lastErrno(handle)` 暴露诊断原因。接受期限限制等待新连接的时间。系统已接受连接后，即使交付时已到期，调用方仍能取得该连接。同一连接同时最多有一个读和一个写，TLS 连接同时只有一个操作；多出的操作立即返回同样的失败形态，`lastError` 为 `Invalid`，不影响正在进行的操作。

`shutdownRead(conn)`、`shutdownWrite(conn)` 和 `shutdown(conn)` 暴露 TCP 半关闭语义。通用 proxy/relay 应优先使用 `copyBidirectional(a, b)`，它会在单向 EOF 后半关闭对端写侧，并返回两个方向的字节统计。

`dial` 和 `sendTo` 的时限从查询域名开始算，超时抛出 `NetError.Timeout`。查询域名的任务挂起等待，取消立即生效；同时进行的查询最多 64 个，其余排队。

TLS 客户端连接统一使用 `dial(host, port, DialOptions(timeoutMs, true, alpnProtocols))`；需要自定义 CA、客户端证书或 STARTTLS 时使用 `TlsClientContext`。`TlsServerContext` 接受按服务端优先级排列的 ALPN 列表，`negotiatedProtocol(conn)` 返回双方协商的协议或 `null`。ALPN 只配置协商能力，是否接受选中结果仍由 HTTP/2、WebSocket 等协议模块决定。TLS read/write/copy 与 plain TCP 共享同一套 deadline、错误诊断和 typed handle 生命周期语义。

WebSocket 握手以首个 `CRLFCRLF` 结束。16 KiB 的握手头上限包含该分隔符。`ws.connect` 和 `ws.serve` 将同一次读取中分隔符之后的字节留给 `WsConn.recv`。这些字节可以是半帧、完整帧或多帧，仍须经过掩码、帧格式和消息大小检查。

自行完成升级时，可通过 `WsConn` 的末参数 `initialBytes` 传入已经读到的帧字节。该参数是 `Array<u8>`，默认为空数组。连接按原顺序先处理这些字节，再按需读取传输流。构造后修改调用方的数组不会改变连接的读缓冲区。

### 15.3 数据格式

| 模块 | 主题 |
|--|--|
| `yaml` | YAML，见 §15.17 |
| `toml` | TOML，见 §15.16 |
| `xml` | XML，见 §15.18 |
| `csv` | CSV |
| `base64` | Base64 编/解 |
| `encoding` | hex / UTF-8 等通用编码（不含 Base64，base64 在自身模块） |

> JSON 编解码**不在**单独的 `json` 模块；通过 prelude `JSON` 命名空间的 `JSON.parse<T>(s)` / `JSON.parseObject(s)` / `JSON.value(v)` / `JSON.stringify(v)` 使用（无需 import；见 §14.11）。

### 15.4 加密与哈希

| 模块 | 关键 API |
|--|--|
| `crypto` | `md5` `sha1` `sha256` `sha512` `hmac` `encrypt` `decrypt` `randomBytes` `timingSafeEqual` `uuid` |

> stdlib **没有**独立的 `random` 模块；如需伪随机数请使用 `crypto` 模块的随机源或 `math` 模块的工具函数。

### 15.5 压缩

| 模块 | 关键 API |
|--|--|
| `compress` | `gzip` / `gunzip`、`deflate` / `inflate` 等 |

### 15.6 时间

| 模块 | 关键 API |
|--|--|
| `time` | `Duration` `DurationError` `Instant` `now()` `monotonic()` `micros()` `nanos()` `cpuNanos()` `localOffset(at)` `sleep(ms)` `sleepUntil(at)` `sleepMicros(us)` |
| `datetime` | `DateTime` 及 `now()` `utc()` `create()` `createUTC()` `fromTimestamp()` `parse()` 等工厂（详见 §14.13） |

`Duration` 无需导入，表示有符号的时长（字面量见 §1.6.3）。只读字段 `nanos: i64` 给出纳秒数。构造函数是私有的。数字乘单位即可得到时长，例如 `n * 1ms`。

时长可比较、排序、相加、相减和取负。时长实现 `Hashable`，纳秒数相同的时长散列值相同。乘 `i64` 或 `f64` 时两种顺序都可以，浮点倍乘舍入到最近的纳秒，正好一半取远离零的一侧，乘 NaN 引发 panic。时长除以 `i64` 得到向零取整的时长，除数为零引发 panic。超出时长范围的结果停在相应端点。两个时长相除得到 `f64`，例如 `1500ms / 1s` 是 `1.5`。

`toString()` 给出等值的字面量。零写成 `0s`，整小时或整分钟分别用 `h`、`min`，其余取绝对值至少为 1 的最大单位（从秒到纳秒），去掉小数末尾的零。`Duration.parse(text)` 接受字面量写法和可选的前导负号，不接受下划线。无效输入抛出 `time.DurationError.Text`，字段 `text` 保留原文。

`time.Instant.now()` 读取单调时钟。时刻可比较，读数不公开。时刻加减时长得到时刻，两个时刻相减得到时长。`start.elapsed()` 等于 `time.Instant.now() - start`。墙钟读数不能作为单调时刻使用。

以整数传入的超时、截止时间和时长没写单位时是毫秒，其他单位写进名字，如 `nanos`、`sleepMicros`。`now` 读墙钟，可能随系统校时跳变；测量时长和计算截止时间用 `monotonic`，`micros` 和 `nanos` 是同一时钟的更细读数。`localOffset(at)` 返回墙钟时刻 `at` 的本地偏移，`at + time.localOffset(at)` 即本地时间，东为正；宿主日历不能表示的时刻产生 `NumericRange`。

`sleep` 和 `sleepMicros` 保证至少挂起所给的时长，实际精度由平台计时器决定。零或负数立即返回。`sleepUntil(at)` 挂起到 `monotonic()` 达到 `at`，已经过去的时刻立即返回，因此每轮把周期加到上一个时刻上，周期不会漂移。

### 15.7 数学

| 模块 | 关键 API |
|--|--|
| `math` | 取整 `floor` `ceil` `round` `trunc`；比较 `min` `max` `clamp` `sign` `abs`；分类 `isNaN` `isInf` `isFinite`；`sqrt` `cbrt` `pow` `hypot` `fmod` `lerp`；指数与对数 `exp` `expm1` `log` `log2` `log10` `log1p`；三角与双曲函数；`degToRad` `radToDeg`；`random()` `randomInt(min, max)`；常量 `PI` `E` `TAU` `INF` `NAN` `EPSILON` `MAX_I64` `MIN_I64` `MAX_F64` 等 |

除 `randomInt` 外，各函数的参数与结果都是 `f64`。参数全部写成整数字面量时也按 `f64` 计算，例如 `math.sqrt(2)`。

- 取整函数不会失败。无穷大、NaN 和负零原样返回，`round` 在正中间时远离零取整。需要整数时写出转换 `math.floor(x) as i64`，超出整数范围时在转换处报 `E0422`。
- `min` 与 `max` 各取两个参数。任一参数是 NaN 时结果是 NaN，并且 `-0.0` 小于 `0.0`。
- `clamp(x, low, high)` 要求 `low <= high`，否则报 `E0445`。
- `lerp(a, b, t)` 在 `t` 为 0 和 1 时精确等于 `a` 和 `b`，并随 `t` 单调变化。

### 15.8 文本

| 模块 | 关键 API |
|--|--|
十进制文本解析由 exact scalar 静态命名空间提供：`i64.parse(s)` / `i64.tryParse(s)` 与 `f64.parse(s)` / `f64.tryParse(s)`。数值间转换使用显式 `as`。

### 15.9 日志与诊断

| 模块 | 关键 API |
|--|--|
| `log` | `debug` / `info` / `warn` / `error`、`enabled(level)`；上下文键 `log.level`（默认 `LogLevel.Info`）、`log.format`（默认 `LogFormat.Text`）、`log.sink`（默认 `log.Sink.stderr()`，另有 `Sink.stdout()` 与 `Sink.file(path)`）、`log.fields`（默认没有字段），用 `provide` 为一个块和其中启动的任务设定，见 §10.13；一条记录同步写成一行，带 UTC 时间，模块没有可改的全局设置；`Logger(fields)` 只绑定字段，其余取写记录处的设置；`Logger` 与 `Fields` 的 `with(fields)` 得到字段更多的新值。同名字段后写的生效，次序是 `log.fields`、`Logger`、这次调用 |
| `runtime` | `liveBytes()` `liveObjects()` `liveHandles()` `sharedBytes()` |
| `mem` | `Buffer(size, align = 0)` 拥有一段从零开始的字节，`resize(size)` 新增的部分同样为零，`size` 为负时 panic；`pageAlloc()` / `pageFree()`；`unsafe fn` 形式的 `copy()` / `move()` / `set()` / `compare()`，`count` 个字节的有效性由调用者保证；`volatileLoad()` / `volatileStore()` |
| `inbox` | 交给主线程的工作：`Inbox` 的 `onMessage` / `onLatest` / `onRequest` / `close` / `isClosed`，端点 `Sender<T>`、`Latest<T>` 与 `Requests<Q, R>`，回答 `AskResult<Q, R>`；规则见 §10.14 |
| `sync` | 协程域同步：`Mutex<T>` 的 `lock` / `tryLock` / `snapshot` / `exchange`，`RwLock<T>` 的 `read` / `write` / `tryRead` / `tryWrite` / `snapshot` / `exchange`，`Once` `Barrier` `Condvar` `CachePadded` 等，`fence(order: Ordering)` 是单独的内存屏障；需显式 `import sync`；锁的规则见 §10.9 |
| `sys` | OS / 线程底层接口：编译器定义的 `sys.Thread.spawn(body)`，以及 `ThreadLocal`、`OsMutex` `OsRwLock` `OsCondvar` `OsBarrier` `OsOnce`、`Dylib`、`threadYield()`、`pinToCpu()`、`onSignal()`；子进程和管道在 `os` 中；主机 CPU 拓扑统一使用 `os.cpuCount()`，协程友好延时统一使用 `time.sleep(ms)` |

### 15.10 并行

`parallel` 导出 `forEach`、`map`、`mapInto`、`reduce` 以及 `Plan`，用于结构化 CPU 并行工作；语言关键字表中没有 `parallel` 关键字，需显式导入模块。

每次调用是一个批次，返回前所有回调都已结束。回调同步执行，不能挂起、抛错或启动任务。回调的函数类型不能要求 `main` 或 `pinned`，即使只用一个执行单元也一样。批次本身是挂起点（§10.4），因此不能在要求从不挂起的函数、`parallel` 的回调和 `sys.Os*` 锁的回调里调用。

一个批次的各项按次序分成块。`parallel.Options(workers, chunkSize)` 的两项分开决定：`workers` 是最多用几个执行单元，0 表示用全部；`chunkSize` 是每块几项，必须为正，否则抛出 `ParallelError.NonPositiveChunkSize`。

- 省略 `chunkSize` 时，不超过 256 项的批次每项一块，更多项分成 256 块，`N % 256` 个靠前的块各多一项。指定 `chunkSize` 时，每块恰好这么多项，只有末块可以更少，块数没有上限。
- 分块只取决于项数和 `chunkSize`，与执行单元的个数、机器和负载无关。
- 一块由一个执行单元从头到尾依次执行，中间不插入别的块。空闲的执行单元继续领取尚未开始的块。
- `reduce` 从每块的第一项开始依次合并，再从 `initial` 开始按块的次序合并各块的结果。`initial` 只用一次。因此结果只随项数和 `chunkSize` 变化，浮点数的舍入也是如此。空区间返回 `initial`。

少数几项占去大部分时间时，减小 `chunkSize`。每项很短而项数很多时，默认的分块已经合适。

- 调用者有待处理的取消请求时，批次停止开始新的回调，等已经开始的回调结束，然后开始取消展开。停止的时机属于实现，与区间的长度无关。空批次也检查一次。所有回调都已完成的批次照常返回，不因为之后才到的请求改变结果。
- 回调里的 `Task.isCancelled()` 说的是等待批次的任务，与执行回调的线程无关。耗时长的回调可以据此提前结束。
- 批次被取消后，`mapInto` 的输出数组为空，`Plan` 可以继续使用。
- 只有一个线程执行批次时，它在回调之间把执行权让给其他任务和计时器，时机同 `Task.checkpoint()`。
- `defer` 屏蔽取消请求，清理代码里的批次总是执行完。

### 15.11 分布式

| 模块 | 主题 |
|--|--|
| `cluster` | 节点发现、健康检查、Topic 消息总线（见 stdlib/cluster/）|

### 15.12 测试

`@test` 注解 + 全局 `assert*` 函数即可，**不需要**额外的 `test` 模块（见 §12）。

### 15.13 已**不存在**的模块

文档中可能引用过、但当前 stdlib 中**确实没有**的模块（避免误导）：

`fs` · `process` · `dns` · `random` · `json`

这些功能或者归入其他模块（见上面各小节注），或者尚未实现。

> **完整索引**：见[附录 D](#d-stdlib-模块索引)。

### 15.14 路径域与文件系统定位

`Path` 是不可变的值，按执行宿主的规则解释。`Path(raw)` 和 `toString()` 保留原文，不整理、不检查文件是否存在。它实现 `Sendable`，可以交给任务；`==` 逐字比较原文，不先规范化，`hash` 与它一致。

| 方法 | 结果 |
|---|---|
| `join(...parts)` | 依次接上各段。某一段是完整绝对路径时取代它前面的部分；点段保留 |
| `parent()` | 去掉最后一个组件。根的 `parent()` 是根，单个组件的是 `.` |
| `name()`、`stem()`、`extension()` | 最后一个组件；去掉扩展名的部分；带点的扩展名，没有时为空串。开头的点不算扩展名，`archive.tar.gz` 的扩展名是 `.gz` |
| `normalize()` | 只按文本整理分隔符、`.` 和 `..` |
| `relativeTo(base)` | 从 `base` 到这个路径的相对写法。两边的根不同或关系不确定时为 null，不用绝对路径冒充 |
| `resolve()` | 相对当前目录的绝对写法。只处理文本，不要求目标存在，也不跟随链接 |
| `hasRoot()`、`isAbsolute()` | 有没有根；不依赖当前目录能否定位。Windows 的 `C:child` 和 `\child` 都不是绝对路径 |

`separator()` 返回写路径时用的分隔符，`isSeparator(c)` 判断读路径时遇到的分隔符，Windows 同时接受两种斜杠。`splitList` 与 `joinList` 读写 `PATH` 一类的搜索路径列表：Windows 用分号分隔，双引号括起的部分可以含分号，POSIX 用冒号分隔；`joinList` 在没有能原样读回的写法时返回 null。查询真实文件用 `io.realpath`；`io.readlink` 保留链接目标的文本。

`"std/path/posix"` 和 `"std/path/windows"` 提供 `PosixPath` 和 `WindowsPath`，规则固定，与宿主无关，方法与 `Path` 相同，另有固定的 `sep`、`delimiter` 常量。它们不能隐式传给 IO。它们没有当前目录，所以是 `resolve(base)`：`base` 必须是绝对路径，结果可空；Windows 上需要另一个盘的当前目录时为 null。普通 Windows 路径识别两种分隔符；verbatim 前缀只认反斜杠，device 前缀两种都认；这两类前缀的 `normalize` 保持原文。残缺的 UNC、share 或保留前缀不是绝对路径。

`"std/path/logical"` 的 `LogicalPath` 是与平台无关的相对组件序列，只能由 `LogicalPath.from(raw)` 得到。空串合法；根、空组件、`.`、`..`、反斜杠和 NUL 得到 null；冒号可以出现。`join(...parts)` 以空值为单位元。`toNative(root)` 把它接到宿主绝对路径 `root` 下，逐个检查宿主能否表示这些组件，不能时为 null，不改字符。Windows 拒绝 drive 和 ADS 注入、禁用字符、结尾的点或空格，以及保留设备名。它不检查文件是否存在，不证明符号链接、junction 或重命名之后仍在 `root` 内，不是沙箱。

### 15.15 URL

`Url` 是一个 URL 或相对引用的不可变值，按 RFC 3986 拆开，实现 `Sendable`、`Hashable` 和 `Stringable`，只能由 `Url.parse(text)` 得到。各部分在解析时已经存好，是 `const` 字段：

| 字段 | 内容 |
|---|---|
| `scheme` | 小写，不含冒号；相对引用没有，为空串 |
| `username`、`password` | 原文，没写时为 null。`http://@h/` 的 `username` 是空串 |
| `host` | 小写，IP 字面量保留方括号；没有主机部分时为空串 |
| `port` | `i64?`，没写或只写了冒号时为 null |
| `path` | 原文；有主机部分时至少是 `/` |
| `query`、`fragment` | 原文，不含 `?` 和 `#`；没有时为 null，与空串不同 |

`//` 之后才是主机部分，所以 `mailto:x@y`、`urn:a:b` 和相对引用的 `path` 就是 scheme 之后的全部文本。`toString()` 的文本读回后得到相等的 `Url`；`==` 等同于比较这份文本，`hash` 与它一致。端口写成十进制数，空的用户名、查询和片段都保留。

`withPath`、`withQuery`、`withFragment` 给出换了一个部分的新值，后两个传 null 表示去掉。会结束这个部分的字符和控制字符写成百分号转义，其余照原样，所以换上的文本不会漏进别的部分。`resolve(relative)` 按 RFC 3986 §5.2 把引用接到这个 URL 上，并去掉点段。`origin()` 是 scheme、主机和端口，没有主机部分时为空串。

`params()` 按表单编码读出 `query`，每次给出一份新的 `QueryParams`。`QueryParams` 保持顺序，允许重名和空名：`get`、`getAll`、`hasKey`、`set`、`add`、`delete`、`entries`、`len`，`toString()` 写回表单编码。`QueryParams.parse(text)` 读单独的查询文本，开头的一个 `?` 会跳过。

`Url.parse`、`resolve`、`params`、`QueryParams.parse`、`decode` 和 `decodeForm` 遇到错误抛 `UrlError`，带 UTF-8 字节偏移，从各自读的那段文本开头算起。`decodeLossy`、`decodeFormLossy` 不报错：不合法的转义保持原文，不是 UTF-8 的字节变成 U+FFFD。`encodeForm`、`decodeForm` 用 `+` 表示空格，`encode`、`decode` 不用。
### 15.16 TOML

`toml.parse(text, maxDepth: 128)` 按 TOML 1.0 读出一份文档，遇到第一处错误就抛 `TomlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。`toml.parseReport(text, maxDepth: 128)` 不抛错：`Report` 的 `value` 是已接受的语句，`diagnostics` 是全部错误，字段与 `TomlError.At` 相同。`maxDepth` 是表和数组最多嵌套几层，文档自己算第一层，超过 256 时按 256。

文档是一个 `toml.Value`，它的变体是 `Bool`、`Int`、`Float`、`String`、`DateTime`、`Array` 和 `Table`。路径从这个值开始指明其中一个值，字符串选表的键，整数选数组的元素：

| 方法 | 结果 |
|---|---|
| `read<T>(...path)` | 该处的值；没有或是别的类型时为 null，不做换算 |
| `require<T>(...path)` | 同上，但抛 `TomlPathError.NotFound` 或 `TypeMismatch`，带路径文本，如 `server."a b"[0]` |
| `hasPath(...path)` | 该处是否有值 |
| `write(path, value)` | 替换该处的值；表里没有的键加在末尾。前面各段必须存在 |
| `remove(...path)` | 去掉该处的值，返回原来有没有 |
| `keys()` | 表的键，按文档顺序；其余值为空数组 |

`T` 是 `bool`、`i64`、`f64`、`string`、`toml.DateTime`、`Array<u8>`（0 到 255 的整数数组）、`Array<toml.Value>` 或 `toml.Value`，写别的类型是编译错误。泛型函数写 `T: toml.Readable` 可以转交这个类型。按 `f64` 读时也接受 `f64` 能精确表示的整数，其他整数算类型不符；浮点数不会读成整数。`read` 和 `require` 不带路径时读这个值自己。`write` 和 `remove` 的接收者须是可写的位置，不影响共享同一份内容的其他值；空路径、越界的元素和缺少的中间段是 `NotFound`，中间段不是容器是 `TypeMismatch`。

`toml.value(x)` 从普通值得到 `toml.Value`：`bool`、除 `u64` 外的数、`string`、`toml.DateTime`、`toml.Value`，以及它们的 `Array` 和 `Map<string, …>`，对应的约束是 `toml.Writable`。`toml.stringify(value)` 把一个表写成文档，读回后得到同样的值，只是子表排在普通键之后；写不出这样的文档时抛 `TomlError`，行列都是 0。`toml.DateTime` 和 `toml.WrittenFloat` 保留文档里的写法。本模块不读写文件，写 `toml.parse(io.readFile(path))`。

### 15.17 YAML

`yaml.parse(text, maxDepth: 128)` 按 YAML 1.2 读出一份文档，遇到第一处错误就抛 `YamlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。没有文档的文本是 null，多于一份是错误，`yaml.parseAll(text, maxDepth: 128)` 读出流里的每一份。`yaml.parseReport(text, maxDepth: 128)` 不抛错：`Report` 的 `value` 是去掉错误后剩下的内容，`diagnostics` 是全部错误，字段与 `YamlError.At` 相同。

文档是一个 `yaml.Value`，它的变体是 `Null`、`Boolean`、`Integer`、`Float`、`String`、`Binary`、`Sequence`、`Mapping`、`Tagged` 和 `Alias`。普通标量按核心模式定类型，映射的键是字符串，重复的键取最后一个值。别名读成锚点的值，一份文档的别名合计最多增加一百万个节点。标签、`?` 键和作键的集合不支持，会报错，所以 `parse` 不产生 `Tagged` 和 `Alias`，这两个变体供 `stringify` 写出。`maxDepth` 是序列和映射最多嵌套几层，超过 256 时按 256。

`read`、`require`、`hasPath`、`write`、`remove` 和 `keys` 与 [§15.16](#1516-toml) 的相同，字符串选映射的键，整数选序列的元素，错误是 `YamlPathError`。`T` 是 `bool`、`i64`、`f64`、`string`、`Array<u8>`、`Array<yaml.Value>` 或 `yaml.Value`，对应的约束是 `yaml.Readable`。`Array<u8>` 读 `Binary`，也读 0 到 255 的整数序列。按 `f64` 读整数的规则与 TOML 相同。

`yaml.value(x)` 从普通值得到 `yaml.Value`：`bool`、除 `u64` 外的数、`string`、`Array<u8>`（得到 `Binary`）、`yaml.Value`，以及它们的 `Array` 和 `Map<string, …>`，对应的约束是 `yaml.Writable`。空值写 `yaml.Value.Null`。`yaml.stringify(value, indent: 2)` 写出一份文档；嵌套超过 256 层，映射的键与值个数不同或有重复的键，标签不是恰好带一个值，标签或锚点名不是一个词时，抛 `YamlError`，行列都是 0。本模块不读写文件，写 `yaml.parse(io.readFile(path))`。

### 15.18 XML

`xml.parse(text)` 按 XML 1.0 读出一份文档，返回根元素，遇到第一处错误就抛 `XmlError.At { problem, line, column, message }`；行和列从 1 数，列按字符数。`xml.parseReport(text)` 不抛错：`Report` 的 `value` 是去掉错误后剩下的根元素，没有根元素时是 null，`diagnostics` 是全部错误，字段与 `XmlError.At` 相同。两个函数的选项相同：

| 选项 | 默认 | 作用 |
|---|---|---|
| `preserveWhitespace` | `false` | 保留只有空白的文本 |
| `preserveComments` | `false` | 保留根元素里的注释 |
| `preserveCData` | `true` | CDATA 读成 `Node.CData`，否则读成 `Node.Text` |
| `validateEntities` | `true` | 不认识的实体是错误，否则照原样留在文本里 |
| `maxDepth` | `128` | 元素最多嵌套几层，超过 256 时按 256 |

换行一律读成 LF，属性值里直接写的换行和制表符读成空格。写成 `&#xD;` 这类引用的字符保持原样，也不算只有空白的文本。名字最多含一个冒号，前后各是一个名字。

处理指令和 DOCTYPE 只检查写法，不出现在结果里；DOCTYPE 里定义的实体不起作用。

文档由 `xml.Node` 组成，它的变体是 `Document`、`Element`、`Text`、`Comment`、`CData` 和 `ProcessingInstruction`。

| 方法 | 结果 |
|---|---|
| `tag()` | 元素名，不含前缀；其余节点是 null |
| `qualifiedName()` | 元素名，类型是 `xml.Name`，有 `prefix` 和 `local` 两个字段，`toString()` 是文档里的写法；其余节点是 null |
| `attr(name)` | 属性值，没有是 null。`name` 按文档里的写法，含前缀：`"id"` 不会找到 `a:id` |
| `attributes()` | 全部属性，按文档顺序。每个 `xml.Attribute` 有 `name` 和 `value` |
| `namespace(prefix)` | 这个元素用 `xmlns:prefix` 绑定的地址，空串对应 `xmlns`；元素自己没写是 null，不查外层 |
| `children()` | 元素或文档里的节点；其余节点为空数组 |
| `text()` | 这个节点和里面所有节点的文本与 CDATA，依次相连 |

`children()` 给出副本。遍历很大的文档时用 `match` 取 `Node.Element` 的 `children`，不复制。

`xml.Node.element(name, attributes: [], children: [])` 和 `xml.Node.document(children)` 创建节点，收下的是副本；名字按文档里的写法，如 `"svg:rect"`，`xml.Attribute(name, value)` 相同。其余节点直接写变体。

`xml.stringify(node, indent: 0, declaration: true, encoding: "UTF-8")` 写出一个节点。`indent` 大于 0 时每个节点占一行，含文本的元素内部不变。有声明时，节点必须是文档或元素；没有声明时可以单独写任何节点。`encoding` 只写进声明，不转换文本。写不出合法的 XML 时抛 `XmlError`，行列都是 0：名字不合法，同名属性，注释含 `--`，处理指令含 `?>`，XML 不允许的字符，嵌套超过 256 层，文档不是恰好有一个根元素或在根元素外有文本。本模块不读写文件，写 `xml.parse(io.readFile(path))`。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 15. Standard Library Overview

> Implementation reference: `stdlib/defs/*.def`, pure-Xray `stdlib/<module>/<module>.xr` exports, `stdlib/types/*.xr` native type declarations, and `scripts/gen_api_inventory.py`, which merges those sources.
> MCP knowledge and the API inventory use the source-derived inventory.
> See [Appendix D — stdlib module index](#d-stdlib-module-index).

> **Authoritative stdlib module list** (26 modules; source: `stdlib/<module>/*.xr`):
>
> `base64`, `cluster`, `compress`, `crypto`, `csv`, `datetime`, `encoding`, `http`, `inbox`, `io`, `log`, `math`, `mem`, `net`, `os`, `parallel`, `path`, `runtime`, `sync`, `sys`, `time`, `toml`, `url`, `ws`, `xml`, `yaml`.
>
> Prelude names available without an explicit import include `Array`, `Atomic`, `OsBarrier`, `Channel`, `OsCondvar`, `TestFailure`, `JSON` (including `JSON.Value` / `JSON.Object`), `Map`, `OsMutex`, `OsOnce`, `Path`, `Range`, `Regex`, `OsRwLock`, `Set`, and `Thread`. `Array<u8>` is an `Array` specialization; module types such as `DateTime`, `Logger`, `NetConn`, and `NetListener` must be imported. See §1.5.6 / §2.2.

### 15.1 File I/O and System

| Module | Topic | Key APIs |
|--|--|--|
| `io` | file I/O + filesystem | `readFile` `writeFile` `lines` `readLines` `readFileBytes` `writeFileBytes` `exists` `mkdir` `mkdirp` `remove` `readDir` `stat` `readStdin` `File` `BufReader` `BufWriter` `IoError` |
| `path` | path manipulation | `Path` (methods `join` `parent` `name` `stem` `extension` `normalize` `relativeTo` `resolve` `isAbsolute` `hasRoot` `hash` `toString`); `separator` `isSeparator` `splitList` `joinList` |
| `os` | OS interface, environment and child processes | `platform()` `arch()` `eol` `args()` `argsBytes()` `env()` `envBytes()` `environment()` `setEnv()` `unsetEnv()` `exit()` `pid()` `parentPid()` `cwd()` `homeDir()` `tempDir()` `hostname()` `username()` `cpuCount()` `run()` `runShell()` `start()` `startDetached()` `pipe()` `kill()` |

> Xray has **no** standalone `fs` module; filesystem operations live in `io`. Process arguments, environment variables and child processes belong to `os` (see §16.5); `io.chdir` changes the working directory.
> `os.platform()` / `os.arch()` report the target of the program; `os.eol` and `path.separator()` are derived from the platform.

#### 15.1.1 File Operation Failures

An `io` operation that fails throws `io.IoError`; it does not report the failure in its result. The variants are `NotFound`, `PermissionDenied`, `IsDirectory`, `NotDirectory`, `InvalidUtf8` and `Failed` for every other reason. Each variant carries the refused path; `Failed` also names the operation and a readable reason. `io.describe(e)` returns a one-line message. `os.chdir` uses the same error type.

Only `exists`, `isFile`, `isDir` and `isSymlink` answer with a bool, which is `false` when the query fails.

- `File.open(path, mode)` takes `Read`, `Truncate` or `Append`, and defaults to `Read`. `read(maxBytes)` returns at most `maxBytes` bytes; an empty array means the end. `write` returns only after all bytes are written.
- `File` is a `move struct` (§5.4.3): one open file has one owner, and a function that only uses it takes it as an ordinary parameter. While that call reads the file, another argument of the same call cannot take ownership of it or lend it for writing. `File.close(move file)` closes it and throws when the last part could not be written; the name cannot be used after that. A file that is dropped is closed as well, without a report, so close a file that was written. Closing what `File.stdin()`, `File.stdout()` and `File.stderr()` give does not close the streams of the process.
- `BufReader` and `BufWriter` take the file over: `BufReader(move file)`. Their `close()` closes it and may be called again.
- `BufReader(file).readLine()` returns `null` at the end. The trailing `\n` or `\r\n` is not part of the line. A line that is not valid UTF-8 throws `InvalidUtf8`.
- `io.lines(path)` returns `Iterator<string, io.IoError>`. The first advance opens the file. Each advance reads a line using the rules of `readLine()`. Empty lines are preserved. A final newline introduces no extra line. Opening or reading the file can throw `IoError` with the path during iteration. Exhausting or dropping the iterator closes the file. Use `io.readLines(path)` to collect all lines.
- `BufWriter(file, capacity)` has handed every byte to the file only after `flush()` or `close()`. After a failed write, later operations throw the same error. A buffer dropped without `flush` or `close` is not written.
- `copyFile` opens the source before it touches the target, and copies the permission bits with the content. An unreadable source, or a source and target that are the same file, leaves the target unchanged; a copy that fails later can leave a partial target.
- `stat` returns a `FileStat` whose times are milliseconds since 1970-01-01 and whose `mode` holds the 12 permission bits.
- `print` and `io.writeStdout` write to the same stdout in the order of the calls.

### 15.2 Networking

| Module | Topic | Key APIs |
|--|--|--|
| `net` | TCP / UDP / TLS sockets + DNS | `listen` `dial` `accept` `readInto` `readBytes` `writeBytes` `copy` `copyBidirectional` `setDeadline` `lastError` `lookup` `TlsClientContext` `TlsServerContext` `NetConn` `NetListener` |
| `http` | HTTP / HTTPS client + server + HTTP/2 | `request` `h2Request` `listen` `router` `routeHandler` `requestText` `responseText` `parseResponseText` |
| `ws` | WebSocket | `connect` `serve` `send` `recv` `recvTimeout` `close` `parseFrame` `parseUrl` `parseUpgradeRequest` `clientHandshakeRequest` |
| `url` | URL parsing, query parameters and percent encoding | `Url` `QueryParams` `encode` `encodeForm` `decode` `decodeForm` `decodeLossy` `decodeFormLossy` |

> DNS lookups go through `net.lookup(host)`; there is no standalone `dns` module.

#### 15.2.1 TCP Data Paths

The `net` TCP API intentionally has three data paths:

- `read(conn)` / `write(conn, data)`: message path. Payload is exposed as an Xray `string`, suitable for protocol parsing, text handling, and logic that must inspect bytes.
- `readInto(conn, bytes, maxlen?)` / `writeBytes(conn, bytes)`: reusable `Array<u8>` buffer path for binary protocol hot loops without per-packet temporary strings.
- `net.copy(src, dst)` / `copyBidirectional(a, b)`: native stream path. Payload stays in a reusable C buffer, suitable for proxy, relay, `net.copy(conn, conn)` echo, and other high-throughput workloads that do not need to inspect every byte in Xray code.

Design rule: raw streams should not allocate temporary strings merely to pass through the language layer; use string APIs only when application logic needs the bytes.

TCP waiting operations use the coroutine-friendly netpoll path. `setReadDeadline(conn, deadline)`, `setWriteDeadline(conn, deadline)`, `setDeadline(conn, deadline)`, and `setAcceptDeadline(listener, deadline)` accept `time.monotonic()` millisecond deadlines; after a timeout, operations return their normal `null` or `-1` failure shape, and `lastError(handle)` / `lastErrno(handle)` expose diagnostic causes. The accept deadline limits the wait for a connection. Once the system accepts a connection, crossing the deadline before delivery does not discard it. A connection runs at most one read and one write at a time, and a TLS connection one operation; any further operation returns the same failure shape at once with `lastError` set to `Invalid`, and the one under way is not affected.

`shutdownRead(conn)`, `shutdownWrite(conn)`, and `shutdown(conn)` expose TCP half-close semantics. Generic proxy and relay code should prefer `copyBidirectional(a, b)`, which half-closes the opposite write side after one-way EOF and returns byte counts for both directions.

The time limit of `dial` and `sendTo` includes the lookup of the host name; when it passes, they throw `NetError.Timeout`. A task that looks a name up is suspended and observes cancellation at once. At most 64 lookups run at the same time, and further ones queue.

TLS clients use the single `dial(host, port, DialOptions(timeoutMs, true, alpnProtocols))` entry point. `TlsClientContext` supplies custom trust, client identity, and STARTTLS policy. `TlsServerContext` accepts an ALPN list in server-preference order, while `negotiatedProtocol(conn)` returns the selected protocol or `null`. ALPN configures negotiation only; HTTP/2, WebSocket, and other protocol modules own acceptance of the selected value. TLS read/write/copy share the same deadline, diagnostic error, and typed-handle lifecycle semantics as plain TCP.

The WebSocket handshake ends at the first `CRLFCRLF`. The 16 KiB header limit includes this delimiter. Both `ws.connect` and `ws.serve` preserve any bytes read beyond it for `WsConn.recv`. These bytes may contain part of a frame, a complete frame or several frames. Masking, frame format and message size checks still apply.

If you handle the upgrade yourself, pass any frame bytes already read as the final `WsConn` argument, `initialBytes`. It takes an `Array<u8>` and defaults to an empty array. The connection processes those bytes in order before reading more from the transport as needed. Changes to the caller's array after construction do not affect the connection's read buffer.

### 15.3 Data Formats

| Module | Topic |
|--|--|
| `yaml` | YAML, see §15.17 |
| `toml` | TOML, see §15.16 |
| `xml` | XML, see §15.18 |
| `csv` | CSV |
| `base64` | Base64 encode / decode |
| `encoding` | hex / UTF-8 and other generic encodings (Base64 lives in its own module) |

> JSON encoding/decoding is **not** in a separate `json` module; use the prelude `JSON` namespace through `JSON.parse<T>(s)` / `JSON.parseObject(s)` / `JSON.value(v)` / `JSON.stringify(v)` (no import required; see §14.11).

### 15.4 Cryptography and Hashing

| Module | Key APIs |
|--|--|
| `crypto` | `md5` `sha1` `sha256` `sha512` `hmac` `encrypt` `decrypt` `randomBytes` `timingSafeEqual` `uuid` |

> stdlib has **no** standalone `random` module; for pseudo-random numbers use `crypto`'s random source or `math` utilities.

### 15.5 Compression

| Module | Key APIs |
|--|--|
| `compress` | `gzip` / `gunzip`, `deflate` / `inflate`, etc. |

### 15.6 Time

| Module | Key APIs |
|--|--|
| `time` | `Duration` `DurationError` `Instant` `now()` `monotonic()` `micros()` `nanos()` `cpuNanos()` `localOffset(at)` `sleep(ms)` `sleepUntil(at)` `sleepMicros(us)` |
| `datetime` | `DateTime` plus factories such as `now()` `utc()` `create()` `createUTC()` `fromTimestamp()` and `parse()` (see §14.13) |

`Duration` denotes a signed interval and is available without an import (see §1.6.3 for literals). Its read-only field `nanos: i64` gives the count in nanoseconds. The constructor is private. Multiply a number by a unit, as in `n * 1ms`.

Durations support comparison, sorting, addition, subtraction and negation. They implement `Hashable`. Durations with the same nanosecond count have the same hash. Multiplication by `i64` or `f64` works in either order. A floating product rounds to the nearest nanosecond with ties away from zero. Multiplication by NaN panics. Division by an `i64` gives a duration truncated toward zero and panics on zero. Results outside the duration range saturate at the corresponding endpoint. Dividing two durations yields an `f64`, as in `1500ms / 1s` yielding `1.5`.

`toString()` produces an equivalent literal. Zero is `0s`. Exact hours and minutes use `h` and `min`, respectively. Otherwise choose the largest unit from seconds through nanoseconds giving a magnitude of at least one, omitting trailing fractional zeros. `Duration.parse(text)` accepts the literal syntax with an optional leading minus sign and no underscores. Invalid input throws `time.DurationError.Text` with the original input in its `text` field.

`time.Instant.now()` reads the monotonic clock. Its instants can be compared. The underlying reading is private. Adding or subtracting a duration gives another instant. Subtracting two instants gives a duration. `start.elapsed()` is equivalent to `time.Instant.now() - start`. Wall clock readings cannot serve as monotonic instants.

Integer timeouts, deadlines and durations without a named unit are in milliseconds. Any other unit is part of the name, as in `nanos` and `sleepMicros`. `now` reads the wall clock, which can step when the host is adjusted; measure durations and build deadlines with `monotonic`, whose finer readings are `micros` and `nanos`. `localOffset(at)` is the local offset at the wall time `at`, so `at + time.localOffset(at)` is local time, with east positive; an instant the host calendar cannot represent raises `NumericRange`.

`sleep` and `sleepMicros` suspend for at least the given duration; how close the wakeup comes depends on the platform timer. Zero and negative values return at once. `sleepUntil(at)` suspends until `monotonic()` reaches `at` and returns at once for a time already past, so adding the period to the previous time keeps a schedule from drifting.

### 15.7 Math

| Module | Key APIs |
|--|--|
| `math` | rounding `floor` `ceil` `round` `trunc`; comparison `min` `max` `clamp` `sign` `abs`; classification `isNaN` `isInf` `isFinite`; `sqrt` `cbrt` `pow` `hypot` `fmod` `lerp`; exponents and logarithms `exp` `expm1` `log` `log2` `log10` `log1p`; trigonometric and hyperbolic functions; `degToRad` `radToDeg`; `random()` `randomInt(min, max)`; constants `PI` `E` `TAU` `INF` `NAN` `EPSILON` `MAX_I64` `MIN_I64` `MAX_F64` and others |

Every function except `randomInt` takes and returns `f64`. A call written entirely in integer literals, such as `math.sqrt(2)`, is computed in `f64` as well.

- The rounding functions never fail. They return infinities, NaN and negative zero unchanged, and `round` moves a half away from zero. Write the conversion when an integer is needed: `math.floor(x) as i64` reports `E0422` at the conversion when the value is outside the integer range.
- `min` and `max` take two operands. The result is NaN when either operand is NaN, and `-0.0` is less than `0.0`.
- `clamp(x, low, high)` requires `low <= high` and otherwise reports `E0445`.
- `lerp(a, b, t)` is exactly `a` at 0 and exactly `b` at 1, and is monotonic in `t`.

### 15.8 Text

| Module | Key APIs |
|--|--|
Decimal text parsing is owned by exact scalar static namespaces: `i64.parse(s)` / `i64.tryParse(s)` and `f64.parse(s)` / `f64.tryParse(s)`. Numeric conversions use explicit `as`.

### 15.9 Logging and Diagnostics

| Module | Key APIs |
|--|--|
| `log` | `debug` / `info` / `warn` / `error`, `enabled(level)`; the context keys `log.level` (default `LogLevel.Info`), `log.format` (default `LogFormat.Text`), `log.sink` (default `log.Sink.stderr()`, with `Sink.stdout()` and `Sink.file(path)`) and `log.fields` (default none), set by `provide` for a block and the tasks that start in it (§10.13); each record is written synchronously as one line with its time in UTC, and the module has no global setting to change; `Logger(fields)` binds fields only and takes the rest where a record is written; `with(fields)` of a `Logger` or `Fields` gives a new value with more fields. A name that occurs again has the later value: first `log.fields`, then the `Logger`, then the call |
| `runtime` | `liveBytes()` `liveObjects()` `liveHandles()` `sharedBytes()` |
| `mem` | `Buffer(size, align = 0)` owns bytes that start at zero, bytes added by `resize(size)` are zero too, and a negative `size` panics; `pageAlloc()` / `pageFree()`; `copy()` / `move()` / `set()` / `compare()` are `unsafe fn`, because the caller guarantees that `count` bytes are valid; `volatileLoad()` / `volatileStore()` |
| `inbox` | work handed to the main thread: `onMessage` / `onLatest` / `onRequest` / `close` / `isClosed` of `Inbox`, the endpoints `Sender<T>`, `Latest<T>` and `Requests<Q, R>`, and the answer `AskResult<Q, R>`, with the rules in §10.14 |
| `sync` | coroutine-domain synchronization: `lock` / `tryLock` / `snapshot` / `exchange` of `Mutex<T>`, `read` / `write` / `tryRead` / `tryWrite` / `snapshot` / `exchange` of `RwLock<T>`, `Once` `Barrier` `Condvar` `CachePadded`, and the standalone memory fence `fence(order: Ordering)`, with explicit `import sync`, with the rules of locks specified in §10.9 |
| `sys` | low-level OS/thread surface: compiler-defined `sys.Thread.spawn(body)`, plus `ThreadLocal`, `OsMutex`, `OsRwLock`, `OsCondvar`, `OsBarrier`, `OsOnce`, `Dylib`, `threadYield()`, `pinToCpu()`, and `onSignal()`; child processes and pipes belong to `os`; use `os.cpuCount()` for host CPU topology and `time.sleep(ms)` for coroutine-friendly delays |

### 15.10 Parallelism

`parallel` exports `forEach`, `map`, `mapInto`, `reduce` and `Plan` for structured CPU-parallel work. `parallel` is not a language keyword; import the module explicitly.

Each call is one batch, and every callback has ended when it returns. A callback runs synchronously and cannot suspend, throw or start tasks. Its function type cannot require `main` or `pinned`, even when the batch uses a single lane. The batch itself is a suspension point (§10.4), so a function that must never suspend, a callback of `parallel` and a callback of a `sys.Os*` lock cannot make one.

The items of a batch form blocks in their order. The two parts of `parallel.Options(workers, chunkSize)` decide separate things: `workers` is the most lanes to use, where 0 means all of them; `chunkSize` is how many items form a block, and a size that is not positive throws `ParallelError.NonPositiveChunkSize`.

- Without a `chunkSize`, up to 256 items are blocks of their own. More items form 256 blocks, the first `N % 256` of them one item longer. With a `chunkSize`, every block has exactly that many items and only the last one may have fewer, and there is no limit on the number of blocks.
- The blocks depend on the number of items and on `chunkSize` alone, not on the number of lanes, the machine or the load.
- One lane runs a block from its first item to its last with no other block between them. A free lane goes on with a block that has not started.
- `reduce` folds each block from its first item and then folds the block results into `initial` in the order of the blocks. `initial` is used once. The result therefore varies only with the number of items and `chunkSize`, and so does the rounding of floating-point numbers. An empty range gives `initial`.

Use a smaller `chunkSize` when a few items take most of the time. The default suits many short items.

- Once the caller has a pending cancellation request, the batch stops starting callbacks, waits for the ones that have started and then starts cancellation unwinding. When it stops is an implementation property and does not depend on the length of the range. An empty batch checks once too. A batch whose callbacks have all ended returns as usual; a later request does not change its result.
- `Task.isCancelled()` in a callback is about the task that waits for the batch, whichever thread runs the callback. A long callback may end early on that account.
- After a cancelled batch, the output of `mapInto` is empty and a `Plan` can be used again.
- When one thread runs the whole batch, it lets other tasks and timers run between callbacks, at the same times as `Task.checkpoint()`.
- A `defer` masks the request, so a batch in cleanup code always runs to its end.

### 15.11 Distributed

| Module | Topic |
|--|--|
| `cluster` | node discovery, health checks, topic-based message bus (see `stdlib/cluster/`) |

### 15.12 Testing

The `@test` attribute together with the global `assert*` family is enough; **no** separate `test` module is needed (see §12).

### 15.13 Modules That **Do Not Exist**

Modules that may have been referenced historically but are **not** part of the current stdlib (to avoid confusion):

`fs` · `process` · `dns` · `random` · `json`

Their functionality has either moved into other modules (see the per-section notes above) or has not yet been implemented.

> **Full index**: see [Appendix D](#d-stdlib-module-index).

### 15.14 Path Domains and Filesystem Locators

`Path` is an immutable value that follows the rules of the execution host. `Path(raw)` and `toString()` keep the exact text; nothing is cleaned up and no file is looked at. It implements `Sendable`, so a task may take one. `==` compares the text without normalizing it, and `hash` agrees with it.

| Method | Result |
|---|---|
| `join(...parts)` | This path followed by the parts in order. A fully qualified part replaces what comes before it; dot segments stay |
| `parent()` | The path without its last component. The parent of a root is the root, that of a single component is `.` |
| `name()`, `stem()`, `extension()` | The last component; the same without its extension; the extension with its dot, or empty text. A leading dot starts no extension, and the extension of `archive.tar.gz` is `.gz` |
| `normalize()` | Separators, `.` and `..` cleaned up by text alone |
| `relativeTo(base)` | The way from `base` to this path, or null when the roots differ or the text does not tell. It never returns an absolute path instead |
| `resolve()` | The absolute spelling from the current directory. It works on text, does not require the target to exist and follows no link |
| `hasRoot()`, `isAbsolute()` | Whether there is a root; whether the path is fully qualified without a current directory. Windows `C:child` and `\child` are not |

`separator()` is the separator to write in a path, and `isSeparator(c)` recognizes one while reading; Windows accepts both slashes. `splitList` and `joinList` read and write search path lists such as `PATH`: Windows separates entries with semicolons and lets double quotes enclose one, POSIX separates them with colons. `joinList` returns null when the entries have no spelling that reads back the same. `io.realpath` queries a filesystem object, and `io.readlink` preserves target text.

`"std/path/posix"` and `"std/path/windows"` have `PosixPath` and `WindowsPath`, whose rules are fixed and do not depend on the host. Their methods are those of `Path`, and the modules also export fixed `sep` and `delimiter` constants. There is no implicit conversion for IO. They have no current directory, so they have `resolve(base)`: `base` must be absolute and the result is nullable, for example when a Windows path needs the current directory of another drive. Ordinary Windows paths accept both separators; verbatim scans only backslash, while device paths scan both, and `normalize` keeps the text of both. Incomplete UNC, share and reserved prefixes are not absolute.

A `LogicalPath` of `"std/path/logical"` is a relative sequence of components that does not depend on the platform. Only `LogicalPath.from(raw)` makes one. Empty input is legal; roots, empty components, `.`, `..`, backslash and NUL give null; a colon is permitted. The empty value is the identity of `join(...parts)`. `toNative(root)` puts it below the absolute host path `root`, and gives null when the host cannot represent a component; it substitutes no character. Windows refuses drive and ADS injection, forbidden characters, a trailing dot or space and reserved device names. Mapping does not check existence, does not establish containment through symlinks, junctions or renames, and is not a sandbox.

### 15.15 URL

A `Url` is the immutable value of a URL or a relative reference, split by RFC 3986. It implements `Sendable`, `Hashable` and `Stringable`, and only `Url.parse(text)` makes one. Its parts are `const` fields that parsing has already stored:

| Field | Content |
|---|---|
| `scheme` | In lower case, without the colon; empty in a relative reference |
| `username`, `password` | As written, null when absent. `http://@h/` has an empty `username` |
| `host` | In lower case; an IP literal keeps its brackets; empty without an authority |
| `port` | `i64?`, null when absent or when only the colon is there |
| `path` | As written; at least `/` after an authority |
| `query`, `fragment` | As written, without `?` and `#`; null when absent, which differs from empty text |

An authority follows `//` only, so the `path` of `mailto:x@y`, of `urn:a:b` and of a relative reference is all the text after the scheme. The text of `toString()` reads back as an equal `Url`; `==` agrees with comparing that text, and `hash` agrees with it. The port is written as a decimal number, and an empty user name, query or fragment stays.

`withPath`, `withQuery` and `withFragment` give a new value with another part, and null removes a query or a fragment. A character that would end the part, and a control character, is written as a percent escape and the rest stays as it is, so the text cannot reach into another part. `resolve(relative)` resolves a reference against this URL by RFC 3986 §5.2 and removes dot segments. `origin()` is the scheme, the host and the port, and empty text without an authority.

`params()` reads the `query` as form encoding and gives a new `QueryParams` each time. `QueryParams` keeps the order and allows repeated and empty names: `get`, `getAll`, `hasKey`, `set`, `add`, `delete`, `entries` and `len`; `toString()` writes the form encoding. `QueryParams.parse(text)` reads a query on its own and skips one leading `?`.

`Url.parse`, `resolve`, `params`, `QueryParams.parse`, `decode` and `decodeForm` throw a `UrlError` with an offset in UTF-8 bytes from the start of the text that each of them reads. `decodeLossy` and `decodeFormLossy` report nothing: a malformed escape stays as it is, and bytes that are not UTF-8 become U+FFFD. `encodeForm` and `decodeForm` use `+` for a space, `encode` and `decode` do not.
### 15.16 TOML

`toml.parse(text, maxDepth: 128)` reads a document by TOML 1.0 and throws `TomlError.At { problem, line, column, message }` for its first mistake. Lines and columns count from 1, columns in characters. `toml.parseReport(text, maxDepth: 128)` does not throw: the `value` of its `Report` holds the accepted statements, and `diagnostics` every mistake with the fields of `TomlError.At`. `maxDepth` is how many tables and arrays may nest, the document being the first; more than 256 counts as 256.

A document is a `toml.Value`, whose variants are `Bool`, `Int`, `Float`, `String`, `DateTime`, `Array` and `Table`. A path starts at that value and names one inside it. A string selects a key of a table, and an integer an element of an array:

| Method | Result |
|---|---|
| `read<T>(...path)` | The value there; null if there is none or it has another type. Nothing is converted |
| `require<T>(...path)` | The same, but throws `TomlPathError.NotFound` or `TypeMismatch` with the text of the path, such as `server."a b"[0]` |
| `hasPath(...path)` | Whether a value is there |
| `write(path, value)` | Replaces the value there; a key that the table does not have goes to its end. Every earlier part has to exist |
| `remove(...path)` | Takes the value out, and tells whether there was one |
| `keys()` | The keys of a table in the order of the document; an empty array for another value |

`T` is `bool`, `i64`, `f64`, `string`, `toml.DateTime`, `Array<u8>` (an array of integers from 0 to 255), `Array<toml.Value>` or `toml.Value`, and another type is a compile error. A generic function passes its type on with `T: toml.Readable`. Reading as `f64` also accepts an integer that `f64` represents exactly, and another integer is another type; a float is never read as an integer. Without a path `read` and `require` read the value itself. The receiver of `write` and `remove` is a writable place, and other values that share its content do not change. An empty path, an element out of range and a missing earlier part are `NotFound`; an earlier part that is no container is a `TypeMismatch`.

`toml.value(x)` makes a `toml.Value` from a plain value: `bool`, a number except `u64`, `string`, `toml.DateTime`, `toml.Value`, and an `Array` or a `Map<string, …>` of these. Its constraint is `toml.Writable`. `toml.stringify(value)` writes a table as a document that reads back as the same value, except that tables come after the plain keys. It throws a `TomlError` at line and column 0 when there is no such document. A `toml.DateTime` and a `toml.WrittenFloat` keep the spelling of the document. The module reads and writes no files: write `toml.parse(io.readFile(path))`.

### 15.17 YAML

`yaml.parse(text, maxDepth: 128)` reads one document by YAML 1.2 and throws `YamlError.At { problem, line, column, message }` for its first mistake. Lines and columns count from 1, columns in characters. A text without a document is null, and more than one is a mistake; `yaml.parseAll(text, maxDepth: 128)` reads every document of a stream. `yaml.parseReport(text, maxDepth: 128)` does not throw: the `value` of its `Report` holds what is left without the mistakes, and `diagnostics` every mistake with the fields of `YamlError.At`.

A document is a `yaml.Value`, whose variants are `Null`, `Boolean`, `Integer`, `Float`, `String`, `Binary`, `Sequence`, `Mapping`, `Tagged` and `Alias`. Plain scalars have the types of the core schema. The keys of a mapping are strings, and the last value of a repeated key counts. An alias is read as the value of its anchor, and the aliases of one document may add at most a million nodes. Tags, `?` keys and collections as keys are not supported and are reported, so `parse` gives no `Tagged` and no `Alias`; these two are for `stringify`. `maxDepth` is how many sequences and mappings may nest; more than 256 counts as 256.

`read`, `require`, `hasPath`, `write`, `remove` and `keys` are those of [§15.16](#1516-toml): a string selects a key of a mapping, and an integer an element of a sequence. Their error is `YamlPathError`. `T` is `bool`, `i64`, `f64`, `string`, `Array<u8>`, `Array<yaml.Value>` or `yaml.Value`, and the constraint is `yaml.Readable`. An `Array<u8>` is read from a `Binary` and from a sequence of integers from 0 to 255. An integer is read as `f64` under the same rule as in TOML.

`yaml.value(x)` makes a `yaml.Value` from a plain value: `bool`, a number except `u64`, `string`, `Array<u8>` (a `Binary`), `yaml.Value`, and an `Array` or a `Map<string, …>` of these. Its constraint is `yaml.Writable`. Null is `yaml.Value.Null`. `yaml.stringify(value, indent: 2)` writes one document. It throws a `YamlError` at line and column 0 when more than 256 levels nest, when a mapping has a repeated key or not one value for each key, when a tag has not exactly one value, and when a tag or the name of an anchor is not one word. The module reads and writes no files: write `yaml.parse(io.readFile(path))`.

### 15.18 XML

`xml.parse(text)` reads one document by XML 1.0 and gives its root element. It throws `XmlError.At { problem, line, column, message }` for its first mistake. Lines and columns count from 1, columns in characters. `xml.parseReport(text)` does not throw: the `value` of its `Report` is the root element without the mistakes, or null if there is none, and `diagnostics` holds every mistake with the fields of `XmlError.At`. Both take the same options:

| Option | Default | Effect |
|---|---|---|
| `preserveWhitespace` | `false` | Keeps text of nothing but whitespace |
| `preserveComments` | `false` | Keeps the comments in the root element |
| `preserveCData` | `true` | Reads CDATA as `Node.CData`, and else as `Node.Text` |
| `validateEntities` | `true` | An unknown entity is a mistake, and else stays in the text as it is |
| `maxDepth` | `128` | How many elements may nest; more than 256 counts as 256 |

Each line end is read as LF, and a line end or a tab that an attribute value holds as such is read as a space. A character written as a reference, such as `&#xD;`, stays what it is, and a text with one is not dropped as whitespace. A name holds at most one colon, which stands between two names.

Processing instructions and a DOCTYPE are only checked and leave nothing in the result. The entities that a DOCTYPE defines have no effect.

A document consists of `xml.Node`, whose variants are `Document`, `Element`, `Text`, `Comment`, `CData` and `ProcessingInstruction`.

| Method | Result |
|---|---|
| `tag()` | The name of an element without its prefix, and null for another node |
| `qualifiedName()` | The name of an element as an `xml.Name`, which has the fields `prefix` and `local`; its `toString()` is the name as the document writes it. Null for another node |
| `attr(name)` | The value of an attribute, or null. The name is the one the document writes, prefix included: `"id"` never finds `a:id` |
| `attributes()` | Every attribute in the order of the document. An `xml.Attribute` has a `name` and a `value` |
| `namespace(prefix)` | What this element binds with `xmlns:prefix`, or with `xmlns` for an empty prefix. Null if the element itself does not say; the elements around it are not asked |
| `children()` | The nodes in an element or a document, and an empty array for another node |
| `text()` | The text and the CDATA of this node and all nodes in it, one after the other |

`children()` gives a copy. To walk through a large document without copies, take the `children` of a `Node.Element` with `match`.

`xml.Node.element(name, attributes: [], children: [])` and `xml.Node.document(children)` make nodes that hold copies of what they are given. A name is the one a document writes, such as `"svg:rect"`, also in `xml.Attribute(name, value)`. Every other node is written as its variant.

`xml.stringify(node, indent: 0, declaration: true, encoding: "UTF-8")` writes a node. With an `indent` above 0 each node has a line of its own, but the content of an element that holds text stays as it is. After a declaration the node has to be a document or an element; without one any node can be written alone. `encoding` only stands in the declaration and converts nothing. It throws an `XmlError` at line and column 0 when the result would not be XML: for a name that is none, two attributes of one name, a comment with `--`, an instruction with `?>`, a character that XML does not allow, more than 256 levels, and a document that has not exactly one root element or has text beside it. The module reads and writes no files: write `xml.parse(io.readFile(path))`.
<!-- /xr-spec:en -->
