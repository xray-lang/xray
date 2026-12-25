---
id: spec.15_standard_library
order: 016
---

<!-- xr-spec:cn -->
---

## 15. 标准库概览 (Standard Library)

> 实现参考：`stdlib/defs/*.def`、纯 Xray `stdlib/<module>/<module>.xr` export、`stdlib/types/*.xr` native type 声明，以及合并这些来源的 `scripts/gen_api_inventory.py`。
> MCP knowledge 和 API inventory 使用 source-derived inventory；`xray builtin-dump` 只作为运行时 builtin 视图输入之一。
> 详见 [附录 D stdlib 模块索引](#d-stdlib-模块索引)。

> **真实 stdlib 模块清单**（27 个，源码：`stdlib/<module>/*.c` / `stdlib/<module>/*.xr`）：
>
> `base64`、`cluster`、`compress`、`crypto`、`csv`、`datetime`、`encoding`、`http`、`io`、`log`、`math`、`mem`、`net`、`os`、`parallel`、`path`、`regex`、`runtime`、`sync`、`sys`、`text`、`time`、`toml`、`url`、`ws`、`xml`、`yaml`。
>
> 无需显式导入的 prelude 名称包括 `Array`、`Atomic`、`OsBarrier`、`BigInt`、`Channel`、`OsCondvar`、`TestFailure`、`JSON`（含 `JSON.Value` / `JSON.Object`）、`Map`、`OsMutex`、`OsOnce`、`Path`、`Range`、`Regex`、`OsRwLock`、`Set`、`Thread`。`Array<u8>` 是 `Array` 的具体化；`DateTime`、`Logger`、`NetConn`、`NetListener` 等模块类型需要从对应模块导入。详见 §1.5.6 / §2.2。

### 15.1 文件 IO 与系统

| 模块 | 主题 | 关键 API |
|--|--|--|
| `io` | 文件 IO + 文件系统 | `readFile` `writeFile` `readFileBytes` `writeFileBytes` `exists` `mkdir` `mkdirp` `remove` `readDir` `stat` `readStdin` `File` `BufReader` `BufWriter` `IoError` |
| `path` | 路径操作 | `join` `dirname` `basename` `extname` `normalize` `hasRoot` `isAbsolute` `resolve` `relative` `parse` `format` `separator` `isSeparator` `splitList` `joinList` |
| `os` | 操作系统接口、环境与子进程 | `platform()` `arch()` `eol` `args()` `argsBytes()` `env()` `envBytes()` `environment()` `setEnv()` `unsetEnv()` `exit()` `pid()` `parentPid()` `cwd()` `homeDir()` `tempDir()` `hostname()` `username()` `cpuCount()` `run()` `runShell()` `start()` `startDetached()` `pipe()` `kill()` |

> xray **没有**独立的 `fs` 模块，文件系统操作在 `io` 中；进程参数、环境变量和子进程在 `os` 中（见 §16.5）；改变工作目录使用 `io.chdir`。
> `os.platform()` / `os.arch()` 报告程序的目标平台；`os.eol` 和 `path.separator()` 由平台派生。

#### 15.1.1 文件操作的失败

`io` 的操作失败时抛出 `io.IoError`，不用返回值表示失败。`IoError` 的变体有 `NotFound`、`PermissionDenied`、`IsDirectory`、`NotDirectory`、`InvalidUtf8`，以及覆盖其余原因的 `Failed`。每个变体都带被拒绝的路径；`Failed` 另有操作名和可读的原因。`io.describe(e)` 给出一行说明。`os.chdir` 使用同一错误类型。

只有 `exists`、`isFile`、`isDir`、`isSymlink` 以 bool 回答，查询不到时为 `false`。

- `File.open(path, mode)` 的模式为 `Read`、`Truncate` 或 `Append`，默认 `Read`。`read(maxBytes)` 返回至多 `maxBytes` 个字节，空数组表示到达末尾。`write` 写完全部字节才返回。`close()` 可重复调用。
- `BufReader(file).readLine()` 在末尾返回 `null`，行尾的 `\n` 或 `\r\n` 不属于行内容。不是合法 UTF-8 的行抛出 `InvalidUtf8`。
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
| `url` | URL 解析与构造 | `URL` `QueryParams` `parse` `format` `parseQuery` `encode` `decode` |

> DNS 查询通过 `net.lookup(host)` 完成；没有独立的 `dns` 模块。

#### 15.2.1 TCP 数据路径

`net` 的 TCP API 明确区分三类数据路径：

- `read(conn)` / `write(conn, data)`：消息型路径，把 payload 暴露为 Xray `string`，适合协议解析、文本处理和需要检查内容的逻辑。
- `readInto(conn, bytes, maxlen?)` / `writeBytes(conn, bytes)`：可复用 `Array<u8>` buffer 路径，适合二进制协议热路径，避免为每个包创建临时字符串。
- `net.copy(src, dst)` / `copyBidirectional(a, b)`：流式 native 路径，payload 保持在可复用 C buffer 中，适合 proxy、relay、`net.copy(conn, conn)` echo 和其他不需要语言层查看每个字节的高吞吐场景。

设计原则：raw stream 不应为了“经过语言层”而创建临时字符串；只有业务逻辑需要看数据时才使用字符串 API。

TCP 等待操作使用协程友好的 netpoll 路径。`setReadDeadline(conn, deadline)`、`setWriteDeadline(conn, deadline)`、`setDeadline(conn, deadline)` 和 `setAcceptDeadline(listener, deadline)` 接受 `time.monotonic()` 毫秒 deadline；超时后操作按自身返回形态返回 `null` 或 `-1`，并通过 `lastError(handle)` / `lastErrno(handle)` 暴露诊断原因。同一连接同时最多有一个读和一个写，TLS 连接同时只有一个操作；多出的操作立即返回同样的失败形态，`lastError` 为 `Invalid`，不影响正在进行的操作。

`shutdownRead(conn)`、`shutdownWrite(conn)` 和 `shutdown(conn)` 暴露 TCP 半关闭语义。通用 proxy/relay 应优先使用 `copyBidirectional(a, b)`，它会在单向 EOF 后半关闭对端写侧，并返回两个方向的字节统计。

TLS 客户端连接统一使用 `dial(host, port, DialOptions(timeoutMs, true, alpnProtocols))`；需要自定义 CA、客户端证书或 STARTTLS 时使用 `TlsClientContext`。`TlsServerContext` 接受按服务端优先级排列的 ALPN 列表，`negotiatedProtocol(conn)` 返回双方协商的协议或 `null`。ALPN 只配置协商能力，是否接受选中结果仍由 HTTP/2、WebSocket 等协议模块决定。TLS read/write/copy 与 plain TCP 共享同一套 deadline、错误诊断和 typed handle 生命周期语义。

WebSocket 握手以首个 `CRLFCRLF` 结束。16 KiB 的握手头上限包含该分隔符。`ws.connect` 和 `ws.serve` 将同一次读取中分隔符之后的字节留给 `WsConn.recv`。这些字节可以是半帧、完整帧或多帧，仍须经过掩码、帧格式和消息大小检查。

自行完成升级时，可通过 `WsConn` 的末参数 `initialBytes` 传入已经读到的帧字节。该参数是 `Array<u8>`，默认为空数组。连接按原顺序先处理这些字节，再按需读取传输流。构造后修改调用方的数组不会改变连接的读缓冲区。

### 15.3 数据格式

| 模块 | 主题 |
|--|--|
| `yaml` | YAML |
| `toml` | TOML |
| `xml` | XML |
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
| `time` | `now()` `monotonic()` `micros()` `nanos()` `cpuNanos()` `localOffset(at)` `sleep(ms)` `sleepUntil(at)` `sleepMicros(us)` |
| `datetime` | `DateTime` 及 `now()` `utc()` `create()` `createUTC()` `fromTimestamp()` `parse()` 等工厂（详见 §14.13） |

标准库中没写单位的超时、截止时间和时长一律是毫秒，其他单位写进名字，如 `nanos`、`sleepMicros`。`now` 读墙钟，可能随系统校时跳变；测量时长和计算截止时间用 `monotonic`，`micros` 和 `nanos` 是同一时钟的更细读数。`localOffset(at)` 返回墙钟时刻 `at` 的本地偏移，`at + time.localOffset(at)` 即本地时间，东为正；宿主日历不能表示的时刻产生 `NumericRange`。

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
| `regex` | `compile(pattern)` 返回 `Regex`；详见 §14.14。正则字面量写作 `re"..."`，见 §1.6.7 |
| `text` | `lower` `upper` `trim` `trimStart` `trimEnd` `padStart` `padEnd` `reverseRunes` `translate` |
十进制文本解析由 exact scalar 静态命名空间提供：`i64.parse(s)` / `i64.tryParse(s)` 与 `f64.parse(s)` / `f64.tryParse(s)`。数值间转换使用显式 `as`。

### 15.9 日志与诊断

| 模块 | 关键 API |
|--|--|
| `log` | `debug` / `info` / `warn` / `error` / `fatal` / `child()`、source 位置开关、异步写入模式 |
| `runtime` | `liveBytes()` `liveObjects()` `liveHandles()` `sharedBytes()` |
| `mem` | `Buffer(size, align = 0)` 拥有一段从零开始的字节，`resize(size)` 新增的部分同样为零，`size` 为负时 panic；`pageAlloc()` / `pageFree()`；`unsafe fn` 形式的 `copy()` / `move()` / `set()` / `compare()`，`count` 个字节的有效性由调用者保证；`volatileLoad()` / `volatileStore()`；`fence()` |
| `sync` | 协程域同步：`Mutex.lock(fn(ref T))` / `tryLock(fn(ref T))`、`RwLock.read(fn(T))` / `write(fn(ref T))`、`Once` `Barrier` `Condvar` `CachePadded` `fence()` 等，需显式 `import sync`；锁回调、解锁发布与实现资格见 §10.9、§17 |
| `sys` | OS / 线程底层接口：编译器定义的 `sys.Thread.spawn(body)`，以及 `ThreadLocal`、`OsMutex` `OsRwLock` `OsCondvar` `OsBarrier` `OsOnce`、`Dylib`、`threadYield()`、`pinToCpu()`、`onSignal()`；子进程和管道在 `os` 中；主机 CPU 拓扑统一使用 `os.cpuCount()`，协程友好延时统一使用 `time.sleep(ms)` |

### 15.10 并行

`parallel` 导出 `forEach`、`map`、`mapInto`、`reduce` 以及 `Plan`，用于结构化 CPU 并行工作；语言关键字表中没有 `parallel` 关键字，需显式导入模块。

每次调用是一个批次，返回前所有回调都已结束。回调是同步的：不能挂起、抛错或启动任务。批次本身是挂起点（§10.4），因此不能在 `nosuspend` 函数、`parallel` 的回调和 `sys.Os*` 锁的回调里调用。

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

默认`Path`及`path.*`采用执行宿主规则；构造及`toString`保留原文本。`separator()`返回写路径时用的分隔符，`isSeparator(c)`判断读路径时遇到的分隔符，Windows同时接受两种斜杠。`splitList`与`joinList`读写`PATH`一类的搜索路径列表：Windows用分号分隔，双引号括起的部分可以含分号，POSIX用冒号分隔；`joinList`在没有能原样读回的写法时返回null。`path.posix`与`path.windows`两个模块另有固定的`sep`、`delimiter`常量。`hasRoot`表示存在根，`isAbsolute`表示无需cwd的完整定位；Windows的`C:child`及单根`\child`并非完整绝对路径。`join`保留点段，`normalize`才词法整理；`relative`返回`Path?`，不同根或关系不确定时为null。默认`resolve`只做词法绝对化，可查询真实cwd／per-drive上下文，不要求目标存在；`io.realpath`查询真实对象，`readlink`保留链接目标文本。

quoted导入`"std/path/posix"`／`"std/path/windows"`提供独立`PosixPath`／`WindowsPath`及各自Info，不能隐式传给IO。两者的纯`resolve(base,...parts)`要求明确的fully-qualified base，并返回可空结果，不读宿主cwd。普通Windows同时识别两种分隔；verbatim仅扫描反斜杠，device扫描两者；两类namespace的normalize保持原文本。根分类不能把残缺UNC、share或保留前缀当作完整路径；relative不以跨卷绝对fallback冒充相对结果。

`"std/path/logical"`的`LogicalPath`由`logical.from`／`LogicalPath.from`验证创建，private const表示不可公开修改。空值合法，非空值拒绝根、空／点组件、反斜杠及NUL；冒号可作为逻辑文本。`logical.join`以空值为单位元；`toNative(root,value)`需要明确完整宿主root并逐组件验证宿主可表示性，失败为null，不改变字符或隐式取得IO权限。Windows拒绝drive／ADS注入、禁用字符、尾点／空格及保留设备组件。映射不检查文件存在，不证明符号链接／junction／重命名后的对象包含关系，不提供sandbox。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 15. Standard Library Overview

> Implementation reference: `stdlib/defs/*.def`, pure-Xray `stdlib/<module>/<module>.xr` exports, `stdlib/types/*.xr` native type declarations, and `scripts/gen_api_inventory.py`, which merges those sources.
> MCP knowledge and the API inventory use the source-derived inventory; `xray builtin-dump` is only one runtime builtin-view input.
> See [Appendix D — stdlib module index](#d-stdlib-module-index).

> **Authoritative stdlib module list** (27 modules; source: `stdlib/<module>/*.c` / `stdlib/<module>/*.xr`):
>
> `base64`, `cluster`, `compress`, `crypto`, `csv`, `datetime`, `encoding`, `http`, `io`, `log`, `math`, `mem`, `net`, `os`, `parallel`, `path`, `regex`, `runtime`, `sync`, `sys`, `text`, `time`, `toml`, `url`, `ws`, `xml`, `yaml`.
>
> Prelude names available without an explicit import include `Array`, `Atomic`, `OsBarrier`, `BigInt`, `Channel`, `OsCondvar`, `TestFailure`, `JSON` (including `JSON.Value` / `JSON.Object`), `Map`, `OsMutex`, `OsOnce`, `Path`, `Range`, `Regex`, `OsRwLock`, `Set`, and `Thread`. `Array<u8>` is an `Array` specialization; module types such as `DateTime`, `Logger`, `NetConn`, and `NetListener` must be imported. See §1.5.6 / §2.2.

### 15.1 File I/O and System

| Module | Topic | Key APIs |
|--|--|--|
| `io` | file I/O + filesystem | `readFile` `writeFile` `readFileBytes` `writeFileBytes` `exists` `mkdir` `mkdirp` `remove` `readDir` `stat` `readStdin` `File` `BufReader` `BufWriter` `IoError` |
| `path` | path manipulation | `join` `dirname` `basename` `extname` `normalize` `hasRoot` `isAbsolute` `resolve` `relative` `parse` `format` `separator` `isSeparator` `splitList` `joinList` |
| `os` | OS interface, environment and child processes | `platform()` `arch()` `eol` `args()` `argsBytes()` `env()` `envBytes()` `environment()` `setEnv()` `unsetEnv()` `exit()` `pid()` `parentPid()` `cwd()` `homeDir()` `tempDir()` `hostname()` `username()` `cpuCount()` `run()` `runShell()` `start()` `startDetached()` `pipe()` `kill()` |

> Xray has **no** standalone `fs` module; filesystem operations live in `io`. Process arguments, environment variables and child processes belong to `os` (see §16.5); `io.chdir` changes the working directory.
> `os.platform()` / `os.arch()` report the target of the program; `os.eol` and `path.separator()` are derived from the platform.

#### 15.1.1 File Operation Failures

An `io` operation that fails throws `io.IoError`; it does not report the failure in its result. The variants are `NotFound`, `PermissionDenied`, `IsDirectory`, `NotDirectory`, `InvalidUtf8` and `Failed` for every other reason. Each variant carries the refused path; `Failed` also names the operation and a readable reason. `io.describe(e)` returns a one-line message. `os.chdir` uses the same error type.

Only `exists`, `isFile`, `isDir` and `isSymlink` answer with a bool, which is `false` when the query fails.

- `File.open(path, mode)` takes `Read`, `Truncate` or `Append`, and defaults to `Read`. `read(maxBytes)` returns at most `maxBytes` bytes; an empty array means the end. `write` returns only after all bytes are written. `close()` may be called again.
- `BufReader(file).readLine()` returns `null` at the end. The trailing `\n` or `\r\n` is not part of the line. A line that is not valid UTF-8 throws `InvalidUtf8`.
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
| `url` | URL parsing and construction | `URL` `QueryParams` `parse` `format` `parseQuery` `encode` `decode` |

> DNS lookups go through `net.lookup(host)`; there is no standalone `dns` module.

#### 15.2.1 TCP Data Paths

The `net` TCP API intentionally has three data paths:

- `read(conn)` / `write(conn, data)`: message path. Payload is exposed as an Xray `string`, suitable for protocol parsing, text handling, and logic that must inspect bytes.
- `readInto(conn, bytes, maxlen?)` / `writeBytes(conn, bytes)`: reusable `Array<u8>` buffer path for binary protocol hot loops without per-packet temporary strings.
- `net.copy(src, dst)` / `copyBidirectional(a, b)`: native stream path. Payload stays in a reusable C buffer, suitable for proxy, relay, `net.copy(conn, conn)` echo, and other high-throughput workloads that do not need to inspect every byte in Xray code.

Design rule: raw streams should not allocate temporary strings merely to pass through the language layer; use string APIs only when application logic needs the bytes.

TCP waiting operations use the coroutine-friendly netpoll path. `setReadDeadline(conn, deadline)`, `setWriteDeadline(conn, deadline)`, `setDeadline(conn, deadline)`, and `setAcceptDeadline(listener, deadline)` accept `time.monotonic()` millisecond deadlines; after a timeout, operations return their normal `null` or `-1` failure shape, and `lastError(handle)` / `lastErrno(handle)` expose diagnostic causes. A connection runs at most one read and one write at a time, and a TLS connection one operation; any further operation returns the same failure shape at once with `lastError` set to `Invalid`, and the one under way is not affected.

`shutdownRead(conn)`, `shutdownWrite(conn)`, and `shutdown(conn)` expose TCP half-close semantics. Generic proxy and relay code should prefer `copyBidirectional(a, b)`, which half-closes the opposite write side after one-way EOF and returns byte counts for both directions.

TLS clients use the single `dial(host, port, DialOptions(timeoutMs, true, alpnProtocols))` entry point. `TlsClientContext` supplies custom trust, client identity, and STARTTLS policy. `TlsServerContext` accepts an ALPN list in server-preference order, while `negotiatedProtocol(conn)` returns the selected protocol or `null`. ALPN configures negotiation only; HTTP/2, WebSocket, and other protocol modules own acceptance of the selected value. TLS read/write/copy share the same deadline, diagnostic error, and typed-handle lifecycle semantics as plain TCP.

The WebSocket handshake ends at the first `CRLFCRLF`. The 16 KiB header limit includes this delimiter. Both `ws.connect` and `ws.serve` preserve any bytes read beyond it for `WsConn.recv`. These bytes may contain part of a frame, a complete frame or several frames. Masking, frame format and message size checks still apply.

If you handle the upgrade yourself, pass any frame bytes already read as the final `WsConn` argument, `initialBytes`. It takes an `Array<u8>` and defaults to an empty array. The connection processes those bytes in order before reading more from the transport as needed. Changes to the caller's array after construction do not affect the connection's read buffer.

### 15.3 Data Formats

| Module | Topic |
|--|--|
| `yaml` | YAML |
| `toml` | TOML |
| `xml` | XML |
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
| `time` | `now()` `monotonic()` `micros()` `nanos()` `cpuNanos()` `localOffset(at)` `sleep(ms)` `sleepUntil(at)` `sleepMicros(us)` |
| `datetime` | `DateTime` plus factories such as `now()` `utc()` `create()` `createUTC()` `fromTimestamp()` and `parse()` (see §14.13) |

Every timeout, deadline and duration in the standard library that names no unit is in milliseconds. Any other unit is part of the name, as in `nanos` and `sleepMicros`. `now` reads the wall clock, which can step when the host is adjusted; measure durations and build deadlines with `monotonic`, whose finer readings are `micros` and `nanos`. `localOffset(at)` is the local offset at the wall time `at`, so `at + time.localOffset(at)` is local time, with east positive; an instant the host calendar cannot represent raises `NumericRange`.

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
| `regex` | `compile(pattern)` returns `Regex`; see §14.14. A regex literal is written `re"..."`, see §1.6.7 |
| `text` | `lower` `upper` `trim` `trimStart` `trimEnd` `padStart` `padEnd` `reverseRunes` `translate` |
Decimal text parsing is owned by exact scalar static namespaces: `i64.parse(s)` / `i64.tryParse(s)` and `f64.parse(s)` / `f64.tryParse(s)`. Numeric conversions use explicit `as`.

### 15.9 Logging and Diagnostics

| Module | Key APIs |
|--|--|
| `log` | `debug` / `info` / `warn` / `error` / `fatal` / `child()`, source-position toggles, async write mode |
| `runtime` | `liveBytes()` `liveObjects()` `liveHandles()` `sharedBytes()` |
| `mem` | `Buffer(size, align = 0)` owns bytes that start at zero, bytes added by `resize(size)` are zero too, and a negative `size` panics; `pageAlloc()` / `pageFree()`; `copy()` / `move()` / `set()` / `compare()` are `unsafe fn`, because the caller guarantees that `count` bytes are valid; `volatileLoad()` / `volatileStore()`; `fence()` |
| `sync` | coroutine-domain synchronization: `Mutex.lock(fn(ref T))` / `tryLock(fn(ref T))`, `RwLock.read(fn(T))` / `write(fn(ref T))`, `Once` `Barrier` `Condvar` `CachePadded` `fence()`, with explicit `import sync`, with lock callbacks, unlock publication and qualification specified in §10.9 and §17 |
| `sys` | low-level OS/thread surface: compiler-defined `sys.Thread.spawn(body)`, plus `ThreadLocal`, `OsMutex`, `OsRwLock`, `OsCondvar`, `OsBarrier`, `OsOnce`, `Dylib`, `threadYield()`, `pinToCpu()`, and `onSignal()`; child processes and pipes belong to `os`; use `os.cpuCount()` for host CPU topology and `time.sleep(ms)` for coroutine-friendly delays |

### 15.10 Parallelism

`parallel` exports `forEach`, `map`, `mapInto`, `reduce` and `Plan` for structured CPU-parallel work. `parallel` is not a language keyword; import the module explicitly.

Each call is one batch, and every callback has ended when it returns. A callback is synchronous: it cannot suspend, throw or start tasks. The batch itself is a suspension point (§10.4), so a `nosuspend` function, a callback of `parallel` and a callback of a `sys.Os*` lock cannot make one.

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

Default `Path` and `path.*` follow the execution host. Construction and `toString` preserve exact text. `separator()` is the separator to write in a path, and `isSeparator(c)` recognizes one while reading; Windows accepts both slashes. `splitList` and `joinList` read and write search path lists such as `PATH`: Windows separates entries with semicolons and lets double quotes enclose one, POSIX separates them with colons. `joinList` returns null when the entries have no spelling that reads back the same. The `posix` and `windows` modules also export fixed `sep` and `delimiter` constants. `hasRoot` detects a root, while `isAbsolute` means fully qualified without cwd. Windows `C:child` and a single-root `\child` are not fully qualified. `join` preserves dot segments; `normalize` performs lexical cleanup. Nullable `relative` refuses incompatible or uncertain roots. Default `resolve` is lexical absolute resolution and may read real cwd/per-drive context; it does not require a target to exist. `io.realpath` queries a filesystem object, and `readlink` preserves target text.

Quoted `"std/path/posix"` and `"std/path/windows"` expose independent `PosixPath`/`WindowsPath` and Info types without implicit IO conversion. Their pure nullable `resolve(base,...parts)` requires an explicit fully-qualified base and never reads host cwd. Ordinary Windows paths accept both separators; verbatim scans only backslash, while device paths scan both. Both namespace categories preserve raw text in normalize. Incomplete UNC/share/reserved prefixes are not fully qualified. Relative resolution never returns an absolute fallback across roots.

`"std/path/logical"` exposes immutable `LogicalPath`, validated by `logical.from` or `LogicalPath.from`. Empty input is legal; nonempty input refuses roots, empty/dot components, backslash and NUL. A colon is permitted as logical text. Empty values are join identities. `toNative(root,value)` requires an explicit absolute host root and validates each component's host representability, returning null on refusal without character substitution or implicit IO authority. Windows refuses drive/ADS injection, forbidden characters, trailing dot/space and reserved device components. Mapping does not check existence or establish containment through symlinks, junctions or renames, and is not a sandbox.
<!-- /xr-spec:en -->
