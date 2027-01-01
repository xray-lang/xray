---
id: spec.18_error_codes
order: 019
---

<!-- xr-spec:cn -->
---

## 18. 错误码 (Error Codes)

> 唯一真值源：`src/shared/xerror_codes.h`，它只含编译器或运行时真正会报告的编号。用户可见格式为 `Exxxx`。编号可保留空洞，不得用头文件中不存在的名称补齐。

词法和语法错误大多没有编号，消息直接说明问题，例如 `expected expression`。

### 18.1 Parser

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0207` | `XR_ERR_SYN_INVALID_ASSIGN` | 非法赋值目标或形式，或把赋值当作值使用 |
| `E0208` | `XR_ERR_SYN_EFFECTLESS_STMT` | 表达式语句没有任何效果，结果被丢弃（见 §1.2.1） |
| `E0209` | `XR_ERR_SYN_TRY_FORM` | 需要 `try { ... }`、`try?` 或 `try!` |
| `E0210` | `XR_ERR_SYN_THROWS_TYPE` | `throws` 后面没有写错误类型；允许任意错误时写 `throws(Error)`（见 §5.2.1.1） |
| `E0211` | `XR_ERR_SYN_CLASS_MODIFIER` | 类或方法的修饰词不存在、位置不对，或不能这样组合 |
| `E0212` | `XR_ERR_SYN_OPERATOR_DECLARATION` | 运算符声明不允许这样写：只能声明 `==` 和 `<`，两个操作数都是声明它的类型，结果是 `bool`（见 §5.9） |

### 18.2 编译与静态分析

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0302` | `XR_ERR_CMP_REDEFINED_VAR` | 重复定义变量 |
| `E0304` | `XR_ERR_CMP_INVALID_BREAK` | 非法 `break` |
| `E0305` | `XR_ERR_CMP_INVALID_CONTINUE` | 非法 `continue` |
| `E0306` | `XR_ERR_CMP_INVALID_RETURN` | 非法 `return` |
| `E0322` | `XR_ERR_TYPE_NOT_INDEXABLE` | 静态类型不可下标 |
| `E0323` | `XR_ERR_TYPE_NOT_ITERABLE` | 静态类型不可迭代 |
| `E0324` | `XR_ERR_TYPE_INVALID_OPERAND` | 操作数类型非法 |
| `E0325` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY` | Map 字面量中静态可确定的两个显式键重复 |
| `E0326` | `XR_ERR_COLLECTION_LITERAL_TYPES` | 无上下文的集合字面量无法取得同一元素、键或值类型 |
| `E0327` | `XR_ERR_NAMED_ARGUMENT_BINDING` | 命名实参绑定错误：未知、重复、顺序、rest 或间接调用 |
| `E0328` | `XR_ERR_ANALYZE_UNION_AMBIGUOUS` | 数值字面量在同一数值族中命中多个 union 成员；为值标注一个成员类型（见 §2.6）|
| `E0329` | `XR_ERR_ANALYZE_UNION_CONVERSION` | union 之间隐式转换（含子集到超集）；用 `match` 重建（见 §2.6）|
| `E0330` | `XR_ERR_ANALYZE_LARGE_COPY` | 超过 128 字节的值会多出一份，却没有写明；写 `ref`、`move`、`copy` 或 struct 展开（见 §2.14.3）|

#### 错误签名诊断

freestanding 目标尚未实现，所以 `E0333` 目前只在写了 `@strict(alloc)` 的函数上发出。其余各条都已发出。

| 代码 | C 名称 | 触发条件 |
|--|--|--|
| `E0331` | `XR_ERR_ANALYZE_UNDECLARED_ERROR` | 逃逸错误不包含于所在函数声明的错误类型 |
| `E0332` | `XR_ERR_ANALYZE_ERROR_OVERRIDE` | 实现或覆写的错误类型不是被实现签名的子集 |
| `E0333` | `XR_ERR_ANALYZE_ERASED_THROWS` | freestanding 或 `@strict(alloc)` 中使用擦除错误类型 `throws(Error)` |
| `E0334` | `XR_ERR_ANALYZE_CATCH_TYPE_NAME` | catch 头部单个大写开头标识符，提示使用 `catch (e: T)` |
| `E0335` | `XR_ERR_ANALYZE_IMPORTED_TOP_LEVEL` | 被导入模块包含独立的表达式语句或控制流语句；移到入口文件，模块只保留声明及状态初始化 |
| `E0336` | `XR_ERR_ANALYZE_REDUNDANT_TRY` | `try?`、`try!` 或 `try` 语句没有业务错误来源（直接 throw、可抛调用、await、scope） |
| `E0337` | `XR_ERR_ANALYZE_CATCH_PANIC` | panic 不可捕获。请删除 `catch panic`，可恢复的失败应声明为业务错误 |

#### 线程要求诊断

| 代码 | C 名称 | 触发条件 |
|--|--|--|
| `E0338` | `XR_ERR_ANALYZE_THREAD` | 可能在其他线程上运行的代码调用 `main fn` 或 `pinned fn`、启动 `go(main)`、使用库模块的 `var`，或把这样的函数存进不带线程要求的函数类型；库文件写了 `@entry(main)`（见 §5.2.11）|
| `E0339` | `XR_ERR_ANALYZE_MUST_NOT_ALLOCATE` | 可能分配内存的函数放在了必须从不分配的位置：`@strict(alloc)` 函数本身、它的覆写，以及它会调用的回调参数。诊断列出到分配处为止的调用链（见 §5.2.11） |
| `E0340` | `XR_ERR_ANALYZE_DRAIN_HOLDS_SENDER` | 只有通道关闭才能结束的接收循环或调用开始时，当前函数还持有该通道的发送端（见 §10.5） |
| `E0341` | `XR_ERR_ANALYZE_LOOP_CAPTURE` | 可能在本轮之后使用的函数值使用了 C 风格 `for` 头里的变量，而这个变量每轮都会改变（见 §4.4） |

#### Analyzer

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0350` | `XR_ERR_ANALYZE` | 通用 analyzer 错误 |
| `E0351` | `XR_ERR_ANALYZE_UNDEFINED_VAR` | 名称未定义 |
| `E0352` | `XR_ERR_ANALYZE_TYPE_MISMATCH` | 类型不匹配 |
| `E0353` | `XR_ERR_ANALYZE_CONST_ASSIGN` | 静态检查发现常量赋值 |
| `E0354` | `XR_ERR_ANALYZE_NOT_CALLABLE` | 被调用值不可调用 |
| `E0355` | `XR_ERR_ANALYZE_WRONG_ARG_COUNT` | 实参数量错误 |
| `E0356` | `XR_ERR_ANALYZE_ARG_TYPE` | 实参类型错误 |
| `E0357` | `XR_ERR_ANALYZE_GENERIC_COUNT` | 泛型实参数量错误 |
| `E0358` | `XR_ERR_ANALYZE_GENERIC_CONSTRAINT` | 约束不满足；包括要求 `Copyable` 的地方得到了不可复制的值，以及 struct 或 enum 含有不可复制的部分却没有声明为 `move`（§5.4.3） |
| `E0359` | `XR_ERR_ANALYZE_SUPER_FIRST` | `super(...)` 不是首个构造动作 |
| `E0360` | `XR_ERR_ANALYZE_SUPER_THIS` | `super(...)` 前访问 `this` |
| `E0361` | `XR_ERR_ANALYZE_SUPER_REQUIRED` | 派生构造函数缺少 `super(...)` |
| `E0362` | `XR_ERR_ANALYZE_SUPER_INVALID` | 非派生类非法使用 `super` |
| `E0363` | `XR_ERR_ANALYZE_CLOSURE_CAPTURE` | 闭包、并行执行的函数、类型成员或导出函数使用了它不能使用的外层绑定（§5.2.8、§10.2） |
| `E0364` | `XR_ERR_ANALYZE_AWAIT_TYPE` | `await` 操作数类型非法 |
| `E0365` | `XR_ERR_ANALYZE_MISSING_TYPE` | 缺少可推断的类型或初始化器 |
| `E0366` | `XR_ERR_ANALYZE_INTRINSIC_NOT_A_VALUE` | 将 intrinsic 当作普通值使用 |
| `E0367` | `XR_ERR_ANALYZE_INTERFACE_NOT_IMPLEMENTED` | 未完整实现 interface |
| `E0368` | `XR_ERR_ANALYZE_TUPLE_FIELD_NAME` | tuple 字段名非法 |
| `E0369` | `XR_ERR_ANALYZE_TUPLE_FIELD_RANGE` | tuple 字段越界 |
| `E0370` | `XR_ERR_ANALYZE_THROW_NON_EXCEPTION` | `throw` 操作数不是允许的 enum 错误值 |
| `E0371` | `XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE` | `match` 不穷尽 |
| `E0372` | `XR_ERR_ANALYZE_USED_BEFORE_ASSIGN` | 赋值前使用，包括顶层语句经函数使用尚未赋值的绑定（§5.2.8） |
| `E0373` | `XR_ERR_ANALYZE_TUPLE_IMMUTABLE` | 修改不可变 tuple |
| `E0374` | `XR_ERR_ANALYZE_OVERRIDE_MISMATCH` | override 契约不匹配 |
| `E0375` | `XR_ERR_ANALYZE_HASHABLE_CONTRACT` | Map/Set 元素缺少 hash/equality 契约 |
| `E0376` | `XR_ERR_ANALYZE_CONDITION_TYPE` | 条件类型非法 |
| `E0377` | `XR_ERR_ANALYZE_VISIBILITY` | 可见性违规 |
| `E0378` | `XR_ERR_ANALYZE_CONST_FIELD` | 修改 const 字段 |
| `E0379` | `XR_ERR_ANALYZE_POSSIBLY_NULL` | 可能为 null 的值被不安全使用（触发规则见 §2.13 N-12）|
| `E0380` | `XR_ERR_ANALYZE_UNKNOWN_FIELD` | 访问或设置类型上不存在的字段 / 成员 |
| `E0381` | `XR_ERR_ANALYZE_MISSING_FIELD` | 聚合字面量缺少必填字段 |
| `E0382` | `XR_ERR_ANALYZE_BORROW_CONFLICT` | 借用冲突，包括 owner 失效、同次调用的 `ref` 路径重叠、只读实参所在的位置在调用返回前被改动、被调方访问借出的变量或字段、传入的函数可能访问被调方借出的字段、借用共享位置跨挂起，及引用迭代期间经其他路径访问容器；引用迭代的实现资格见 §17 |
| `E0383` | `XR_ERR_ANALYZE_BORROW_ESCAPE` | 借用逃逸出 owner 作用域，或借来的容器未写 `copy` 就被保存或交出、借来的不可复制的值被交出（新名字、返回、字段、容器、`move` 参数、逃逸闭包捕获、跨执行边界） |
| `E0384` | `XR_ERR_ANALYZE_BORROW_SOURCE` | 借用来源不是稳定且唯一可推断的 owner（临时 owner、多来源返回、借自局部值） |
| `E0385` | `XR_ERR_ANALYZE_MUST_NOT_SUSPEND` | 可能挂起的函数放在了必须从不挂起的位置：普通 `fn` 类型的位置、要求同步的回调参数、没有写 `suspend fn` 的接口方法或父类方法的实现、`@strict(suspend)` 函数。诊断列出到挂起原因为止的调用链 |
| `E0387` | `XR_ERR_ANALYZE_DEFER_MAY_THROW` | 错误可从 `defer` cleanup 块逃逸（见 §8.3.1） |
| `E0388` | `XR_ERR_ANALYZE_MONO_BUDGET` | 程序超出单态化实例预算（广度）；每个实例克隆一份完整声明。未实现——见 §9.4 |
| `E0389` | `XR_ERR_ANALYZE_MONO_DEPTH` | 单态化嵌套超出深度预算；多态递归（`f<T>` 请求 `f<Box<T>>`）没有有限特化，必然触发——见 §9.4 |
| `E0392` | `XR_ERR_ANALYZE_DEFER_SUSPEND` | 生成器的 defer 体可能挂起或创建任务；普通函数的 defer 体不受此限——见 §4.9 / §8.3 |
| `E0393` | `XR_ERR_ANALYZE_CLOSURE_CYCLE` | 闭包与捕获对象形成引用环 |
| `E0394` | `XR_ERR_ANALYZE_WEAK_FIELD` | weak 字段类型或执行域约束违规 |
| `E0395` | `XR_ERR_ANALYZE_DEFER_CONTROL` | defer 体以 `return` 退出所在函数，或以 `break` / `continue` 跳出 cleanup 边界 |
| `E0396` | `XR_ERR_ANALYZE_BINDING_STATE` | 读取已移动或可能已移动的绑定 |
| `E0397` | `XR_ERR_ANALYZE_MOVE_CAPABILITY` | move 的能力或约束不满足；或已有的容器、类型参数的值留在原处又要放进另一处，没有写 `move` 或 `copy`；不可复制的值只能写 `move`，或用 `exchange` 换出 |
| `E0398` | `XR_ERR_ANALYZE_FUNCTION_ESCAPE` | 不逃逸函数参数或捕获它的闭包跨调用保存、返回或转交 |
| `E0399` | `XR_ERR_ANALYZE_UNION_TYPE_PARAMETER` | union 成员含类型参数；泛型代码改用具名 enum（见 §2.6）|

### 18.3 运行时

#### Null、算术与容器

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0413` | `XR_ERR_NULL_UNWRAP` | 强制解包 null |
| `E0420` | `XR_ERR_DIV_BY_ZERO` | 除零 |
| `E0421` | `XR_ERR_MOD_BY_ZERO` | 模零 |
| `E0422` | `XR_ERR_OVERFLOW` | 算术溢出或数值转换越界（含 NaN / 无穷大转整数） |
| `E0430` | `XR_ERR_INDEX_OUT_OF_BOUNDS` | 下标越界 |
| `E0431` | `XR_ERR_KEY_NOT_FOUND` | Map 键不存在 |
| `E0432` | `XR_ERR_ITERATOR_EXHAUSTED` | 耗尽后仍调用 `Iterator<T>` 的 `next()` / `nth()`，违反两步拉取协议——见 §5.3.5 |
| `E0433` | `XR_ERR_STRING_SLICE_RANGE` | `string.slice` 的 rune 半开区间非法；消息为 `string slice range is invalid` |
| `E0434` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY_RUNTIME` | Map 字面量构造时发现两个显式键重复；消息含两处源位置 |

#### match、defer 与断言

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0442` | `XR_ERR_MATCH_FAILURE` | 运行时 match 失败 |
| `E0444` | `XR_ERR_DEFER_ASYNC` | defer cleanup 尝试创建任务或抵达调度器；在任何该类侧效前失败关闭 |
| `E0445` | `XR_ERR_ASSERTION_FAILED` | 断言失败的 panic |
| `E0446` | `XR_ERR_TRY_ASSERT_FAILED` | `try!` 遇到错误时的 panic |

### 18.4 模块与 coroutine

| 代码 | C 名称 | 含义 |
|--|--|--|
| `E0501` | `XR_ERR_MOD_NOT_FOUND` | 模块不存在 |
| `E0502` | `XR_ERR_MOD_LOAD_FAILED` | 模块加载失败 |
| `E0503` | `XR_ERR_MOD_NO_EXPORT` | 名称未导出 |
| `E0504` | `XR_ERR_MOD_CIRCULAR` | 循环模块依赖 |
| `E0505` | `XR_ERR_MOD_UNINITIALIZED` | 运行时 panic：库模块中较早的初始化表达式经调用读到本模块尚未初始化的值（§11.6）；消息为 `module value read before its initializer ran` |
| `E0701` | `XR_ERR_CORO_DEADLOCK` | coroutine 死锁 |
| `E0704` | `XR_ERR_CORO_BLOCKING_EXHAUSTED` | 阻塞调用线程上限耗尽 |
| `E0705` | `XR_ERR_CORO_DISCARDED_ERROR` | `go` 语句丢弃了 `E` 不是 `Never` 的任务，业务错误没有观察者 |
| `E0706` | `XR_ERR_CORO_DROPPED_SEND` | 发送的结果没有被使用，没有送出的消息会无声消失 |
| `E0707` | `XR_ERR_CORO_SELECT_CLOSED` | `select` 的发送目标缺少 `closed` 分支 |

### 18.5 语法引导

| 代码 | C 名称 | 被拒形式 / 含义 |
|--|--|--|
| `E0801` | `XR_ERR_SYN_RETURN_MULTI_REMOVED` | `return a, b` 无效；元组返回写作 `return (a, b)` |
| `E0802` | `XR_ERR_SYN_BINDING_CAPABILITY_REMOVED` | `owned` / `shared` 绑定语法无效；使用 `var` 或 `const`，所有权与共享由值能力和显式 copy/move 边界推断 |
| `E0804` | `XR_ERR_SYN_VOID_REMOVED` | `-> void` 无效；无返回值写作 `-> ()` 或省略 |

运行时 panic 在故障点结束进程。`throw <enum>` 按签名传播业务错误。传播规则见 §8 与 §16。
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 18. Error Codes

> The single source of truth is `src/shared/xerror_codes.h`, which holds only the numbers that the compiler or the runtime reports. User-facing rendering is `Exxxx`. Gaps are allowed and must not be filled with names absent from the header.

Most lexical and syntax errors have no number. Their message states the problem, for example `expected expression`.

### 18.1 Parser

| Code | C name | Meaning |
|--|--|--|
| `E0207` | `XR_ERR_SYN_INVALID_ASSIGN` | invalid assignment target or form, or an assignment used as a value |
| `E0208` | `XR_ERR_SYN_EFFECTLESS_STMT` | expression statement has no effect; its result is discarded (see §1.2.1) |
| `E0209` | `XR_ERR_SYN_TRY_FORM` | Expected `try { ... }`, `try?` or `try!`. |
| `E0210` | `XR_ERR_SYN_THROWS_TYPE` | `throws` names no error type; write `throws(Error)` to permit every error (see §5.2.1.1) |
| `E0211` | `XR_ERR_SYN_CLASS_MODIFIER` | a modifier of a class or method does not exist, stands in the wrong place, or cannot be combined this way |
| `E0212` | `XR_ERR_SYN_OPERATOR_DECLARATION` | an operator declaration is not allowed in this form: only `==` and `<` can be declared, with two operands of the declaring type and a `bool` result (see §5.9) |

### 18.2 Compilation and Static Analysis

| Code | C name | Meaning |
|--|--|--|
| `E0302` | `XR_ERR_CMP_REDEFINED_VAR` | redefined variable |
| `E0304` | `XR_ERR_CMP_INVALID_BREAK` | invalid `break` |
| `E0305` | `XR_ERR_CMP_INVALID_CONTINUE` | invalid `continue` |
| `E0306` | `XR_ERR_CMP_INVALID_RETURN` | invalid `return` |
| `E0322` | `XR_ERR_TYPE_NOT_INDEXABLE` | static type is not indexable |
| `E0323` | `XR_ERR_TYPE_NOT_ITERABLE` | static type is not iterable |
| `E0324` | `XR_ERR_TYPE_INVALID_OPERAND` | invalid operand type |
| `E0325` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY` | Two statically determined explicit Map literal keys are equivalent |
| `E0326` | `XR_ERR_COLLECTION_LITERAL_TYPES` | A context-free collection literal has incompatible element, key or value types |
| `E0327` | `XR_ERR_NAMED_ARGUMENT_BINDING` | Invalid named argument binding (unknown name, duplicate, order, rest or indirect call) |
| `E0328` | `XR_ERR_ANALYZE_UNION_AMBIGUOUS` | a numeric literal fits several union members of its own numeric family; annotate the value with one member type (see §2.6) |
| `E0329` | `XR_ERR_ANALYZE_UNION_CONVERSION` | implicit conversion between union types, including subset to superset; rebuild it with `match` (see §2.6) |
| `E0330` | `XR_ERR_ANALYZE_LARGE_COPY` | a value of more than 128 bytes would get a second one without a word; write `ref`, `move`, `copy` or a struct spread (see §2.14.3) |

#### Error-signature diagnostics

There is no freestanding target yet, so `E0333` is reported only for a function with `@strict(alloc)`. All the others are reported everywhere.

| Code | C name | Trigger |
|--|--|--|
| `E0331` | `XR_ERR_ANALYZE_UNDECLARED_ERROR` | Escaping error is outside the enclosing declared error type |
| `E0332` | `XR_ERR_ANALYZE_ERROR_OVERRIDE` | Implementation or override error type is not a subset of its required signature |
| `E0333` | `XR_ERR_ANALYZE_ERASED_THROWS` | The erased error type `throws(Error)` in freestanding or `@strict(alloc)` |
| `E0334` | `XR_ERR_ANALYZE_CATCH_TYPE_NAME` | Single uppercase-leading catch identifier; suggest catch (e: T) |
| `E0335` | `XR_ERR_ANALYZE_IMPORTED_TOP_LEVEL` | Imported module contains a standalone expression or control-flow statement; move it to the entry file and retain only declarations and state initialization |
| `E0336` | `XR_ERR_ANALYZE_REDUNDANT_TRY` | A `try?`, `try!` or `try` statement has no business-error source (direct throw, throwing call, await or scope) |
| `E0337` | `XR_ERR_ANALYZE_CATCH_PANIC` | A panic cannot be caught. Remove `catch panic` and declare recoverable failures as business errors |

#### Thread Diagnostics

| Code | C name | Reported when |
|--|--|--|
| `E0338` | `XR_ERR_ANALYZE_THREAD` | Code that can run on other threads calls a `main fn` or a `pinned fn`, starts `go(main)`, uses a `var` of a library module, or keeps such a function in a function type that asks for no thread; a library file has `@entry(main)` (see §5.2.11) |
| `E0339` | `XR_ERR_ANALYZE_MUST_NOT_ALLOCATE` | A function that may allocate stands where one must never allocate: a function with `@strict(alloc)`, an override of it, or a callback that it calls. The diagnostic lists the calls down to the allocation (see §5.2.11) |
| `E0340` | `XR_ERR_ANALYZE_DRAIN_HOLDS_SENDER` | A receive loop or a call that ends only when the channel is closed starts while the current function still has a sender of it (see §10.5) |
| `E0341` | `XR_ERR_ANALYZE_LOOP_CAPTURE` | A function value that may be used after its turn uses a variable of a C-style `for` head, which changes with each turn (see §4.4) |

#### Analyzer

| Code | C name | Meaning |
|--|--|--|
| `E0350` | `XR_ERR_ANALYZE` | generic analyzer error |
| `E0351` | `XR_ERR_ANALYZE_UNDEFINED_VAR` | undefined name |
| `E0352` | `XR_ERR_ANALYZE_TYPE_MISMATCH` | type mismatch |
| `E0353` | `XR_ERR_ANALYZE_CONST_ASSIGN` | analyzer-detected const assignment |
| `E0354` | `XR_ERR_ANALYZE_NOT_CALLABLE` | called value is not callable |
| `E0355` | `XR_ERR_ANALYZE_WRONG_ARG_COUNT` | wrong argument count |
| `E0356` | `XR_ERR_ANALYZE_ARG_TYPE` | wrong argument type |
| `E0357` | `XR_ERR_ANALYZE_GENERIC_COUNT` | wrong generic argument count |
| `E0358` | `XR_ERR_ANALYZE_GENERIC_CONSTRAINT` | a constraint is not satisfied; this includes a value that cannot be copied where `Copyable` is required, and a struct or an enum that contains one without being declared `move` (§5.4.3) |
| `E0359` | `XR_ERR_ANALYZE_SUPER_FIRST` | `super(...)` is not the first construction action |
| `E0360` | `XR_ERR_ANALYZE_SUPER_THIS` | `this` accessed before `super(...)` |
| `E0361` | `XR_ERR_ANALYZE_SUPER_REQUIRED` | derived constructor omits `super(...)` |
| `E0362` | `XR_ERR_ANALYZE_SUPER_INVALID` | invalid `super` in a non-derived class |
| `E0363` | `XR_ERR_ANALYZE_CLOSURE_CAPTURE` | a closure, a function that runs beside the script, a member of a type, or an exported function uses an outer binding that it cannot use (§5.2.8, §10.2) |
| `E0364` | `XR_ERR_ANALYZE_AWAIT_TYPE` | invalid `await` operand type |
| `E0365` | `XR_ERR_ANALYZE_MISSING_TYPE` | no inferable type or initializer |
| `E0366` | `XR_ERR_ANALYZE_INTRINSIC_NOT_A_VALUE` | Intrinsic used as an ordinary value |
| `E0367` | `XR_ERR_ANALYZE_INTERFACE_NOT_IMPLEMENTED` | incomplete interface implementation |
| `E0368` | `XR_ERR_ANALYZE_TUPLE_FIELD_NAME` | invalid tuple field name |
| `E0369` | `XR_ERR_ANALYZE_TUPLE_FIELD_RANGE` | tuple field out of range |
| `E0370` | `XR_ERR_ANALYZE_THROW_NON_EXCEPTION` | `throw` operand is not an allowed enum error value |
| `E0371` | `XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE` | non-exhaustive `match` |
| `E0372` | `XR_ERR_ANALYZE_USED_BEFORE_ASSIGN` | use before assignment, including a top-level statement that reaches a binding without a value through a function (§5.2.8) |
| `E0373` | `XR_ERR_ANALYZE_TUPLE_IMMUTABLE` | mutation of an immutable tuple |
| `E0374` | `XR_ERR_ANALYZE_OVERRIDE_MISMATCH` | override contract mismatch |
| `E0375` | `XR_ERR_ANALYZE_HASHABLE_CONTRACT` | Map/Set element lacks hash/equality contract |
| `E0376` | `XR_ERR_ANALYZE_CONDITION_TYPE` | invalid condition type |
| `E0377` | `XR_ERR_ANALYZE_VISIBILITY` | visibility violation |
| `E0378` | `XR_ERR_ANALYZE_CONST_FIELD` | mutation of a const field |
| `E0379` | `XR_ERR_ANALYZE_POSSIBLY_NULL` | unsafe use of a possibly-null value (trigger rules in §2.13 N-12) |
| `E0380` | `XR_ERR_ANALYZE_UNKNOWN_FIELD` | reading or setting a field / member the type does not declare |
| `E0381` | `XR_ERR_ANALYZE_MISSING_FIELD` | aggregate literal omits a required field |
| `E0382` | `XR_ERR_ANALYZE_BORROW_CONFLICT` | borrow conflict, including owner invalidation, overlapping `ref` paths in one call, a change of the place of an argument that is only read before the call returns, a callee reaching a lent variable or field, a function passed to a callee that may reach a field that the callee lends, a borrow of a shared place that stays live across suspension, and container access through another path during reference iteration, with qualification of reference iteration in §17 |
| `E0383` | `XR_ERR_ANALYZE_BORROW_ESCAPE` | a borrow escapes its owner's scope, or a borrowed container is kept or handed over without `copy`, or a borrowed value that cannot be copied is given away (new name, return, field, container, `move` parameter, escaping closure capture, execution boundary) |
| `E0384` | `XR_ERR_ANALYZE_BORROW_SOURCE` | the borrow source is not a stable, uniquely inferable owner (temporary owner, multi-source return, borrowed from a local) |
| `E0385` | `XR_ERR_ANALYZE_MUST_NOT_SUSPEND` | A function that may suspend stands where one must never suspend: a place whose type is a plain `fn`, a callback parameter that has to be synchronous, a method for an interface or parent method without `suspend fn`, or a `@strict(suspend)` function. The diagnostic lists the calls down to the cause |
| `E0387` | `XR_ERR_ANALYZE_DEFER_MAY_THROW` | an error can escape a `defer` cleanup block (see §8.3.1) |
| `E0388` | `XR_ERR_ANALYZE_MONO_BUDGET` | the program exceeds the monomorphization instance budget (breadth); each instance clones a whole declaration. Unimplemented; see §9.4 |
| `E0389` | `XR_ERR_ANALYZE_MONO_DEPTH` | monomorphization nested past the depth budget; polymorphic recursion (`f<T>` requesting `f<Box<T>>`) has no finite specialization and always reaches it; see §9.4 |
| `E0392` | `XR_ERR_ANALYZE_DEFER_SUSPEND` | a defer body of a generator may suspend or create a task; a defer body of any other function may do both; see §4.9 / §8.3 |
| `E0393` | `XR_ERR_ANALYZE_CLOSURE_CYCLE` | Closure and captured object form a reference cycle |
| `E0394` | `XR_ERR_ANALYZE_WEAK_FIELD` | Invalid weak field type or execution domain |
| `E0395` | `XR_ERR_ANALYZE_DEFER_CONTROL` | a defer body exits its function with `return`, or crosses the cleanup boundary with `break` / `continue` |
| `E0396` | `XR_ERR_ANALYZE_BINDING_STATE` | Read of a moved or possibly moved binding |
| `E0397` | `XR_ERR_ANALYZE_MOVE_CAPABILITY` | Move capability or constraint violation, or a container or a value of a type parameter that stays where it is and is also put elsewhere, without `move` or `copy`; a value that cannot be copied takes `move`, or leaves its place through `exchange` |
| `E0398` | `XR_ERR_ANALYZE_FUNCTION_ESCAPE` | A non-escaping function parameter or capturing closure crosses its invocation |
| `E0399` | `XR_ERR_ANALYZE_UNION_TYPE_PARAMETER` | a union member carries a type parameter; use a named enum in generic code (see §2.6) |

### 18.3 Runtime

#### Null, Arithmetic, and Containers

| Code | C name | Meaning |
|--|--|--|
| `E0413` | `XR_ERR_NULL_UNWRAP` | force-unwrapping null |
| `E0420` | `XR_ERR_DIV_BY_ZERO` | division by zero |
| `E0421` | `XR_ERR_MOD_BY_ZERO` | modulo by zero |
| `E0422` | `XR_ERR_OVERFLOW` | arithmetic overflow or out-of-range numeric conversion (including NaN / infinity to integer) |
| `E0430` | `XR_ERR_INDEX_OUT_OF_BOUNDS` | index out of bounds |
| `E0431` | `XR_ERR_KEY_NOT_FOUND` | missing Map key |
| `E0432` | `XR_ERR_ITERATOR_EXHAUSTED` | `next()` / `nth()` on an exhausted `Iterator<T>`, violating the two-step pull protocol; see §5.3.5 |
| `E0433` | `XR_ERR_STRING_SLICE_RANGE` | invalid half-open rune range in `string.slice`; message `string slice range is invalid` |
| `E0434` | `XR_ERR_MAP_LITERAL_DUPLICATE_KEY_RUNTIME` | Duplicate explicit Map literal keys during construction; message includes both source locations |

#### Match, Defer, and Assertions

| Code | C name | Meaning |
|--|--|--|
| `E0442` | `XR_ERR_MATCH_FAILURE` | runtime match failure |
| `E0444` | `XR_ERR_DEFER_ASYNC` | defer cleanup attempted to create a task or reach the scheduler; fails closed before any such side effect |
| `E0445` | `XR_ERR_ASSERTION_FAILED` | Assertion-failure panic |
| `E0446` | `XR_ERR_TRY_ASSERT_FAILED` | Panic of a `try!` that meets an error |

### 18.4 Modules and Coroutines

| Code | C name | Meaning |
|--|--|--|
| `E0501` | `XR_ERR_MOD_NOT_FOUND` | module not found |
| `E0502` | `XR_ERR_MOD_LOAD_FAILED` | module load failed |
| `E0503` | `XR_ERR_MOD_NO_EXPORT` | name is not exported |
| `E0504` | `XR_ERR_MOD_CIRCULAR` | circular module dependency |
| `E0505` | `XR_ERR_MOD_UNINITIALIZED` | runtime panic: in a library module, an earlier initializer reached a value of the same module before its initializer ran (§11.6); the message is `module value read before its initializer ran` |
| `E0701` | `XR_ERR_CORO_DEADLOCK` | coroutine deadlock |
| `E0704` | `XR_ERR_CORO_BLOCKING_EXHAUSTED` | blocking call thread limit exhausted |
| `E0705` | `XR_ERR_CORO_DISCARDED_ERROR` | a `go` statement discarded a task whose `E` is not `Never`, so its business error has no observer |
| `E0706` | `XR_ERR_CORO_DROPPED_SEND` | the result of a send is not used, so a message that was not sent would vanish silently |
| `E0707` | `XR_ERR_CORO_SELECT_CLOSED` | a send target of `select` has no `closed` arm |

### 18.5 Syntax Guidance

| Code | C name | Rejected form / meaning |
|--|--|--|
| `E0801` | `XR_ERR_SYN_RETURN_MULTI_REMOVED` | `return a, b` is invalid; return a tuple with `return (a, b)` |
| `E0802` | `XR_ERR_SYN_BINDING_CAPABILITY_REMOVED` | `owned` / `shared` binding syntax is invalid; use `var` or `const` — ownership and sharing are inferred from value capability and explicit copy/move boundaries |
| `E0804` | `XR_ERR_SYN_VOID_REMOVED` | `-> void` is invalid; use `-> ()` or omit the return type |

A runtime panic terminates the process at the fault. `throw <enum>` propagates a declared business error. See §8 and §16.
<!-- /xr-spec:en -->
