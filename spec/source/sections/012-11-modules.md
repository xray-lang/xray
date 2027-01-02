---
id: spec.11_modules
order: 012
---

<!-- xr-spec:cn -->
---

## 11. 模块系统 (Modules)

> 实现参考：`src/module/xmodule_resolver.c`、`src/module/xmodule_graph.c`、`src/frontend/parser/xparse_import.c`。

### 11.1 模块定义

- 每个 `.xr` 文件是一个模块。
- 模块名 = 文件名（去除 `.xr` 后缀）。
- 文件模块的规范身份由 resolver 归一化后的路径决定；源码中通常通过相对路径或包路径 import，不应依赖把目录分隔符展示成点号的推导规则。

### 11.2 项目结构

```
my_project/
├── xray.toml              # 项目清单（名字、版本、main）
├── src/
│   ├── main.xr            # 入口
│   ├── utils.xr
│   └── lib/
│       └── helper.xr
├── tests/
│   └── test_utils.xr
└── docs/
```

`xray.toml` 示例：

```toml
[package]
name = "acme/my_project"
version = "0.1.0"
main = "src/main.xr"
```

`[package]` 之前的顶层键 `overflow-checks` 可取 `"off"`、`"report"` 或 `"panic"`，决定这个项目的[溢出检查](#231-整数类型)。

**依赖其他包：未实现。** 编译器会读取 `[dependencies]`，但不使用其中的版本和 `path`；也没有命令下载、添加或发布包。目前只有 `xray.lock` 中写明的包可以导入（§11.3）。要使用另一个项目的代码，把它的一份副本放在本项目的根目录之下，按路径导入。

### 11.3 `import` 语法

`import` 声明**只能出现在模块顶层**。在函数体、方法体或其他嵌套块中使用 `import` 会在该关键字处报错。结构体、枚举和类的方法遵循同一规则。

<!-- xr-source:grammar 012-11-modules-grammar-01 -->
```ebnf
ImportStmt ::= 'import' ImportMembers 'from' ImportModule
            |  'import' ImportModule ('as' Identifier)?
ImportMembers ::= '{' ImportMember (',' ImportMember)* ','? '}'
ImportMember  ::= Identifier ('as' Identifier)?
ImportModule  ::= StringLiteral | Identifier ('/' Identifier)?
ModuleName    ::= Identifier
```
<!-- /xr-source -->

<!-- xr-source:example modules-import -->
```xray @id=modules-import @fragment
// 1. stdlib：裸标识符；没有 `as` 时别名等于模块名
import time
import datetime
import http as httpClient

// 2. 第三方包：引号 + owner/name 形式
import "alice/utils"
import "bob/http_client" as client

// 3. 文件路径或目录路径：字符串字面量，可显式 alias，也可从路径尾段推导（不含 .xr 扩展名）
import "./modules/mod_a" as a
import "../utils/string_utils" as utils

// 4. 命名 import：成员可重命名；`from` 后可接字符串路径或裸模块名
import { readFile, writeFile as write } from io
import { publicFn } from "./modules/mod_a"
```
<!-- /xr-source -->

**不支持**：
- JavaScript 默认导入 `import name from "module"`。使用 `import "module" as name`、`import module` 或 `import { name } from module`。
- 动态导入 `import("module")`。所有导入必须是静态声明。

**解析算法**：由 specifier 的**形状**决定，四种形状互不重叠，与是否带引号无关。
1. **具名模块**：不含分隔符的名字，如 `import time` → 标准库模块。
2. **路径**：`"./xxx"` 与 `"../xxx"` 相对当前文件解析（自动补 `.xr` 扩展名或 `index.xr` 目录入口）。
3. **标准库源码子模块**：`"std/path/posix"`由显式标准库源码根解析；路径各段为ASCII标识符，必须精确命中文件，不补index、不允许父路径或顶层模块别名。身份包含标准库namespace与逻辑路径；普通项目或包同名文件没有标准库权限。该入口不代表Checked包或native缓存发布已完成。
4. **第三方包**：`"owner/name"`（`std/` 为标准库保留前缀）由 `xray.toml` 旁边的 `xray.lock` 解析。其中的 `[package.owner/name]` 写明准确的版本和包归档的 SHA-256 校验和；包本身位于用户主目录的 `.xray` 之下。没有对应的条目，或校验和不符，是编译错误。目前没有命令生成这个文件。

引号只是书写非标识符文本的手段，本身不表示任何含义——路径和包需要它，模块名不需要。
解析不到的 import 是编译错误。

**Specifier 校验**（编译错误）：
- 禁止包含 `.xr` 扩展名：`import "./a.xr"` → 错误
- 禁止末尾斜杠：`import "./a/"` → 错误
- 禁止显式 `index`：`import "./a/index"` → 错误
- 禁止绝对路径：`import "/etc/foo"` → 错误

### 11.4 `export` 与可见性

`export class` 允许别的文件使用该类。要让别的文件继承，还要写 `export open class`（§5.3）。重导出不改变继承范围。

`export` 可见性**只能出现在模块顶层声明上**。在方法体或其他嵌套块中使用 `export` 会在该关键字处报错。跨模块重导出仍是独立声明。

<!-- xr-source:grammar 012-11-modules-grammar-02 -->
```ebnf
Declaration ::= Attribute* Visibility? Modifier* DeclarationBody
Visibility ::= 'export'
ReexportDecl ::= 'export' '{' ExportSpec (',' ExportSpec)* '}' 'from' StringLiteral
              | 'export' '*' 'from' StringLiteral
ExportSpec ::= Identifier ('as' Identifier)?
```
<!-- /xr-source -->

<!-- xr-source:example modules-export -->
```xray @id=modules-export @fragment
// 1. 声明自身携带 export 可见性
export fn helper() { return }
export class MyClass {
    value: i64
    init() { this.value = 1 }
}
export const VERSION = "1.0"

// 2. 重导出（带可选重命名）
export { getUser, getUserAge as getAge } from "./user"

// 3. 通配重导出（把另一个模块的全部 export 转出）
export * from "./product"
```
<!-- /xr-source -->

**限制**：
- 未标 `export` 的声明仅模块内可见（**私有**）。
- 同模块事后 `export { LocalName }` 已删除；在声明处写 `export`。
- `export var` 不被支持。可变绑定不能跨模块共享，使用 `export const` 代替。
- 模块的内部状态在不同模块中互不冲突，即使同名。
- 重导出与通配重导出常用于 `index.xr` 聚合子模块的公开 API。

### 11.5 命名约定

- 模块名 `snake_case`：`http_client.xr` / `string_utils.xr`。
- 公开符号 `camelCase` 或 `PascalCase`（类/接口）。
- 内部符号约定前缀 `_`：`_internal_helper`。

### 11.6 编译期模块图与循环依赖

xray 在编译期构建完整的**模块依赖图**（DAG）：

1. 从入口文件开始，递归解析所有 `import` 声明，构建依赖图。
2. 对依赖图进行拓扑排序，确定模块初始化顺序。
3. 如果检测到**循环依赖**（SCC 大小 > 1 或自环），产生编译错误。
4. 按拓扑序从叶子模块（无依赖）到入口模块依次初始化。被导入的模块只执行其模块状态的初始化表达式，不含其他可执行的顶层语句（§5.2.8）；入口文件最后执行其全部顶层语句。
5. 模块图只排定模块之间的顺序。同一模块内，初始化表达式按声明顺序执行。入口文件里先用后赋值在编译期报 `E0372`（§5.2.8）；库模块中较早的初始化表达式可以经函数调用读到本模块尚未初始化的值。这样的读取是程序缺陷，在读取处以 `E0505` panic（§8.2.1），不返回零值或旧值。

选择性导入（`import { foo } from "./m"`）在编译期解析为固定的模块索引和导出槽位，运行时为 O(1) 索引访问，不涉及字符串查找。

### 11.7 native 模块

没有用 C 编写的模块，也没有从 C 注册模块的接口。标准库的全部模块，包括 `time`、`http` 和 `os`，都用 Xray 编写。需要操作系统或运行时的地方，它们声明没有函数体的函数，用 `@native` 写明运行时中对应的实现。只有标准库可以写 `@native`；程序通过 `extern "C"` 块调用 C 函数（§5.2.9）。

这些模块和其他模块一样导入和使用：

<!-- xr-source:example modules-use -->
```xray @id=modules-use @check
import time
var t = time.now()
time.sleep(100)
```
<!-- /xr-source -->


### 11.8 完整可运行示例

从标准库按需导入与命名空间导入：

<!-- xr-source:example 012-11-modules-example-004 -->
```xray @run
import { sha256 } from crypto
import math

fn main() {
    print(math.sqrt(144.0))   // 输出：12.0
    print(sha256("xray"))     // SHA-256 摘要
}

main()
```
```output
12.0
1a46e6a68c37e8f969bab5d6fe6ce7b4deda2a17d80e1a7142e9c005b108f608
```
<!-- /xr-source -->
<!-- /xr-spec:cn -->

<!-- xr-spec:en -->
---

## 11. Modules

> Implementation reference: `src/module/xmodule_resolver.c`, `src/module/xmodule_graph.c`, `src/frontend/parser/xparse_import.c`.

### 11.1 Module Definition

- Each `.xr` file is one module.
- Module name = file name (with the `.xr` suffix removed).
- A file module's canonical identity comes from its resolver-normalized path. Source normally imports it through a relative or package path; code should not depend on a display-only dotted-directory derivation.

### 11.2 Project Layout

```
my_project/
├── xray.toml              # project manifest (name, version, main)
├── src/
│   ├── main.xr            # entry
│   ├── utils.xr
│   └── lib/
│       └── helper.xr
├── tests/
│   └── test_utils.xr
└── docs/
```

`xray.toml` example:

```toml
[package]
name = "acme/my_project"
version = "0.1.0"
main = "src/main.xr"
```

The top-level key `overflow-checks`, written before `[package]`, is `"off"`, `"report"` or `"panic"` and selects the project's [overflow checks](#231-integer-types).

**Dependencies on other packages: unimplemented.** The compiler reads `[dependencies]` but uses neither the versions nor a `path` in it, and no command downloads, adds, or publishes a package. At present only a package that `xray.lock` states can be imported (§11.3). To use the code of another project, keep a copy of it below the root of this project and import it by its path.

### 11.3 `import` Syntax

`import` declarations **must appear at the module top level**. An `import` in a function body, method body or any other nested block is a compile error at the keyword. The same rule applies to struct, enum and class methods.

<!-- xr-source:grammar 012-11-modules-grammar-01 -->
```ebnf
ImportStmt ::= 'import' ImportMembers 'from' ImportModule
            |  'import' ImportModule ('as' Identifier)?
ImportMembers ::= '{' ImportMember (',' ImportMember)* ','? '}'
ImportMember  ::= Identifier ('as' Identifier)?
ImportModule  ::= StringLiteral | Identifier ('/' Identifier)?
ModuleName    ::= Identifier
```
<!-- /xr-source -->

<!-- xr-source:example modules-import -->
```xray @id=modules-import @fragment
// 1. stdlib: bare identifier; without `as`, the alias equals the module name
import time
import datetime
import http as httpClient

// 2. third-party packages: quoted owner/name form
import "alice/utils"
import "bob/http_client" as client

// 3. path: string literal, optional explicit alias, otherwise inferred from the trailing path segment (no .xr extension)
import "./modules/mod_a" as a
import "../utils/string_utils" as utils

// 4. named imports: members may be renamed; the `from` operand may be a quoted path or a bare module name
import { readFile, writeFile as write } from io
import { publicFn } from "./modules/mod_a"
```
<!-- /xr-source -->

**Not supported**:
- JavaScript-style default import (`import name from "module"`). Use `import "module" as name`, `import module`, or `import { name } from module`.
- Dynamic import (`import("module")`). All imports must be static declarations.

**Resolution algorithm**: the specifier's **shape** decides, and the four shapes do not overlap. Quoting plays no part in it.
1. **Named module**: a name with no separator, such as `import time` → a module of the standard library.
2. **Path**: `"./xxx"` and `"../xxx"` are resolved relative to the current file (auto-appends `.xr` extension or `index.xr` directory entry).
3. **Standard-library source submodule**: `"std/path/posix"` resolves under an explicit stdlib source root. ASCII identifier segments name one exact file without index fallback, parent traversal or top-level aliases. Identity includes the stdlib namespace and logical path; matching local/package names confer no privilege. Checked/native publication requires separate qualification.
4. **Third-party package**: `"owner/name"` (`std/` is reserved for standard-library submodules) is resolved through `xray.lock` next to `xray.toml`. Its `[package.owner/name]` entry states the exact version and the SHA-256 checksum of the package's archive; the package itself lies below `.xray` in the home folder. A missing entry or a different checksum is a compile error. No command writes this file yet.

Quoting is only how text that is not an identifier gets written, which is why a path and a package need it and a module name does not. An import that resolves to nothing is a compile error.

**Specifier validation** (compile errors):
- Including `.xr` extension: `import "./a.xr"` → error
- Trailing slash: `import "./a/"` → error
- Explicit `index`: `import "./a/index"` → error
- Absolute paths: `import "/etc/foo"` → error

### 11.4 `export` and Visibility

`export class` permits use from other files. To allow subclasses there, write `export open class` (§5.3). Re-exporting preserves the original inheritance scope.

`export` visibility **must appear on a module-level declaration**. An `export` in a method body or any other nested block is a compile error at the keyword. Cross-module re-exports remain declarations of their own.

<!-- xr-source:grammar 012-11-modules-grammar-02 -->
```ebnf
Declaration ::= Attribute* Visibility? Modifier* DeclarationBody
Visibility ::= 'export'
ReexportDecl ::= 'export' '{' ExportSpec (',' ExportSpec)* '}' 'from' StringLiteral
              | 'export' '*' 'from' StringLiteral
ExportSpec ::= Identifier ('as' Identifier)?
```
<!-- /xr-source -->

<!-- xr-source:example modules-export -->
```xray @id=modules-export @fragment
// 1. visibility belongs to the declaration
export fn helper() { return }
export class MyClass {
    value: i64
    init() { this.value = 1 }
}
export const VERSION = "1.0"

// 2. re-export (with optional renaming)
export { getUser, getUserAge as getAge } from "./user"

// 3. wildcard re-export (forward all exports of another module)
export * from "./product"
```
<!-- /xr-source -->

**Restrictions**:
- Declarations not marked `export` are **private** to the module.
- Post-hoc local `export { LocalName }` is removed; put `export` on the declaration.
- `export var` is not supported. Mutable bindings cannot be shared across modules; use `export const` instead.
- Internal state does not collide across modules even with the same name.
- Re-exports and wildcard re-exports are commonly used in `index.xr` to aggregate public APIs of submodules.

### 11.5 Naming Conventions

- Module names: `snake_case` (`http_client.xr` / `string_utils.xr`).
- Public symbols: `camelCase` or `PascalCase` (for classes / interfaces).
- Internal symbols: prefix with `_` (`_internal_helper`).

### 11.6 Compile-Time Module Graph and Circular Dependencies

Xray builds a complete **module dependency graph** (DAG) at compile time:

1. Starting from the entry file, all `import` declarations are recursively resolved to build the dependency graph.
2. The graph is topologically sorted to determine module initialization order.
3. If a **circular dependency** is detected (SCC size > 1 or self-loop), compilation fails with `E0504` and reports a concrete cycle path such as `a.xr -> b.xr -> a.xr`.
4. Modules are initialized in topological order, from leaf modules (no dependencies) to the entry module. An imported module runs only its module-state initializers and contains no other executable top-level statements (§5.2.8); the entry file runs all of its top-level statements last.
5. The module graph orders modules only. Within one module, initializers run in declaration order. In the entry file, a use before the value is refused with `E0372` when it is compiled (§5.2.8). In a library module, an earlier initializer can reach a value of the same module that is not yet initialized through a function call. Such a read is a program defect: it panics with `E0505` at the read (§8.2.1) and never yields a zero or stale value.

Selective imports (`import { foo } from "./m"`) are resolved at compile time to fixed module indices and export slots, resulting in O(1) indexed access at runtime with no string lookup.

Xray does not use partial module initialization or cache-based cycle breaking. A module that is still loading is not observable through `import`; mutual dependencies must be refactored into a DAG.

### 11.7 Native Modules

There are no modules written in C, and no interface for registering a module from C. All modules of the standard library, including `time`, `http`, and `os`, are written in Xray. Where they need the operating system or the runtime, they declare a function without a body, and `@native` names its implementation in the runtime. Only the standard library may write `@native`; a program calls C functions through an `extern "C"` block (§5.2.9).

These modules are imported and used like any other:

<!-- xr-source:example modules-use -->
```xray @id=modules-use @check
import time
var t = time.now()
time.sleep(100)
```
<!-- /xr-source -->


### 11.8 Worked Examples

Selective import and namespace import from the standard library:

<!-- xr-source:example 012-11-modules-example-004 -->
```xray @run
import { sha256 } from crypto
import math

fn main() {
    print(math.sqrt(144.0))   // prints 12.0
    print(sha256("xray"))     // SHA-256 digest
}

main()
```
```output
12.0
1a46e6a68c37e8f969bab5d6fe6ce7b4deda2a17d80e1a7142e9c005b108f608
```
<!-- /xr-source -->
<!-- /xr-spec:en -->
