# Xray Language Reference

> Version: `xray` v0.10.0.
> Status: accepted language definitions are owned by `spec/source`; Chinese clauses are normative and English is their translation. Implementation support requires separate evidence; code does not override the specification.
> Chinese version: [`LANGUAGE_SPEC_CN.md`](LANGUAGE_SPEC_CN.md).

## Table of Contents

- [0. Preface](#0-preface)
- [1. Lexical Structure](#1-lexical-structure)
- [2. Type System](#2-type-system)
- [3. Expressions](#3-expressions)
- [4. Statements](#4-statements)
- [5. Declarations](#5-declarations)
- [6. Patterns](#6-patterns)
- [7. Scoping and Name Resolution](#7-scoping-and-name-resolution)
- [8. Error Handling](#8-error-handling)
- [9. Generics](#9-generics)
- [10. Concurrency and Coroutines](#10-concurrency-and-coroutines)
- [11. Modules](#11-modules)
- [12. Testing](#12-testing)
- [13. Built-in Functions](#13-built-in-functions)
- [14. Built-in Type Methods](#14-built-in-type-methods)
- [15. Standard Library](#15-standard-library)
- [16. Runtime Model](#16-runtime-model)
- [17. Compilation Pipeline](#17-compilation-pipeline)
- [18. Error Codes](#18-error-codes)
- [Appendix A. EBNF](#appendix-a-ebnf)
- [Appendix B. Keyword Index](#appendix-b-keyword-index)
- [Appendix C. Operator Index](#appendix-c-operator-index)
- [Appendix D. Standard Library Module Index](#appendix-d-standard-library-module-index)
- [Appendix E. Differences from Other Languages](#appendix-e-differences-from-other-languages)
- [Appendix F. Glossary](#appendix-f-glossary)

---

## 0. Preface

### 0.1 About This Specification

This document is the **reference manual** for the Xray programming language. It describes the lexical structure, syntax, type system, semantics, concurrency model, runtime, and standard-library surface. Its goals are:

1. Allow a human reader to write valid Xray code with predictable behavior.
2. Serve as a **structured source of truth** for compilers, analyzers, IDEs, AI assistants, documentation generators, and other tooling.
3. Distinguish accepted targets from measured support: disagreements must be classified as specification defects, implementation defects, or recorded implementation gaps.

**This manual is not a tutorial.** For introductory material, see the Xray website and the `demos/` directory.

### 0.2 Versioning

The version of this manual is kept in strict lock-step with the main `xray` repository (the `project(Xray VERSION x.y.z)` line in `CMakeLists.txt`). Major breaking changes are noted in-section as "since vX.Y.Z".

Xray is currently in the `v0.x` series. **No backward compatibility is promised.** Each release of the spec may introduce breaking changes.

### 0.3 Language Design Philosophy

Xray is a **lightweight statically typed scripting language with native concurrency support**. Design goals:

| Dimension | Choice |
|--|--|
| **Types** | Static typing + type inference; declarations rarely require explicit type annotations, but the type system is fully visible at compile time |
| **Concurrency** | Built-in uncoloured coroutines (go / await / Channel / scope / select) that need no async annotation on ordinary functions and may run in parallel on several threads; concurrency safety is enforced at compile time by the "explicit sharing" rules |
| **Execution** | `xray run` executes in a bytecode VM and `xray build` makes a native executable; there is currently no JIT, and differential tests guard that both paths mean the same |
| **Error handling** | Value-return error channel (throw / try / catch + enum errors) + fatal panic + nullable types (T?) + `defer`-based resource management |
| **Metaprogramming** | Attributes (`@test` / `@deprecated` / `@derive`) + compile-time metadata + monomorphized generics |
| **Interop** | The C ABI is built in: an `extern "C"` block declares and calls C functions (§5.2.9) |

Design influences: TypeScript (type inference + nullable), Go (structured concurrency + Channel), Rust (a lightweight take on ownership/`move`), Swift (protocols + optional chaining). **Xray is not a clone of any of them.**

### 0.4 Reading Conventions

#### 0.4.1 Grammar Notation

This document uses a lightweight EBNF-style notation:

| Symbol | Meaning |
|--|--|
| `Term` | non-terminal (capitalised) |
| `'literal'` | literal token |
| `A B` | sequence |
| `A \| B` | choice |
| `A?` | optional |
| `A*` | zero or more |
| `A+` | one or more |
| `(A)` | grouping |

The complete EBNF is in [Appendix A](#appendix-a-ebnf).

#### 0.4.2 Source-Code References

This document references the main `xray` repository extensively as its source of truth. Citation format:

```
path:lineno
```

Examples: `src/frontend/lexer/xkeywords.def`, `src/frontend/parser/xast_types.h:42-58`.

#### 0.4.3 Status Markers

| Marker | Meaning |
|--|--|
| **Stable** | default state; behavior will not change without notice |
| **Experimental** | implementation exists but may change |
| **Reserved** | keyword/syntax recognized but currently disabled |
| **Unimplemented** | described in the spec but not yet supported in code; must be marked explicitly |

#### 0.4.4 Error-Code References

Error codes use the `E0xxx` format (e.g., `E0352`); the full list is in [Chapter 18](#18-error-codes). Their definitions are in `src/shared/xerror_codes.h`.

---

## 1. Lexical Structure

> Implementation reference: `src/frontend/lexer/xlex.h` (token enum), `src/frontend/lexer/xkeywords.def` (general keyword declarations), `src/shared/xr_exact_scalar_registry.def` (exact scalar keyword declarations), and `src/frontend/lexer/xlex.c` (scanner implementation).

### 1.1 Character Encoding

Xray source files **must** be valid UTF-8. Before producing the first token, the scanner strictly validates the entire input. Strings, comments, and identifiers may all contain non-ASCII characters (see §1.4 for identifier rules).

A UTF-8 BOM (`EF BB BF`) is optional; the scanner skips a leading BOM.

### 1.2 Line Endings and Whitespace

Line numbers advance on `\n`. Windows `\r\n` works because `\r` is skipped as horizontal whitespace. A standalone `\r` is also skipped, but it does **not** advance the line counter or end a statement, and therefore should not be used as a source line break.

**Whitespace**: space (`U+0020`), horizontal tab (`U+0009`), and line terminators. Whitespace separates tokens and carries no semantics.

**The one whitespace-sensitive rule**: whether `<` opens a generic argument list depends on whether whitespace **precedes** it. `f<T>(x)` is a call with explicit type arguments; `f < T` is a comparison. Splitting consecutive `>` does **not** depend on whitespace: `Array<Array<i64>>` and `Array<Array<i64> >` are exactly equivalent, decided by grammatical position rather than spacing.

#### 1.2.1 Statement Boundaries

Xray does not require a trailing `;`: **a line ending terminates a statement**. When a line ending is reached while an expression is still open, the compiler decides whether the next line continues it or starts a new statement.

A line ending **terminates** the current expression if and only if all of the following hold:

1. The last consumed token can **end** an expression (identifier, literal, `)`, `]`, `}`, postfix `!`, `++`, `--`, `?`, a scalar type name); and
2. The first token of the new line can **begin** an expression; and
3. The parser is not inside `(` or `[` — no statement can begin inside a bracket group, so line endings are transparent there.

Conditions 1 and 2 are only ever both true for tokens that carry **both a prefix and an infix role**: `!` (logical not / force unwrap), `-` (negate / subtract), `++`, `--`, `(`, `[`. Hence:

<!-- xr-source:example 002-1-lexical-structure-example-001 -->
```xray @error=E0208
const a = true
const b = false
var x = a
!b            // error: another statement, which has no effect; NOT var x = a!
```
<!-- /xr-source -->

When a line begins with a token that has **no prefix role** (`.`, `?`, `:`, `&&`, `||`, `+`, `*`, `/`, `as`, `is`, …) there is no ambiguity and continuation works as usual:

<!-- xr-source:example 002-1-lexical-structure-example-002 -->
```xray @check
fn check(n: i64) -> bool { return n > 0 }

var ok = check(1)
    && check(2)      // continuation

var total = 10 +
            20       // operator parked at end of line; continuation

var quotient = total
    / 2              // division has only an infix role; continuation
```
<!-- /xr-source -->

To continue a line with `-`, move the operator to the end of the previous line or wrap the whole expression in `( )`:

<!-- xr-source:example 002-1-lexical-structure-example-003 -->
```xray @check
var total = 10
var used = 3
var d = (total
    - used)          // line endings are transparent inside a bracket group
```
<!-- /xr-source -->

> The value of an expression statement is discarded, so **an expression statement with no effect is an error** (`E0208`). This pairs with the boundary rule above: a continuation line that was correctly split off does not become a silent no-op — it is reported immediately, with the rewrite suggested. The planned interactive prompt (REPL, §12.6) is exempt, since it prints the value of a trailing bare expression and that value is therefore observed.

### 1.3 Comments

Xray supports two kinds of comments: line comments do not nest; block comments nest:

<!-- xr-source:example 002-1-lexical-structure-example-004 -->
```xray @check
// line comment, from // to end-of-line
/* block comment,
   may span lines;
   supports /* nested */ layers to any reasonable depth */
```
<!-- /xr-source -->

Comments may appear wherever whitespace is allowed. Formatters and language servers may read comment trivia; trivia does not participate in parsing.

Doc comments (no syntactic difference from ordinary comments): conventionally `///` or `/** */` for tooling. The compiler does not currently enforce this convention.

### 1.4 Identifiers

<!-- xr-source:grammar 002-1-lexical-structure-grammar-01 -->
```ebnf
Identifier ::= IdStart IdContinue*
IdStart    ::= 'a'..'z' | 'A'..'Z' | '_' | NonAsciiUtf8Byte
IdContinue ::= IdStart | '0'..'9'
// The source is first validated as UTF-8. The lexer accepts every non-ASCII UTF-8 byte in identifiers; it does not currently apply XID/NFC normalization.
```
<!-- /xr-source -->

The input is first strictly validated as UTF-8. An identifier may use the letters of any script, so `中文` and `café` are valid identifiers. The scanner applies no Unicode XID classification and no NFC normalization; visually equivalent but differently encoded names remain distinct.

The following characters can stand only in a string, a rune literal or a comment. They are easily taken for the punctuation of the language, or cannot be seen at all, so anywhere else they are an error. The error gives the ASCII text to write when there is exactly one:

| Range | Content |
|---|---|
| U+FF01–U+FF64, U+FFE0–U+FFEE | full-width ASCII (`，`, `（`, `；`, `＋`, also full-width digits and letters), half-width CJK punctuation, full-width currency and other signs |
| U+3000–U+3004, U+3008–U+3020 | CJK punctuation: `、`, `。`, `《》`, `【】`, the ideographic space and others; `々`, `〆` and `〇` are letters and stay allowed |
| U+2000–U+206F | curly quotation marks, dashes, the ellipsis, spaces of other widths, zero-width characters, marks of writing direction |
| U+2190–U+22FF, U+00D7, U+00F7 | arrows and mathematical signs such as `→`, `≤`, `≠`, `×`, `÷` |
| U+FE10–U+FE19, U+FE30–U+FE6F | vertical and small forms of CJK punctuation |
| U+0080–U+00A0, U+00AD, U+FEFF, U+FFF9–U+FFFD | control characters, the no-break space, the soft hyphen, a byte order mark that does not start the file, the replacement character |

**Reservation rule**: identifiers cannot collide with reserved keywords (see §1.5); they **may** collide with **context-sensitive keywords** (such as `from`, `to`, `ref`, `move`, `isolated`, `after`).

The character `_` is a **dedicated wildcard token**, not an ordinary identifier:

- In `match` patterns it represents a **wildcard** (see §6.7).
- In `for-in`, it can ignore the key or the value: `for (_, v in m) { ... }`.
- In destructuring binding it can ignore positions: `var (a, _) = (1, 2)`.
- It **cannot** appear as `var _ = expr`, as a function-parameter name, or as a referenced variable; the compiler reports "expected variable name".
- Multi-underscore names (such as `__tmp`) are ordinary identifiers.

### 1.5 Keywords

<!-- xr-source:keywords count -->
The current lexer reserves **62 keywords**. Appendix B is generated from the lexical declarations; a target classification change does not imply implementation.
<!-- /xr-source -->

#### 1.5.1 Declarations and Control Flow

<!-- xr-source:keywords group-1 -->
| Keyword | Purpose |
|--|--|
| `break` | loop control |
| `comptime` | expression prefix that forces compile-time evaluation |
| `const` | immutable field/binding modifier |
| `continue` | loop control |
| `else` | conditional branches |
| `fn` | function declaration |
| `for` | loops (C-style + for-in) |
| `if` | conditional branches |
| `in` | loops (C-style + for-in) |
| `match` | pattern matching |
| `return` | function return |
| `var` | mutable variable declaration |
| `while` | loop |
| `yield` | generator value-yield statement |
<!-- /xr-source -->


#### 1.5.2 Object Orientation and Types

<!-- xr-source:keywords group-2 -->
| Keyword | Purpose |
|--|--|
| `as` | runtime type check / cast |
| `class` | class / struct declaration |
| `enum` | enum declaration |
| `extends` | class inheritance |
| `implements` | interface declaration / implementation |
| `interface` | interface declaration / implementation |
| `is` | runtime type check / cast |
| `new` | reserved; construct objects with `T(...)` (see §3.14) |
| `operator` | declare `==` or `<` in a type |
| `packed` | FFI layout declarations |
| `private` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `protected` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `static` | class/member modifiers; public visibility is the default and has no `public` keyword |
| `struct` | class / struct declaration |
| `super` | self / parent reference |
| `this` | self / parent reference |
| `type` | type alias |
| `union` | FFI layout declarations |
| `where` | Type and generic rules |
<!-- /xr-source -->


`abstract` and `override` are not keywords and may be used as identifiers in ordinary expression positions. `override` is a contextual modifier on class instance methods and is required for actual overrides. Interfaces express abstract contracts.

#### 1.5.3 Error Handling

<!-- xr-source:keywords group-3 -->
| Keyword | Purpose |
|--|--|
| `catch` | Error handling |
| `defer` | Error handling |
| `throw` | Error handling |
| `try` | Error handling |
<!-- /xr-source -->


`throws` is contextual in signatures (§1.5.8), not globally reserved.

#### 1.5.4 Module System

<!-- xr-source:keywords group-4 -->
| Keyword | Purpose |
|--|--|
| `export` | Module imports and exports |
| `import` | Module imports and exports |
<!-- /xr-source -->


#### 1.5.5 Coroutines and Concurrency

<!-- xr-source:keywords group-5 -->
| Keyword | Purpose |
|--|--|
| `await` | Concurrency and low-level operations |
| `go` | Concurrency and low-level operations |
| `scope` | Concurrency and low-level operations |
| `select` | Concurrency and low-level operations |
| `unsafe` | Concurrency and low-level operations |
<!-- /xr-source -->


`parallel` is an explicitly imported standard-library module name, not a lexical keyword.

#### 1.5.6 Type Names (reserved)

<!-- xr-source:keywords group-6 -->
| Keyword | Purpose |
|--|--|
| `bool` | Built-in scalar type |
| `f32` | Built-in scalar type |
| `f64` | Built-in scalar type |
| `i16` | Built-in scalar type |
| `i32` | Built-in scalar type |
| `i64` | Built-in scalar type |
| `i8` | Built-in scalar type |
| `isize` | Built-in scalar type |
| `rune` | Built-in scalar type |
| `string` | Built-in scalar type |
| `u16` | Built-in scalar type |
| `u32` | Built-in scalar type |
| `u64` | Built-in scalar type |
| `u8` | Built-in scalar type |
| `usize` | Built-in scalar type |
<!-- /xr-source -->


`Never` is a predefined uninhabited bottom-type name, not a lexical keyword; it can appear in `throws(Never)` (§2.2.2).

Writing `unknown` in a type annotation is rejected by the parser; it is not a lexical keyword, and remains usable as an ordinary identifier in expression position.

> **Note**: the following names are **not** lexer keywords; `stdlib/prelude/builtin_symbols.def` introduces them automatically:
> `Array` · `Atomic` · `JSON` · `Map` · `OsBarrier` · `OsCondvar` · `OsMutex` · `OsOnce` · `OsRwLock` · `TestFailure` · `Path` · `Range` · `Receiver` · `Sender` · `Set` · `Slice` · `Thread`.
> `Channel` is the prelude constructor for an endpoint pair.
> `Array<u8>` is an `Array` specialization, not a separate name. Module-owned types such as `DateTime` and `Logger` require explicit imports from their modules.
> These names **cannot be redeclared**: `class Array {}`, `enum TaskResult {}` and `interface Stringable {}` are all compile errors.
> The reserved set is every entry in that registry -- types, enums and constraint interfaces -- not only the prelude types listed above.
> The standard library's own declarations of them are the **definitions** of those names and are exempt.

#### 1.5.7 Literal Keywords

<!-- xr-source:keywords group-7 -->
| Keyword | Purpose |
|--|--|
| `false` | Literal |
| `null` | Literal |
| `true` | Literal |
<!-- /xr-source -->


#### 1.5.8 Context-sensitive Keywords

<!-- xr-source:keywords contextual -->
| Keyword | Purpose |
|--|--|
| `init` | class/struct initializer member declaration; ordinary identifier elsewhere |
| `from` | `select` receive arm (`x from ch`); also in named import / re-export (`import { x } from "module"`) |
| `to` | `select` send arm (`value to ch`) |
| `ref` | parameter mode and call-site authorization (`fn f(p: ref T)` / `f(ref p)`) |
| `move` | ownership transfer (`move x`) |
| `isolated` | `scope(isolated)` option (§10.7) |
| `after` | `select` timeout arm (`after 1000 => ...`) |
| `panic` | Reserved word. Runtime panics cannot be caught (§8.2) |
| `throws` | after the parameter list of a function, method, initializer, fn lambda, or function type; declares its error type |
| `escaping` | Before `fn` or `suspend fn` in a parameter type, allowing the function value to outlive the invocation |
| `copy` | Explicit copy expression on a place (§2.14) |
| `main` | Prefix of a function declaration or type that runs only on the main thread (§5.2.11), the `go(main)` option (§10.2), and `@entry(main)` in the entry file |
| `open` | Permits inheritance from other files in `export open class` (§5.3). An ordinary name elsewhere |
| `override` | Explicit override marker on an instance method |
| `pinned` | Prefix of a function declaration or type that needs the thread to stay the same (§5.2.11), and the `go(pinned)` option (§10.2) |
| `suspend` | Prefix of a function type, an interface method or an overridable method whose calls can suspend (§2.8, §5.2.11); also the argument of `@strict(suspend)` |
| `provide` | `provide (k: v) { ... }` at the start of a statement provides `ContextKey` values (§10.13) |
<!-- /xr-source -->

These are not in the lexer keyword table; the parser recognizes them by position. They **may** be used as ordinary identifiers:


### 1.6 Literals

#### 1.6.1 Integer Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-02 -->
```ebnf
IntLiteral   ::= DecimalInt | HexInt | BinInt | OctInt
DecimalInt   ::= DecimalDigit ('_'? DecimalDigit)*
HexInt       ::= '0x' HexDigit ('_'? HexDigit)*
OctInt       ::= '0o' ('0'..'7') ('_'? ('0'..'7'))*
BinInt       ::= '0b' ('0' | '1') ('_'? ('0' | '1'))*
```
<!-- /xr-source -->

- Digit separators `_` exist purely for readability and may appear anywhere between digits.
- An integer literal without a unique numeric context defaults to `i64`.
- Range: the default `i64` context covers `[-(2^63), 2^63 - 1]`; overflow is detected at compile time.
- When an integer literal appears directly in a unique numeric context (variable initialization, assignment, argument, return value, collection element, or another already-typed numeric operand), it acquires the target type directly instead of first becoming `i64` and then being converted. An integer target must represent the value; a floating target must represent it exactly. Otherwise compilation fails and an explicit `as` is required to express truncation, sign change, or rounding intent.

<!-- xr-source:example 002-1-lexical-structure-example-005 -->
```xray @check
var decimal = 42
var hex = 0xFF
var binary = 0b1010
var octal = 0o77
var million = 1_000_000      // one million
```
<!-- /xr-source -->

#### 1.6.2 Floating-Point Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-03 -->
```ebnf
FloatLiteral ::= DecimalInt '.' DecimalInt? Exponent?
              |  DecimalInt Exponent
              |  '.' DecimalInt Exponent?
Exponent     ::= ('e' | 'E') ('+' | '-')? DecimalDigit+
```
<!-- /xr-source -->

Without a unique floating context the literal type is `f64` (IEEE-754 double precision); a unique `f32`/`f64` context directly selects rounding precision. Complete spelling and rounding follow §17.25. The lexical target includes leading/trailing-dot forms; the current XIR source subset does not yet admit them, and converter support does not qualify the full lexical grammar.

<!-- xr-source:example 002-1-lexical-structure-example-006 -->
```xray @check
var ratio = 3.14
var large = 1.0e10
var small = 2.5E-3
```
<!-- /xr-source -->

<!-- xr-source:example 002-1-lexical-structure-example-006-leading-dot -->
```xray @pending
var half = .5             // equivalent to 0.5
```
<!-- /xr-source -->

#### 1.6.3 Duration Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-04 -->
```ebnf
DurationLiteral ::= DecimalInt ('.' DecimalInt)? DurationUnit
DurationUnit    ::= 'ns' | 'us' | 'ms' | 's' | 'min' | 'h'
```
<!-- /xr-source -->

A decimal number and its immediately following unit form one token. The units denote nanoseconds, microseconds, milliseconds, seconds, minutes and hours, respectively. Underscores may occur only between digits. A fractional part is allowed, as in `1.50s` and `0.00000000005min`. Exponents and other bases are invalid. Combine units with an explicit operator, as in `1h + 30min`.

The type is always `Duration` (§15.6). The result must be an exact whole number of nanoseconds in the signed range from `-9223372036854775808ns` to `9223372036854775807ns`. Overflow or a need for rounding causes a compile error. Constants and parameter defaults accept duration literals. Patterns exclude them.

#### 1.6.4 Boolean and Null Literals

<!-- xr-source:example 002-1-lexical-structure-example-008 -->
```xray @check
var yes = true
var no = false
var nothing: string? = null
```
<!-- /xr-source -->

- `true` / `false`: type `bool`.
- `null`: type `null` (semantically the zero value of every nullable type `T?`).

#### 1.6.5 String Literals

Xray quoted literals use double quotes only; single quotes are reserved for `rune`, and backtick strings do not exist. The literal prefix, escape mode, and delimiter form are orthogonal dimensions; the unified rules follow below.

##### Inline escaped strings (Q = 1)

<!-- xr-source:grammar 002-1-lexical-structure-grammar-05 -->
```ebnf
InlineEscapedString ::= '"' StrChar* '"'
StrChar ::= any character that is not a double quote, backslash, or newline
          | EscapeSeq
          | Interpolation
EscapeSeq ::= '\' ('"' | "'" | '\\' | 'n' | 't' | 'r' | '0'
                  | 'x' HexDigit{2}
                  | 'u' HexDigit{4}
                  | 'u{' HexDigit{1,6} '}')
Interpolation ::= '${' Expression '}'
```
<!-- /xr-source -->

- An inline literal cannot cross a physical line; use an escape or block form for line breaks.
- Literals containing interpolation produce `TK_TEMPLATE_STRING` internally; literals without interpolation produce `TK_LITERAL_STRING`.
- `${...}` is scanned in expression mode: braces are matched by depth, and nested strings / raw strings / rune literals are skipped as a unit, so same-quote nesting is legal, for example `"${m["k"]}"` and `"${"a}b"}"`.

<!-- xr-source:example 002-1-lexical-structure-example-009 -->
```xray @check
var name = "Ada"
var plain = "hello"
var greeting = "Hello, ${name}! ${1 + 2}"
var escaped = "tab\there\nnewline"
var chinese = "\u4F60\u597D"        // "你好"
var emoji = "\u{1F600}"
```
<!-- /xr-source -->

Interpolation expressions may themselves contain nested interpolation; `}` characters inside nested strings do not close the outer `${...}`.

##### Inline raw strings (`r` prefix, Q = 1)

<!-- xr-source:grammar 002-1-lexical-structure-grammar-06 -->
```ebnf
InlineRawString ::= 'r' '"' RawChar* '"'
RawChar ::= any character except double quote (including `\`, which is not processed)
```
<!-- /xr-source -->

- **No** escape processing (`\n`, `\t`, etc. are kept as-is).
- `${...}` interpolation is still supported.
- The identifier `r` standing alone is still a regular identifier (`TK_NAME`); it is recognized as a raw-string prefix only when immediately followed by a double quote.
- Raw strings use `r"..."`; single-quoted strings continue to use the ordinary escape rules.

<!-- xr-source:example 002-1-lexical-structure-example-010 -->
```xray @check
var USER = "ada"
var file = r"C:\path\to\file"       // literal contains three backslashes
var home = r"C:\Users\${USER}"      // backslash is not escaped, but ${USER} still interpolates
```
<!-- /xr-source -->

##### Unified prefixes and variable quote delimiters

<!-- xr-source:grammar 002-1-lexical-structure-grammar-07 -->
```ebnf
QuotedLiteral ::= StringLiteral | FixedByteLiteral
LiteralPrefix ::= '' | 'r' | 'b' | 'br' | 'c' | 'cr'
InlineQuoted ::= '"' InlinePayload* '"' | '""'
BlockQuoted ::= QuoteRun ImmediateLineEnding BlockBody BlockClose
QuoteRun ::= '"'{Q}                         // Q >= 3
BlockClose ::= LineStart Indent SameQuoteRun (LineEnding | EOF)
```
<!-- /xr-source -->

- No prefix / `r` produces a valid UTF-8 `string`; no prefix processes escapes, while `r` preserves backslashes literally.
- Decoded string payloads carry explicit byte lengths in the AST and subsequent value boundaries. A storage terminator is not a content boundary; copying, equality, signatures and formatting must not truncate at embedded NUL. Structural field names and C literals retain their separate no-NUL restrictions.
- `b/br` produces `[u8; L]`; `c/cr` produces `[u8; L+1]` with an appended NUL. `b/c` processes escapes, while `br/cr` preserves raw bytes.
- `${...}` interpolates only in the no-prefix / `r` family. It is always ordinary payload bytes in `b/br/c/cr`.
- The only prefixes are no prefix, `r`, `b`, `br`, `c`, and `cr`; `rb/rc` are not aliases. A prefix must immediately precede the quote run.
- `c/cr` rejects every interior NUL after escape decoding, newline normalization, and margin removal.

<!-- xr-source:example 002-1-lexical-structure-example-011 -->
```xray @check
var name = "Ada"
var greeting = "Hello, ${name}!"
var path = r"C:\path\${name}"       // backslashes unchanged; interpolation remains
var magic = b"\x89PNG"              // [u8; 4], escapes processed
var bin = br"${HOME}\bin"           // raw bytes; `${HOME}` is not interpolated
var symbol = c"puts"                // [u8; 5]; the last element is an appended NUL
var assets = cr"C:\assets"          // raw C bytes plus an appended NUL
```
<!-- /xr-source -->

One quote is the inline delimiter. Two consecutive quotes represent only an empty payload in the selected prefix family and never open a block:

<!-- xr-source:example 002-1-lexical-structure-example-012 -->
```xray @pending
var text = ""
var rawText = r""
var bytes = b""
var rawBytes = br""
var cText = c""
var rawCText = cr""
```
<!-- /xr-source -->

Three or more consecutive quotes form a block delimiter. The opener must be followed immediately by LF or CRLF. The closer must start on its own line and may contain only “margin + exactly the opener's quote count + line ending or EOF”. No trailing whitespace, comment, comma, semicolon, or bracket is allowed on the closer line; subsequent tokens start on the next line.

<!-- xr-source:example 002-1-lexical-structure-example-013 -->
```xray @check
const title = "Xray"
const HTML = r"""
<div class="card">
  ${title}
</div>
"""

const SCRIPT = br""""
echo ${HOME}
"""
""""
```
<!-- /xr-source -->

The structural newline after the opener and before the closer is not part of the value. CRLF inside the body normalizes to LF. Spaces/tabs before the closer define the margin; every non-empty body line must begin with that exact byte prefix, which is removed from the payload. Tabs and spaces are not compared by visual columns.

Only a complete standalone quote-only line matching the closer shape ends the block; ordinary quote runs within body lines are content. If the body needs a line that conflicts with the current closer, the author or formatter increases `Q`. The formatter preserves the prefix and inline/block form but selects the smallest safe `Q >= 3`.

Interpolation expressions are scanned in expression mode with balanced braces; nested quoted literals and rune literals are skipped as units, so same-quote nesting is legal. The fixed-byte family never enters interpolation scanning.

#### 1.6.6 `rune` Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-08 -->
```ebnf
CharLiteral ::= "'" CharBody "'"
CharBody ::= UnicodeScalar | EscapeSeq | '\u{' HexDigit{1,6} '}'
```
<!-- /xr-source -->

- `'a'` has type `rune` and represents one Unicode scalar value.
- The valid range is `U+0000..U+10FFFF`, excluding surrogates `U+D800..U+DFFF`.
- A literal must contain exactly one scalar; `''`, `'ab'`, `'🇨🇳'`, and `'é'` are compile errors.
- Escapes such as `'\n'`, `'\t'`, `'\r'`, `'\0'`, `'\''`, `'\\'`, and `'\u{1F600}'` are supported.
- Char literals do not support `${...}` interpolation.

<!-- xr-source:example 002-1-lexical-structure-example-014 -->
```xray @check
var a: rune = 'a'
var zh: rune = '中'
var smile: rune = '\u{1F600}'
```
<!-- /xr-source -->

##### String interpolation

String templates use ordinary double quotes with `${...}` interpolation.

#### 1.6.7 Regex Literals

<!-- xr-source:grammar 002-1-lexical-structure-grammar-09 -->
```ebnf
RegexLiteral ::= 're' (InlineQuoted | BlockQuoted)
```
<!-- /xr-source -->

<!-- xr-source:example 002-1-lexical-structure-example-015 -->
```xray @check
var letters = re"(?i)[a-z]+"
var decimal = re"\d+\.\d+"
```
<!-- /xr-source -->

- `re` immediately followed by a double quote starts a regex literal; elsewhere `re` is an ordinary identifier.
- The body is valid UTF-8 and preserves backslashes under raw rules, without string escape processing or `${...}` interpolation. Inline / block fences, physical line endings and indentation stripping follow the raw quoted forms in §1.6.5.
- Flags appear inside the pattern: `(?i)` ignores case, `(?m)` enables multiline matching, and `(?s)` lets a dot match a newline. Literals have no suffix flags; `g` is not a regex flag. Use `findAll` / `replaceAll` for global matching and `find` / `replace` for the first match.
- A literal is parsed and compiled at compile time, and its value is a `Regex`; an invalid pattern is a compile error at the place of the mistake inside the literal. A pattern that is known only at runtime is written `Regex(text)`, see §14.14.
- `/` has only the operator roles of division and `/=` compound assignment; comments continue to use `//` and `/* ... */`.

### 1.7 Operators and Tokens

Full token table (by category):

#### 1.7.1 Punctuation

| Token | Use |
|--|--|
| `(` `)` | grouping, calls, parameter lists |
| `{` `}` | blocks, Maps and type-prefixed struct literals |
| `[` `]` | array literals, indexing |
| `,` | separator |
| `.` | member access |
| `:` | type annotation, map kv, ternary |
| `;` | for-loop separator (optional elsewhere) |
| `?` | nullable type, ternary |
| `@` | attribute marker (`@test`) |

#### 1.7.2 Arithmetic

`+` `-` `*` `/` `%`

#### 1.7.3 Bitwise

`&` `|` `^` `~` `<<` `>>`

#### 1.7.4 Comparison

`==` `!=` `<` `<=` `>` `>=`

- `==` `!=`: value equality; numeric operands must have the same type or require only same-signed integer widening / `f32 → f64`. An integer literal may directly acquire the other operand's numeric type.
- `<` etc.: supported by numbers and strings; not supported by other types.

#### 1.7.5 Logical

`&&` `||` `!`

Short-circuit evaluation.

#### 1.7.6 Assignment

`=` `+=` `-=` `*=` `/=` `%=` `&=` `|=` `^=` `<<=` `>>=`

#### 1.7.7 Increment / Decrement

`++` `--`

Only the **statement-level postfix** form `x++` / `x--` is supported; prefix `++x` / `--x` and expression-position `x++` / `x--` are compile errors. See §4.1.

#### 1.7.8 Type-related

| Token | Use |
|--|--|
| `?` | nullable type (`T?`), ternary, optional-chain prefix |
| `?.` | optional chain property/method (`obj?.prop`, `obj?.method()`) |
| `?[` | optional chain index (`arr?[0]`) |
| `??` | null coalescing (`a ?? b`) |
| `!` | force unwrap (postfix, `expr!`) / logical not (prefix) |
| `\|` | union type (`i64 \| string`) / bitwise or |
| `->` | Type arrow: return types of functions, methods and fn lambdas; function types use `fn(T) -> R` and omit the arrow for unit (`fn(T)`) |
| `=>` | Value arrow: arrow lambdas and `match` / `select` arms; recognized as one token by longest match |
| `...` | rest / spread |
| `..` | half-open range (`0..10`) |
| `..=` | inclusive range (`0..=10`) |
| `is` | runtime type check |
| `as` | type cast |

`!` ambiguity is resolved at parse time by **line**, not by whitespace: after an expression on the same line it is force-unwrap; in prefix position (including at the start of a line) it is logical not. Whitespace plays no part — `a !b` and `a! b` are both "two statements on one line" and both require a separating `;`. For the cross-line rule see §1.2.1.

#### 1.7.9 Collection Literal Boundaries

Arrays use `[` and `]`. Maps use ordinary `{` and `}` without a prefix token. Sets use ordinary named construction. Statement braces and braces after a value arrow begin blocks; Map expression contexts follow §3.10.

<!-- xr-source:example 002-1-lexical-structure-example-016 -->
```xray @check
var empty_map: Map<string, i64> = {}
var primes = Set([2, 3, 5, 7])
```
<!-- /xr-source -->

#### 1.7.10 Patterns

| Token | Use |
|--|--|
| `_` | `match` wildcard |

#### 1.7.11 Operator Precedence

The full precedence table is in [§3.1](#31-precedence-and-associativity).

---

## 2. Type System

> Type-syntax and built-in identity anchors: `src/frontend/parser/xparse_type.c` and `stdlib/prelude/builtin_symbols.def`. This chapter defines language contracts; existing runtime or analyzer representations do not determine value-semantic legality. See §17 for current new XIR implementation qualification.

### 2.1 Overview

Xray is statically typed; every expression has a determined type at compile time. Core features of the type system:

1. **Type inference**: variable declarations rarely require type annotations; the analyzer infers from the initializer / context.
2. **Distinct Optional layers**: `T?` denotes the language item `Optional<T>`; every layer keeps its own presence tag without decomposing into a union with null.
3. **Union types**: `A | B | ...` (up to 6 members).
4. **Monomorphized generics**: generic definitions are specialized at build time while keeping nominal type identity.
5. **Nominal types and dynamic data**: class, struct and interface compatibility follows nominal identity, with explicit interface implementation. Structs provide fixed fields and unlabeled tuples may provide multiple returns. Maps provide dynamic keys; JSON.Value is the schema-less recursive exchange domain. Existing JSON scalar widening and explicit JSON.value composite encoding remain.
6. **Minimal type identity**: `typeOf`, `typeName`, `is`, and `as`; there is no default runtime `Reflect` module.

### 2.2 Type Categories

| Category | Examples |
|--|--|
| Primitive | `i64`, `f64`, `bool`, `string`, `rune`, `()` (Unit, no return value) |
| Sized integers | `i8`, `i16`, `i32`, `i64`, `u8`..`u64` |
| Sized floats | `f32`, `f64` |
| Containers | `Array<T>`, `Map<K,V>`, `Set<T>`, `Sender<T>` / `Receiver<T>`; `Array<u8>` is the contiguous-byte specialization of `Array` |
| Fixed layout | `[T; N]` |
| Borrowed view | `Slice<T>` / `MutSlice<T>` (shared read-only / exclusive writable; no element ownership, see §2.4.2) |
| Special prelude types/namespaces | `JSON` (including `JSON.Value` / `JSON.Object`), `Range`, `Regex`, `Atomic<T>`, `Path`, `Thread<T>`, and the `Os*` synchronization types |
| Module-exported types | `DateTime`, `Logger`, `NetConn`, `NetListener`, `Plan`, `Mutex<T>`, and others; these require explicit imports from their defining modules |
| Error-handling prelude | `TestFailure` (see §12), `TaskFailure<E>` / `TaskFailures<E>` (see §10.7) |
| Nullable | `T?` |
| Union | `A \| B \| ...` |
| Tuple | `(T1, T2, ...)` |
| Function | `fn(T1, T2) -> R` / `fn(T1, T2) throws(E) -> R` |
| FFI / C ABI | `Ptr<T>`, `MutPtr<T>`, `CFn<fn(T) -> R>`, `usize`, `isize` |
| Class / Struct / Interface | user-defined (nominal) |
| Enum | user-defined (incl. ADT enum, see §5.6) |
| Type alias | `type Name = SomeType`, `type Name<T> = SomeType` |

The built-in registry is an implementation projection, not the new XIR declaration-family admission list. `TaskResult<T, E>` is registered through native19 with the four terminal variants below. The complete registry projections of `Never` and `Task<T, E>` from §2.2.2 remain pending; the existing Task arguments in the table do not override those language rules. The `MutSlice` contract in §2.4.2 is not yet represented in this registry. Full view registration and admission remain implementation work for that declaration family; describing the type does not count as current implementation coverage.

Predeclared type names whose ordinary declarations live in a standard-library module, such as `Path` and `OsMutex`, require no import in type position and bind to the actual exported class in that module. Lexically visible user declarations still take precedence. Construction, fields, methods, and module values retain their module-access requirements; for example, import `path` and construct through `path.Path(...)`. Using `Path` only in a signature or container type neither imports nor initializes the `path` module. A registry entry does not establish complete implementation of that declaration family on the current execution carrier; see §17 for implementation scope.

<!-- xr-builtin-registry:begin -->

#### 2.2.1 Built-in symbol registry

This table lists names available without an import. It is generated from `stdlib/prelude/builtin_symbols.def`, `stdlib/prelude/test_failure.xr` and `stdlib/prelude/task_failures.xr`. Any other capitalized name comes from an import or a user declaration.

**Built-in types**

| Symbol | Construction |
|--|--|
| `Array<T>` | prelude |
| `Atomic<T>` | prelude |
| `CFn<T>` | resolver built-in |
| `Context` | prelude |
| `ContextKey<T>` | prelude |
| `CoroLocal<T>` | resolver built-in |
| `Duration` | prelude |
| `EnumPayloadField<T>` | resolver built-in |
| `EnumPayloads<T>` | resolver built-in |
| `EnumVariant<T>` | resolver built-in |
| `EnumVariants<T>` | resolver built-in |
| `Iterator<T, E>` | prelude |
| `JSON.Decodable` | resolver built-in |
| `JSON.Encodable` | resolver built-in |
| `JSON.EncodeError` | resolver built-in |
| `JSON.Object` | resolver built-in |
| `JSON.ParseError` | resolver built-in |
| `JSON.Path` | resolver built-in |
| `JSON.UnknownFields` | resolver built-in |
| `JSON.Value` | resolver built-in |
| `JSON.WithRest<T>` | resolver built-in |
| `Map<K, V>` | prelude |
| `MutPtr<T>` | resolver built-in |
| `OsBarrier` | prelude |
| `OsCondvar` | prelude |
| `OsMutex` | prelude |
| `OsOnce` | prelude |
| `OsRwLock` | prelude |
| `Path` | prelude |
| `Ptr<T>` | resolver built-in |
| `Range<T>` | prelude |
| `Receiver<T>` | resolver built-in |
| `Sender<T>` | resolver built-in |
| `Set<T>` | prelude |
| `Slice<T>` | prelude |
| `Task<T, E>` | resolver built-in |
| `TaskFailure<E>` | prelude |
| `Thread<T>` | prelude |
| `Weak<T>` | prelude |

**Built-in enums**

| Symbol | Variants |
|--|--|
| `Ordering` | `Relaxed` \| `Acquire` \| `Release` \| `AcquireRelease` \| `SeqCst` |
| `Utf8Error` | `InvalidUtf8` |
| `Cancelled` | `Cancelled` |
| `Timeout` | `Timeout` |
| `NumberParseError` | `InvalidSyntax` \| `OutOfRange` |
| `StringSliceError` | `InvalidByteRange` |
| `CryptoError` | `InvalidLength` |
| `Recv<T>` | `Value` \| `Empty` \| `Timeout` \| `Closed` |
| `SendResult<T>` | `Sent` \| `Closed` |
| `TrySendResult<T>` | `Sent` \| `Closed` \| `Full` |
| `TaskResult<T, E>` | `Success` \| `Error` \| `Cancelled` |
| `TestFailure` | `Failed` |
| `TaskFailures<E>` | `Failed` |

**Built-in constraint interfaces**

| Symbol |
|--|
| `Callable<T>` |
| `Closeable` |
| `Error` |
| `Hashable` |
| `Indexable<K, V>` |
| `Iterable<T>` |
| `Lengthable` |
| `Stringable` |

**Built-in constraint predicates**

| Symbol |
|--|
| `AtomicBoolean` |
| `AtomicNumber` |
| `AtomicValue` |
| `Class` |
| `Comparable` |
| `Copyable` |
| `Equal` |
| `Integer` |

**Deliberately absent names**

| Symbol | Diagnostic hint |
|--|--|
| `Self` | Xray has no 'Self' type; write the declaring type's own name, e.g. combine(other: Token) -> Token |
| `Box` | 'Box' is not a built-in type; indirect recursive data through a class node or a container slot such as Array<T> |

<!-- xr-builtin-registry:end -->

`Equal` and `Comparable` are built-in constraint predicates. `Comparable` implies `Equal`. The operand type and its conditions determine which comparisons are available. See §3.3.3, §5.9 and §9.2.

#### 2.2.2 `Never`, Error Types, and Task

`Never` is the uninhabited bottom type and the public name of the unreachable type used by flow narrowing. It differs from `()`: Unit has one value, while `Never` has none. `Never` satisfies the error-type constraint; `throws(Never)` is equivalent to omitting `throws`, and `Never | E` is equivalent to `E`. Unreachable paths contribute no reachable value to a type join.

The `E` in `throws(E)` must be an error enum, a generic parameter constrained by `Error`, erased `Error`, `Never`, or a union of these error types; a generic parameter may participate in a union such as `E | IoErr`. The clause always names its type; `throws(Error)` permits every error. Error types cross module boundaries in function signatures; callers do not infer them again from callee bodies.

`go f(...)` has type `Task<T, E>`, with result type `T` and error type `E` from the signature of `f`. The second argument defaults to `Never`, so `Task<T>` means `Task<T, Never>`. Task results must still be copyable and Sendable. `await task` propagates only `E`; when the awaited task ends in cancellation, the waiter itself enters cancellation unwinding (§10.3). Cancellation unwinding is never part of any function's error signature. `TaskResult<T, E>` has three outcomes: `Success(T)`, `Error(E)`, and `Cancelled`. An unfinished `poll()` returns `null` in `TaskResult<T, E>?` (§10.3). The generated registry above reflects existing implementation registrations and does not override this language type contract.

### 2.3 Primitive Types

#### 2.3.1 Integer Types

| Type | Range | Default role |
|--|--|--|
| `i8` | `[-128, 127]` | — |
| `i16` | `[-32768, 32767]` | — |
| `i32` | `[-2³¹, 2³¹-1]` | — |
| `i64` | `[-2⁶³, 2⁶³-1]` | default integer type |
| `u8`..`u64` | unsigned counterparts | — |

- An integer literal without a unique numeric context defaults to `i64`; in a unique integer context it directly acquires that type and must fit its range (`var x: i8 = 200` is rejected at compile time). In a unique floating context it directly acquires that floating type, but its integer value must be exactly representable.
- Arithmetic uses two's-complement wrap-around semantics (no debug/release distinction). Operations on the same integer type keep that type and wrap at its width (`u8 + u8 -> u8`); different widths with the same signedness use the unique wider type. There is no implicit promotion across signedness, between fixed-width integers and `isize`/`usize`, or between integers and floats; shift results keep the left operand's type.
- Values with static type `u8`..`u64` are interpreted as unsigned by `print`, `string(x)`, template strings, string concatenation, and ordering comparisons; for example, a static `u64` bit pattern of `0xffff_ffff_ffff_ffff` formats as `18446744073709551615` and compares greater than `0`.
- Integer division truncates toward zero; a nonzero remainder has the dividend's sign. A zero divisor faults. For every signed integer type, `MIN / -1` wraps to that type's `MIN`, and `MIN % -1` is zero.
- Every fixed-width integer type has four families of explicit methods whose argument has the receiver's type: `wrapping*` explicitly performs the default two's-complement wrap; `checked*` returns `null` on overflow; `saturating*` clamps to the boundary of that type; `overflowing*` returns the wrapped value and whether it overflowed. See §14.1 for the signatures.
- **Overflow checks** are a build setting. The default is `off`, and the semantics above never change. `--overflow-checks=off|report|panic` applies to `xray run`, `xray build` and `xray test`, and takes precedence over the top-level `overflow-checks` key of `xray.toml`. `report` writes one line to standard error the first time each source position overflows, with the position, the operation, its operands and the result actually used; it changes no computed result, standard output or exit status. `panic` ends the program with `E0422` at the first overflow and reports the same text. Standard library code follows the same setting.
- The checks cover operators written in the source and their compound assignments: a result of `+`, `-`, `*`, negation or `MIN / -1` outside the result type; an integer `as` to a narrower type that cannot hold the value; and a `<<` or `>>` count that is negative or not smaller than the width of the left operand. Bits shifted out by `<<`, an `as` to the same or a greater width, and the explicit overflow methods are not checked. An overflow in a module-level constant initializer is reported when that module initializes.
- An already-typed expression cannot be implicitly narrowed, change signedness, or cross a target-dependent width at assignment. Such conversions require an explicit `as`. Explicit integer conversion reduces modulo the target width and interprets the resulting two's-complement bit pattern as the target type.
- Machine representation is implementation-defined. Exact integer static types preserve width and signedness. Current qualification of dynamic containers and type families is specified in §17.

#### 2.3.2 Floating-Point Types

| Type | Standard |
|--|--|
| `f32` | IEEE-754 single precision |
| `f64` | IEEE-754 double precision; default floating type |

Literals default to `f64`.

Floating `+ - * /` rounds each operation at the common operand precision,
nearest with ties to even; a mixed f32/f64 pair first widens f32 exactly to
f64. Subnormals use gradual underflow and overflow produces signed infinity.
Division by zero follows IEEE rules rather than raising an integer division
fault. The sign and payload of an arithmetic NaN result are unspecified; bit-string,
printing, hashing and atomic-comparison observations normalize NaNs. Operations
are not implicitly fused or reassociated. Programs run in the default floating
environment: round-to-nearest, ties-to-even with gradual underflow. An embedding
entry must establish that precondition. Executors do not actively change rounding
or FTZ/DAZ controls; naturally raised sticky exception flags need not be preserved.
Nondefault rounding or flushing modes are outside the admitted execution precondition. Floating remainder and bitwise
operations reject; already typed integer/float mixing still requires an explicit cast.

Runtime `f64` values admit every binary64 payload, including signed, payload-bearing quiet and signaling NaNs. Copying, storage, parameters, returns and admitted containers preserve exact bits. This carrier rule neither makes NaN ordinarily equal nor changes runtime `f32`: its high 32 bits remain zero and its only NaN is the positive canonical quiet NaN. CONST_FLOAT wire encoding still requires canonical NaN. Arithmetic, floating conversions and negation do not promise NaN sign or payload. Only the observable boundaries above normalize to positive canonical quiet NaN; internal copying, parameters, returns and spills do not canonicalize each value. §17.24/§17.27 govern the common VM/native/typed-output boundary. No raw-bit literal or reflection bypass is introduced.

#### 2.3.3 `bool`

`true` / `false`, a standalone type. **No implicit conversion** to/from numeric types (cannot write `var x: i64 = true` or `var b: bool = 1`).

**Condition expression rules** (`if` / `while` / `for` conditions / ternary `?:` / `match` guards):

| Condition type | Allowed | Meaning |
|---|---|---|
| `bool` | yes | direct boolean test |
| `T?` with `T != bool` | compile error | write `value != null` to test presence explicitly |
| `bool?` | compile error | tri-state ambiguity; write `flag == true` / `flag != null` / `flag ?? false` |
| `i64` / `f64` / `string` / `rune` / collections / objects | compile error | use explicit comparisons such as `n != 0`, `len(s) != 0` |

Operands of `&&` / `||` / `!` must be `bool`; do not place `T?` directly into `&&` / `||`.

<!-- xr-source:example types-explicit-conditions -->
```xray @check
struct User { name: string }

fn show(user: User?, flag: bool?, s: string) {
    var ok = true
    if (ok) { }

    if (user != null) {      // explicit presence check
        print(user.name)     // user is narrowed to User in this branch
    }

    if (flag == true) { }    // OK
    if (flag != null) { }    // OK
    // compile error: a bare bool? is not a condition

    if (len(s) != 0) { }     // OK
    // compile error
}
```
<!-- /xr-source -->

#### 2.3.4 `string`

Immutable strings that always contain valid UTF-8. `len(s)` returns the Unicode scalar count in O(1), and `len(s.bytes())` returns the UTF-8 byte count in O(1). Default iteration yields `rune`; integer indexing and the slice operator do not apply to strings. See §14.5 for explicit access.

Strings preserve logical value copies across tasks under the Sendable and publication rules of §16.2 and §16.3.1. Current implementation qualification is specified in §17.

#### 2.3.5 `rune`

`rune` represents one Unicode scalar value (valid range `U+0000..U+10FFFF`, excluding the surrogate range `U+D800..U+DFFF`). It is an independent primitive type, **not** a numeric type and **not** an alias of `u32`.

<!-- xr-source:example 003-2-type-system-example-002 -->
```xray @run
var a: rune = 'a'
var zh = '中'
var smile = '\u{1F600}'
print(typeName(a))        // rune
print(smile.toUInt32())   // 128512
```
```output
rune
128512
```
<!-- /xr-source -->

- A rune literal must contain exactly one Unicode scalar; empty literals, multi-scalar literals, and surrogate literals are compile errors.
- `rune` does not participate in arithmetic, bitwise operations, or narrow-integer assignment: `'a' + 1` and `var n: u32 = 'a'` are rejected by the analyzer.
- Explicit conversions: `i64(c)` returns the scalar code point; `rune(n)` accepts one i64 and validates scalar legality; `string(c)` / `c.toString()` returns an owned one-scalar string, preserving U+0000 as one NUL byte.
- `rune(n)` evaluates its argument once. Negative, above-0x10FFFF or surrogate values trigger range panic E0422, which terminates the process. The conversion adds no ordinary Error effect or suspension. Failure publishes no result and leaves the destination place unchanged; completed argument effects are not rolled back. Invalid literals reject at compilation.
- The rune default is U+0000. Compare code points numerically after explicit `i64(c)` or `c.toUInt32()` conversion; direct rune relational operators are not defined.
- Common methods are listed in §14.4.1.

#### 2.3.6 Unit `()` (no return value)

Xray uses the **0-tuple `()`** to represent "no return value" (the Unit type):

<!-- xr-source:example 003-2-type-system-example-003 -->
```xray @check
fn log(msg: string) -> () { print(msg) }   // explicit Unit return
fn ping() { print("pong") }                  // omitted return type = ()
var r: () = log("hi")                        // allowed; r is a Unit value
```
<!-- /xr-source -->

- A function omitting its return type is equivalent to `-> ()`.
- `void` is not a type name: `fn f() -> void` is rejected (`E0804`); use `-> ()` or omit the return type to indicate no return value.

#### 2.3.7 FFI Scalars and C ABI Boundary Types

Xray's C FFI uses explicit boundary types so ordinary xray objects are not implicitly interpreted as C data.

**Status: Partly implemented.** The compiler still refuses `usize`, `isize`, and `Ptr<T>` and `MutPtr<T>` for any `T` other than `u8`. Foreign functions accept only `i64` so far, so none of the types below can be passed to C yet (§5.2.9).

| Type | C ABI meaning | Notes |
|--|--|--|
| `usize` | `size_t` | width comes from the compilation target; it must not be substituted with the host's `u64` |
| `isize` | `ptrdiff_t` / platform signed width | width comes from the compilation target; it must not be substituted with the host's `i64` |
| `Ptr<T>` | `const void *` boundary value | read-only raw pointer; `T` gives the xray-side dereference/index width |
| `MutPtr<T>` | `void *` boundary value | mutable raw pointer; assignable where `Ptr<T>` is expected |
| `CFn<fn(A, B) -> R>` | C ABI function pointer | passes an xray function as a C callback argument to an `extern "C"` function |

Raw pointer values may be stored, passed, compared, and offset with `offset(i)` using element-width scaling in safe code; actually reading or writing foreign memory must be inside `unsafe { }`:

<!-- xr-source:example 003-2-type-system-example-004 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
}

var p = unsafe { malloc(4) }
unsafe {
    p[0] = 42
    print(p.deref())
    free(p)
}
```
<!-- /xr-source -->

`Ptr<T>` is read-only; writes require `MutPtr<T>`. `unsafe` does not bypass that type rule. Raw pointer access performs no null or bounds checks, so the caller must guarantee address validity, lifetime, alignment, and aliasing correctness. A function that reads or writes memory by address is declared `unsafe fn` (§5.2), which puts that responsibility at the call, as in `unsafe { mem.copy(dst, src, count) }`.

`usize` / `isize` use one target-ABI scalar descriptor across FFI calls, pointer reads and writes, extern-layout fields, and generated C. The VM, AOT backend, and layout introspection must use the compilation target's width and alignment; cross-compilation never derives language semantics from the build host's `sizeof(size_t)`.

`CFn<fn(...) -> ...>` is not an ordinary xray closure type. Its value can only be a module-level, noncapturing xray function with an exact signature match; capturing closures, anonymous functions, and extern functions themselves cannot be used as `CFn` arguments.

### 2.4 Composite Types

#### 2.4.1 `Array<T>`

`Array<T>` is an ordered, growable value type. Assignment, saving a parameter, and returning a value preserve distinct logical copies. Implementations may share element storage, but mutation or append through one writable binding must not change other logical copies. Copying follows value-semantic components and copies only references at class or synchronized identity boundaries; it neither copies nor freezes the referenced objects. See §14.7 for methods and §2.14 for ownership.

<!-- xr-source:example types-array -->
```xray @check
var a: Array<i64> = [1, 2, 3]
var b = a                        // b is a logical copy
b[0] = 9                         // a[0] is still 1
var c: Array<string> = []         // explicit empty array
```
<!-- /xr-source -->

`T` must be determined at compile time and must be copyable and storable. Borrowed views and noncopyable resources cannot be ordinary Array elements. An empty `[]` requires a type context; without one it is a compile error: `Empty array '[]' requires a type annotation`. An Array variable without an initializer starts as an empty array (§5.1.1).

Reading an element produces a logical copy of type `T`. Writes are checked against `T`, using only assignment conversions already allowed for that type. `Array<T>` is invariant: an element conversion does not permit an implicit conversion of the whole array, such as `Array<i8>` to `Array<i64>`. `Array<rune>` preserves `rune` identity for both reads and writes.

The container itself requires only the capabilities needed for storage; it does not require every `T` to support comparison, sorting, hashing, or string conversion. Conditional method requirements must be explicit in the corresponding declaration. Members incidentally present on a concrete instance cannot supply missing constraints at an ordinary generic definition.

This section defines the language contract, not implementation admission for every Array method, aggregate element, or borrowed view in the new XIR source entry. See §17 for current implementation qualification. Unadmitted declaration families must be rejected explicitly.

#### 2.4.1.1 Fixed Arrays `[T; N]`

`[T; N]` is a fixed-layout array type for `N` elements of type `T`. `N` is part of the type and must evaluate during analysis to a positive compile-time integer expression. The current expression subset includes integer literals, `const` integer identifiers, grouping, unary `-`/`~`, integer arithmetic/bitwise operators, and closed integers produced by explicit `comptime`. The current backend encoding limit is 65535 elements.

The fixed-array language contract permits inline struct fields, local variables and recursively composed element types.

Current implementation qualification of complete type and operation families is specified in §17.

A target-typed array literal that initializes `[T; N]` must have the exact length; repeat initialization `[value; N]` uses the same positive compile-time integer expression rule and must also match the target length. A normal array literal without context still infers dynamic `Array<T>`; `[value; N]` without context infers `[T; N]`.

Fixed arrays support `len(array)`, indexed reads, indexed writes to writable places, and `ref` parameters. Borrowed views distinguish shared `Slice<T>` from exclusive `MutSlice<T>` as specified in §2.4.2.

Current implementation qualification of complete type and operation families is specified in §17.

`[T; N]` has different semantics from `Array<T>`:

- `[T; N]`: fixed length, value semantics, fixed layout; suited for inline struct fields, local small buffers, and FFI/freestanding data.
- `Array<T>`: a growable value type with dynamic length; element storage may be shared on the heap and detached when needed.
- `Slice<T>` / `MutSlice<T>`: shared / exclusive borrowed views over contiguous storage; they do not own elements (see §2.4.2).

The old `[N]T` syntax is not part of the Xray language.

#### 2.4.2 `Slice<T>` / `MutSlice<T>`

`Slice<T>` is a shared read-only borrow; `MutSlice<T>` is an exclusive writable borrow. They describe contiguous element storage owned by another value and do not own the elements. A borrow remains attached to a proven owner and access permission. These are view contracts, not a claim that the new XIR source entry already admits the view declaration family; see §17 for implementation qualification and validation.

##### Construction and access

Slicing uses an explicit target view type. `array[start:end]` and `fixedArray[start:end]` may form shared views. Forming a `MutSlice<T>` additionally requires an exclusively writable owner place and completion of any necessary COW detachment before publishing the view. The string byte view `str.bytes()` is a `Slice<u8>` and cannot mutate the string.

`len(view)` reads the length and `view[i]` reads an element. Only `MutSlice<T>` permits `view[i] = value`, which updates the owner's logical value. Apart from the methods of byte views that read and write integers (§14.6.1), views have no member methods, and no `.length`. A view derived from a `const` owner is read-only; type positions reject `const T`: read-only views use `Slice<T>` and writable views use `MutSlice<T>`.

An owner must be a named local place, parameter, or receiver field path with a proven lifetime, or a place reached from one through fields, indexes, or `!`; a temporary cannot be borrowed. Nested projections protect their root and the necessary access path. Two indexes or keys do not prove that two elements differ, so while one element is borrowed the other elements of the same array cannot be modified either.

When the path passes through a class object, the borrow starts at the object nearest to the array and retains that object while it is live. The binding, element, or field that the object was read from may change afterwards. Conflicts are decided at compile time: an access of the current function to the borrowed field through any path that may reach the same object is rejected (`E0382`), while accesses to different fields never conflict. Called code is judged by types: when a value that it receives, a module variable that it uses or an object that a function value holds has a type that can lead to an object of the class with that field, the call counts as a possible change. An `open` class may be extended in another file and therefore always counts; a field that never changes after publication and a field that a lock guards never conflict. The program does not compare objects at run time.

Assignment of a `MutSlice<T>` transfers its borrow; ordinary calls temporarily reborrow it. Conversion from `MutSlice<T>` to `Slice<T>` is a shared reborrow. The original writable view cannot write while the derived read-only view is live. Subslices obey the same borrow permissions.

<!-- xr-source:example types-slice -->
```xray @run
fn main() {
    var arr: Array<i64> = [10, 20, 30, 40]
    var view: Slice<i64> = arr[1:3]
    print(view[0])                         // 20; last use of view
    var writable: MutSlice<i64> = arr[1:3]
    writable[1] = 31                       // last use of writable
    print(arr[2])                          // 31
    var owned: Array<i64> = copy arr[1:3] // materialize an owned copy
    arr.push(50)                           // no live borrow
    print(len(owned))                      // 2
}

main()
```
```output
20
31
2
```
<!-- /xr-source -->

##### Borrow rules

Let view `v` borrow owner `o`. Borrow liveness ends at last use, not at the end of the lexical block:

1. While a `Slice<T>` is live, `o` must not be mutated, including element writes. The possibility that a write preserves a physical address does not permit it.
2. While a `MutSlice<T>` is live, `o` must not be read, written, or copied through the owner or another path. Only the exclusive view and its valid reborrows may access that storage.
3. Rebinding, destruction, consumption, or other invalidation of a live borrow is rejected (`E0382`). Operation effects must account for COW detachment and relocation; Array element replacement is not unconditionally address-stable.
4. Views are allowed only in locals, parameters, returns, and tuple / Optional wrappers. Wrappers inherit every borrow restriction. Views cannot enter ordinary collections, user aggregates, module storage, or execution boundaries such as `go`, and `as` cannot erase these restrictions (`E0383`).
5. A variable captured by an ordinary closure through a shared cell can produce a view; no closure that changes the variable may run while the view is live (`E0382`). A closure capturing a view may be called immediately. Passing it as a parameter requires an explicit, frozen borrowing-call contract that prevents saving or returning it and guarantees completion before the call ends. Inference from the callee body cannot replace that public contract; a closure literal in argument position does not by itself prove no escape.
6. A borrow whose root is in the current frame may survive suspension only while the owner remains alive and access permissions hold; frame address stability is not such a proof. When the root is not in the current frame (a class field, a module variable, a variable captured by a shared cell, or an element or field reached through one), the borrow may not stay live across a call or `await` that may suspend, and such a place may not be passed by `ref` or as a view to a function that may suspend. Generators initially must not save borrowed parameters.

Current implementation qualification of complete type and operation families is specified in §17.

##### Across functions: return-source contracts

The initial return-source rule uses the signature alone. Parameters come first: view parameters and `ref` parameters are candidates; exactly one is the source, and more than one is rejected (`E0384`). With no parameter candidate, the receiver is the source: a read receiver may be the source of a `Slice`, and a `ref` receiver of a `Slice` or a `MutSlice`; with no receiver either, the signature is rejected (`E0384`). The body is never consulted, even if it always returns one particular parameter, and neither body inference nor a static-storage exception supplies a cross-module source contract. Returning a view of a local value is also invalid.

<!-- xr-source:example types-returned-view -->
```xray @run
class Log {
    lines: Array<i64> = [4, 5, 6]
    recent() -> Slice<i64> { return this.lines[1:] }   // borrows from the receiver
}

fn head(xs: Slice<i64>, count: i64) -> Slice<i64> { return xs[0:count] }   // borrows from xs
fn grown(xs: ref Array<i64>) -> Slice<i64> {                                // borrows from xs
    xs.push(9)
    return xs[1:]
}

fn main() {
    var values = [1, 2, 3]
    const log = Log()
    print(head(log.recent(), 1)[0])
    const view = grown(ref values)
    print(view[0], len(view))      // last use of view
    values.push(10)                // values may change from here on
    print(len(values))
}

main()
```
```output
5
2 3
5
```
<!-- /xr-source -->

Each returned view inside a tuple / Optional attaches to that unique candidate and is checked separately for write permission. A writable result cannot originate from a read-only candidate. Returning two `MutSlice` values additionally requires an explicit non-overlapping construction contract; ordinary user functions cannot establish it merely from index arithmetic.

Current implementation qualification of complete type and operation families is specified in §17.

##### Materializing an owned copy

`copy view` materializes borrowed data as an `Array<T>` whose elements follow the logical-copy and identity-boundary rules in §2.14. Class elements still reference the same objects. The result no longer borrows the original owner. `copy` is a prefix expression, not a function call. A range projection of a stable Array position can materialize directly. Materialization owns the result before ending its temporary loan and is not a prerequisite for ordinary Array assignment.

`ref` parameters and `Ptr<T>` / `MutPtr<T>` must also satisfy source, permission, lifetime, and non-escape requirements. The relevant diagnostics are `E0382` (live-borrow conflict), `E0383` (borrow escape), and `E0384` (unstable or non-unique source). `unsafe` relaxes none of them.

#### 2.4.3 `Map<K, V>`

An insertion-ordered hash dictionary. A literal is `{key: value}`; every key is an expression, and a bare identifier reads its binding. Quote string keys. Empty `{}` requires a `Map<K, V>` or `JSON.Object` context. A statement-leading brace and a brace directly after `=>` begin blocks (§3.10).

<!-- xr-source:example types-map -->
```xray @check
var m: Map<string, i64> = {"a": 1, "b": 2}
var m2 = {"a": 1, "b": 2}
var empty: Map<string, i64> = {}
m["c"] = 3
var v = m["a"]
var maybe = m.get("missing")
```
<!-- /xr-source -->

Without an expected type, all keys must have one type K and all values one type V; inference does not silently create a union. Two explicit entries must not have equivalent keys. A statically determined duplicate is E0325; other duplicates panic with E0434 during construction. Map spreads overwrite in written order; duplicate checking applies only between explicit entries (§3.10).

| Form | Type |
|---|---|
| `{"a": 1}` | `Map<string, i64>` |
| `{}` (with context) | The expected Map type |
| `[1, 2]` | `Array<i64>` |
| `Set([1, 2])` | `Set<i64>` |
| `Point{x: 1, y: 2}` | Nominal struct `Point` |

Keys obey the existing `Hashable` capability and key equivalence (§9.2). These rules do not change numeric conversions or explicit user-type implementations. Evaluate entries in written order, each key before its value, once each.

#### 2.4.4 `Set<T>`

A deduplicating collection, constructed with `Set([...])`. Write `Set<T>()` for an empty set, or `Set()` with an expected type. Elements use the existing key equivalence. `#[]` is not language syntax.

<!-- xr-source:example types-set -->
```xray @check
var s: Set<i64> = Set([1, 2, 3])
var empty = Set<i64>()
```
<!-- /xr-source -->

#### 2.4.5 `Sender<T>` / `Receiver<T>`

Directional endpoints for inter-coroutine communication (§10.5). A named endpoint uses a stable `const` binding; its synchronized interior-mutation capability comes from the audited registry (see §10.5).

<!-- xr-source:example types-channel -->
```xray @check
const (tx, rx) = Channel<i64>(10)
```
<!-- /xr-source -->

#### 2.4.6 `Array<u8>`

Typed byte buffer. Semantically equivalent to `Array<u8>`, but stored as contiguous memory.

<!-- xr-source:example 003-2-type-system-example-010 -->
```xray @check
var buf = Array<u8>(1024)
var init = Array<u8>([72, 101, 108, 108, 111])
```
<!-- /xr-source -->

#### 2.4.7 Fixed-Field Data and the JSON Value Domain

Declare fixed fields in a nominal `struct` or `class`; an unlabeled tuple also serves multiple returns. The language has no anonymous structural objects, object-shape types, structural identity, or width constraints. `type X = {...}` and `T: { field: Type }` are not type syntax. Interfaces require explicit `implements`.

`JSON.Object` is a transparent alias of `Map<string, JSON.Value>` and uses the same `{key: value}` literal. `JSON` is a prelude namespace. Use structs as fixed-field typed JSON decoding targets. `JSON.value` / `JSON.stringify` still require `JSON.Encodable`; arbitrary values are not implicitly encoded.

<!-- xr-source:example types-json-object -->
```xray @check
struct User {
    name: string
    age: i64
}
var user = User{name: "Alice", age: 30}
var data: JSON.Object = {"name": "Alice", "age": 30}
data["traceId"] = "req-1"
```
<!-- /xr-source -->

| Type | Identity and fields | Purpose |
|---|---|---|
| `struct` | Nominal identity, declared fields, value semantics, methods | Fixed fields, mathematical data, FFI aggregates |
| `class` | Nominal identity, declared fields, reference semantics, inheritance | Identity, encapsulation, reference relationships |
| tuple | Unlabeled, positional access | Small multiple returns |
| `Map` / `JSON.Object` | Runtime keys and Map APIs; no field access | Dynamic data and JSON objects |

A bare Map key reads a variable; `{name: value}` is not named-field construction. Maps have no `.name` field access. For fixed fields, write `User{name: value, age: 30}`. For named call arguments, write `request(url: value)` (§5.2.2).

#### 2.4.9 `Range<T>`

`Range<T>` represents an integer interval and is produced by `a..b` or `a..=b`. `T` is one of the eight fixed-width integers, and the two ends decide it (§3.9):

- `a..b` is the half-open interval `[a, b)` and excludes `b`.
- `a..=b` is the inclusive interval `[a, b]` and includes `b`.

<!-- xr-source:example types-range -->
```xray @run
var halfOpen = 1..4       // 1, 2, 3
var inclusive = 1..=4     // 1, 2, 3, 4

print(len(halfOpen))              // 3
print(inclusive.contains(4))      // true
print(inclusive.toArray())        // [1, 2, 3, 4]

for (i in 3..=5) {
    print(i)
}
```
```output
3
true
[1, 2, 3, 4]
3
4
5
```
<!-- /xr-source -->

Ranges work with `for-in`, range patterns in `match`, and collection queries. See §3.9 for expression semantics and §14.12 for members.

#### 2.4.10 `DateTime` / `Regex`

`Regex` is a prelude type. `DateTime` is not a prelude name; bring it into scope with `import { DateTime } from datetime` (or another explicit import). See §14 for the member index.

### 2.5 Nullable Types

`T?` denotes the language item `Optional<T>`, with an absent state and a present state carrying an exact T. None / Some(T) name these semantic states; the concrete source spelling for explicit construction and matching remains undecided. This section introduces no `Some(...)` / `None` builtin name or call syntax.

`T??` keeps two layers, `Optional<Optional<T>>`, and does not normalize to `T?`. Outer None, outer Some(inner None), and outer Some(inner Some(value)) are distinct states; generic substitution preserves every layer. `T | null` rewrites to `T?` only at the syntax boundary, and `A | B | null` rewrites to `(A | B)?`; null is not a union member. An existing Optional member is neither decomposed nor flattened.

Assignments and ordinary calls try exact type matching first; an exact match adds no wrapper. A single T→T? widening is permitted only when the source type is exactly the target Optional's element type T. When T is itself Optional, this adds only one outer layer and preserves its inner state. A bare `null` constructs the outermost None under an exact Optional expected type; the nesting depth does not select an inner state. A context-free `null` does not invent an Optional type.

`x == null` / `x != null` inspect only the outer presence tag of the Optional operand in that operation, without requiring Equal for its element. `x!` unwraps one layer and produces a null-unwrap panic for outer None; `x ?? d` handles only the outer layer and evaluates d only when that layer is absent. Optional access adds one Optional layer around its result without flattening an already Optional result. Narrowing subjects and propagation remain governed by §2.13; nested read provenance and explicit claims for the same binding follow the rules below.

#### Reading and Explicit Consumption of Nested Optional

A binding keeps its declared storage type D. For the same binding permitted by §2.13 N-1, flow facts record a consecutive outer Some prefix p. A normal read consumes those p layers, produces its exact read type R, and records q=p layers that explicit operations in this expression may still claim. Each step obtains an owned exact payload; inner None is never treated as outer None.

`!` first claims a layer from q: when q>0 it decreases q and returns the value already read, without another unwrap or reverse wrapping to an intermediate declared type. At q=0 it actually unwraps one layer only if the current value is Optional; None produces the existing null-unwrap panic, while a non-Optional value remains unchanged. `??` also first claims q: at q>0 it never evaluates the default and keeps result type R; only at q=0 does it inspect the current outer layer and handle absence. An external expected conversion follows its own exact conversion contract and cannot fabricate a narrowing claim by wrapping.

| Declared D / known p | Normal read R | After first `!` | After second `!` |
|---|---|---|---|
| i64?? / 0 | i64?? | i64? | i64 |
| i64?? / 1 | i64? | i64? | i64 |
| i64?? / 2 | i64 | i64 | i64 |
| i64??? / 2 | i64? | i64? | i64? |

With outer Some proven, Some(None) therefore remains inner None after `x!`, and `x!!` panics. In the last row only the third `!` actually consumes the third layer. Grouping forwards the same read plan; `(x!)!` continues the child's decreased q without restoring it. A separate `x!` starts its own normal read and q. Assignment to a new binding, argument passing, return/call results, arithmetic, construction, conversion, and phi do not transfer the original binding's q. A receiving binding may establish only its own declaration/flow facts. A factory result obtains no binding fact: `factory()!!` evaluates the factory once and then consumes layers in order.

A null test always observes the outer layer of this read's R. The first test proves D's first layer; inside its Some branch a second test proves the next layer. Evidence identifies the binding, D, tested layer, and binding mutation generation rather than one non-null Boolean. After ref/assignment changes the generation, earlier Some evidence cannot be resurrected in a short-circuit true branch; it must be checked against the current generation. The right side of a short-circuit condition is checked under left-side facts. A join keeps only the common consecutive prefix min; assignment/ref/closure/loop invalidation continues to follow N-11. Fields, indexing, and calls gain no simple-binding fact, and a None direction does not promote the tested layer to Some. Read type, queries, and emission share the same checked plan; they must not infer facts from the last IR opcode, infer the operand again, or evaluate it again.

For an unclaimed Optional<E>, `??` first selects exact E when no expected type is present. A null default keeps E if E is already Optional, and selects Optional<E> only when E is not Optional. An exact expected Optional<E> permits the existing single wrapper conversion: the Some branch keeps/wraps E once and the absent branch constructs the expected outer None. For example, Some(None):i64?? with context-free `x ?? null` yields None:i64?, while exact expected i64?? yields Some(None). When q>0, the default is checked against the corresponding claimed declaration layer's contract and the result remains R; no intermediate D layer is restored.

Laziness controls runtime evaluation only. Even an unreachable default must undergo full type, visibility, construction-authority, generic-constraint, and effect checking in the same Built→Checked→specialization/reverification pipeline. Neither an early narrowed return nor a discarded marker may hide an invalid body. Default side effects occur only on the required absent branch. This rule adds no concrete Some/None spelling, leaves the original N-4 table/examples unchanged, and makes no claim that this Source slice is execution-qualified.

This is the language contract. See §17 for execution qualification and unfinished Source/VM/native declaration families; implementation records identify the actual tests and remaining gates.

<!-- xr-source:example types-nullable -->
```xray @error=E0352
var x: i64? = null      // OK
var y: i64? = 42        // OK
var z: i64 = null       // error: null is not i64
```
<!-- /xr-source -->

`JSON.Value` includes JSON null in its own domain, but `JSON.Value?` is a distinct outer Optional and is legal. It distinguishes outer absence from a present JSON-null payload. `JSON.Value | null` rewrites to that outer Optional at the syntax boundary and is not rejected because the JSON domain already contains null. Parse failures use typed error enums propagated through the `throw`/`catch` value-return channel. When failure must be stored or returned as ordinary data, use a domain ADT or a struct with an explicit status field. Do not introduce a global `Result<T,E>`.

**Nullable primitives are first-class**: `i64?` / `f64?` / `bool?` are ordinary `T?` types and arise naturally from generics and containers (e.g. `Map<string, bool>.get(k) -> bool?`, or `fn find<T>(...) -> T?` at `T = bool`). They carry `null` in the tagged representation, so a `null` value renders as `"null"` in `print` / `string()` / string concatenation (never as the raw payload `0`), identically in the VM and AOT.

> `bool?` is tri-state (`true` / `false` / `null`). It is legal but **cannot be used directly as a condition** (a bare `if (b)` where `b: bool?` is a compile error; see §5 / task 128); write `b == true` / `b != null` / `b ?? false`.

#### Unwrapping

<!-- xr-source:example 003-2-type-system-example-014 -->
```xray @check
struct Address { city: string }
struct User { address: Address }

fn unwrap(x: i64?, user: User?) {
    // 1. null coalescing
    var v = x ?? 0

    // 2. optional chaining (whole-chain short-circuit, nullable result)
    var city = user?.address.city

    // 3. force unwrap
    var w: i64 = x!           // panics NullError at runtime when x is null

    // 4. flow-sensitive narrowing (full rules in §2.13)
    if (x != null) {
        print(x + 1)          // x is narrowed to i64 in this branch
    }
}
```
<!-- /xr-source -->

<!-- xr-source:example 003-2-type-system-example-014-is -->
```xray @pending
fn show(x: i64?) {
    if (x is i64) {
        print(x + 1)          // `is` narrows x to i64 as well
    }
}
```
<!-- /xr-source -->

### 2.6 Union Types

<!-- xr-source:example types-union-basic -->
```xray @check
var v: i64 | string = 42
v = "hello"             // OK
```
<!-- /xr-source -->

An anonymous union `A | B` is a compiler-synthesized enum: the type itself has no name, each member is a one-field variant, and the representation is the same tagged sum type a named enum uses.

**Type identity and display**
- Members are ordered canonically by type identity, independent of the order they were written. The same member set is the same type in every module and matches the precompiled standard library. Diagnostics, `typeName`, the IDE and the reference render it as `A | B`, listing members in canonical order.
- `T | T` normalizes to `T`; `T | null` normalizes to `T?`, and `A | B | null` normalizes to `(A | B)?`. `null` is not a member, and an existing Optional member is neither decomposed nor flattened.

**Members**
- There is no member-count limit. One numeric family may contribute several members: `i16 | i32` and `f32 | f64` are legal, and the tag distinguishes them.
- A member may be any value type; storability follows the ordinary value rules, so a borrowed view cannot be a member. A member must not carry a type parameter: writing `T | U` in a generic function, generic field, or generic signature is a compile error, and generic code must use a named enum instead (E0399).
- Members that are subtypes of each other are rejected, including a Class and an interface it implements; the error asks you to declare the parent type instead (E0352). An Optional used as a member stays one distinct member: `i64? | string` keeps `Optional<i64>` and `string`; it neither decomposes into `i64 | string | null` nor normalizes to `(i64 | string)?`.

Implementation status (not a language rule): scalar, `string`, Class identity, struct, tuple, enum, `Array`, `Map`, `Set` and Optional members run on both the register VM and native code. Callable, Cell, Atomic, Task, Channel, iterator, pointer and fixed-array members are still rejected with E0352. A non-Class union cannot be stored in a module-level variable yet.

Working with a union value requires `match` or `is`-based narrowing:

<!-- xr-source:example 003-2-type-system-example-016 -->
```xray @check
fn show(v: i64 | string) {
    match (v) {
        is i64    => print("i64: ${v}"),
        is string => print("str: ${v}"),
    }
}
```
<!-- /xr-source -->

**Auto-wrap** happens only where the target type is a union (variable declaration, assignment, argument, return value, field initialization). The rule is deterministic and independent of the order the members were written:

- The value's static type is **exactly** one member → it is wrapped as that member.
- A numeric literal has no fixed type: an integer literal types into the integer-family members, and is selected when exactly one integer-family member exists; when the union has no integer member, the ordinary literal rule types it into the sole float-family member. A float literal likewise considers only float-family members. More than one candidate in the family is reported as ambiguous (E0328).
- Anything else is a type mismatch (E0352): there is no implicit numeric conversion and no subclass upcast.

<!-- xr-source:example 003-2-type-system-example-017 -->
```xray @check
var a: i64 | f64 = 1        // integer literal selects i64 within the integer family
var b: i64 | f64 = 1.0      // float literal selects f64 within the float family
var c: i32 | string = 7       // sole integer-family member: i32
var d: f32 | string = 1.5     // sole float-family member: f32
```
<!-- /xr-source -->

**No implicit conversion exists between unions**, not even a subset widening to a superset (E0329); rebuild the value with `match`, one arm per member. A union also does not convert implicitly to one of its members; narrow it first. There is no `as` form for unions yet.

**Narrowing and matching**
- `v is T` is variant discrimination (a tag comparison) when `T` is a member of `v`; when `T` is not a member it is a compile error.
- `match (v) { is A => …, is B => … }` dispatches by variant; a missing member is `E0371` (see §6.10). The narrowed binding has exactly the member's type.

Named enums keep explicit construction; auto-wrap is not extended to named enums.

### 2.7 Tuple Types

Xray's tuples are **first-class** — they may appear as any value, be stored as fields, and nest.

<!-- xr-source:example types-tuple -->
```xray @check
// Literals
var t = (1, 2, 3)                 // type inferred as (i64, i64, i64)
var h = (10, "hi", true)          // heterogeneous tuple
var single = (99,)                // single-element tuple: note trailing comma

// Type annotation
var p: (i64, string) = (7, "ok")

// Zero-based fields accept compile-time integer expressions
var first = t[0]                   // 1
const FIRST = 0
var mid   = t[FIRST + 1]                   // 2
var nest  = ((1, 2), (3, 4))
var a     = nest[0][0]              // 1
var b     = nest[1][1]              // 4

// Function return and destructuring
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }
var (q, r) = divmod(17, 5)        // tuple destructure

// Generic
fn pair<A, B>(a: move A, b: move B) -> (A, B) { return (move a, move b) }
var p2 = pair(1, "x")             // (i64, string)
```
<!-- /xr-source -->

**Notes**:

- A **single-element tuple** must use a trailing comma `(x,)` — `(x)` without a comma is a grouping parenthesis (a plain expression).
- `t[I]` reads the zero-based field with its declared type. The index must be a compile-time integer and may use integer literals, known integer `const` bindings and integer arithmetic. A closed integer produced by explicit `comptime` also qualifies, either directly as `t[comptime chooseSlot()]` or by name as `const i = comptime chooseSlot()` followed by `t[i]`. A generic function body must determine the field index when its definition is checked. Negative, out-of-bounds and runtime indices are compile errors, including for homogeneous tuples.
- Tuples are **immutable**: `t[0] = v` is a compile error. To modify, build a new tuple.

**Ownership and evaluation contract (frozen 2026-10-05; complete new XIR implementation pending)**: evaluate fields once each, left to right, and preserve their ordered type vector. `()` remains Unit; `(x,)` differs from `x`. Copying, saving parameters, returning, and projecting a field obtain independently owned values according to each field's contract. Copying stops at class and Atomic synchronization identities. Physical sharing does not permit field mutation. Destructuring evaluates its RHS once and prepares every field result before publishing the complete set of bindings; preparation failure releases partial results and publishes no new binding. Arguments and returns use the same Checked type, permission, layout, and value admission; untyped multiple returns or fabricated nominal declarations do not represent tuples.

See §5.1.3/§17.35 for admitted flat destructuring and binding initialization; admitted nested tuple values do not admit nested patterns. A zero-payload Unit field does not widen ordinary Unit formal or generic-argument domains.

A tuple satisfies `Sendable`, `Equal` or `Comparable` when each member satisfies the corresponding constraint (§9.2). Wrapping a view or noncopyable field inherits its borrowing, copying, and escape restrictions without granting ordinary-generic or cross-execution permissions. The first owned implementation must support currently admitted storable fields, strings, arrays, Atomic handles, and nested tuples. Unsupported view/resource combinations reject explicitly and remain obligations of §2.4/§2.14. The current parser represents at most 255 type fields: 256 requires an explicit bounded rejection, never truncation or acceptance of a different type. This temporary implementation bound is not a permanent language restriction.

#### Worked Examples

<!-- xr-source:example 003-2-type-system-example-019 -->
```xray @run
fn main() {
    var pair = (1, "hello")
    print(pair[0])   // prints 1
    print(pair[1])   // prints hello
    var (a, b) = pair    // destructuring
    print(a)        // prints 1
    print(b)        // prints hello
}

main()
```
```output
1
hello
1
hello
```
<!-- /xr-source -->

### 2.8 Type Aliases

<!-- xr-source:example types-alias -->
```xray @check
type Result = i64 | string
type Mapper = fn(i64) -> i64
struct Point { x: f64; y: f64 }
type Position = Point
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U
```
<!-- /xr-source -->

Aliases are **purely syntactic** equivalences; they do not introduce new types,
runtime metadata, or AOT branches. A generic alias is substituted at its use
site:

<!-- xr-source:example 003-2-type-system-example-021 -->
```xray @check
type Pair<T> = (T, T)
type Mapper2<T, U> = fn(T) -> U

var p: Pair<i64> = (1, 2)                 // equivalent to (i64, i64)
var f: Mapper2<i64, string> = (n) => string(n)
```
<!-- /xr-source -->

Generic alias parameters are a name list only (`<T, U>`); constraints are not
part of type-alias syntax. Put constraints on the generic function, class /
struct / enum / interface that uses the alias. Aliases may be forward
referenced, but cyclic aliases, including recursive tuple aliases, are compile
errors.

**Function-type syntax.** A function type is led by `fn`, written
`fn(T1, T2) -> R`; parameters may carry a `ref` / `move` mode (e.g.
`fn(ref i64) -> i64`). When the return is `unit` the arrow segment is omitted,
written `fn(T)` / `fn()` — an explicit `-> ()` is **not** allowed in type
position. This is a deliberate asymmetry with the declaration position, where
both `fn f() -> ()` and `fn f()` are valid (§5.2); a type appears in dense
inline positions (parameters, generic arguments, container elements) and keeps
a single spelling. A bare `(` in type position is only a tuple or a grouping,
matching the expression side and §2.7 — a comma makes a tuple, `(T)` groups — so
a nullable function type is written directly as `(fn() -> i64)?`. `CFn<...>`
uses the same `fn` spelling (`CFn<fn(A, B) -> R>`, see §3.12).

An ordinary Xray `sendable fn` value can cross Task boundaries. Its captures must be immutable and Sendable, and it cannot be a `main fn` or a `pinned fn`. Write `suspend sendable fn` when a call of it can suspend, and `escaping suspend sendable fn` for a connection handler that a server keeps. Foreign C function pointers retain the synchronous invocation requirements of §3.12.

**Suspension in function types**

A function type is synchronous unless it says otherwise: calling a value of type `fn(T1, T2) throws(E) -> R` never suspends. Write `suspend fn(T1, T2) throws(E) -> R` when a call can suspend. `suspend` stands after `escaping` and before `sendable`, `main`, `pinned` and `fn`. It is a contextual keyword, recognized only before the `fn` of a function type or of a method declaration (§5.2.11), without crossing an ungrouped statement line boundary. It is an ordinary name elsewhere. It belongs to the identity of the function type, independently of `throws(E)`, and survives aliases, nullable types and nesting.

- A `fn` value may stand where a `suspend fn` is wanted, but not the reverse (`E0352`). When a function reference or a function literal stands where a `fn` is wanted, the compiler checks that it never suspends. Otherwise it reports `E0385` and lists the calls from that function to the cause.
- Fields, elements, results, `escaping` parameters, type arguments, module variables, local variables with a written type, and the parameters of interface methods and of functions without a body go by the type that is written. A module variable without a written type, a member of a tuple, an element of an array or Map literal and a local variable that a `ref` refers to are synchronous `fn` values. Any other local variable without a written type follows the functions that it holds.
- A non-escaping parameter of a function, method or function literal whose type is itself a function type without `sendable` never carries `suspend` (`E0374`). The body decides: a function that calls the parameter suspends when its argument does; a function that puts it where a `fn` is wanted needs an argument that never suspends, and a call that breaks this is reported there as `E0385`; a function that does not use it asks for nothing. The result is part of the function summary and of the module interface. A `suspend` that comes from an alias has no effect on such a parameter.
- When a function reference is used as a value, its own function parameters go by the second rule: they are synchronous unless the type of the place says `suspend fn`.
- A `CFn` never suspends.

A function type may also carry the contextual prefix `pinned` or `main`, as in `pinned fn() -> T` and `main fn()`, for the thread that the function value asks for; §5.2.11 has the rules. At most one of them is written, after `suspend`. A `pinned` function value converts only to a `pinned` or `main` function type, and a `main` function value only to a `main` one. A `CFn` callback cannot ask for a thread.

**Function parameter invocation lifetime**

Function-typed parameters are non-escaping by default, and so are nullable ones, `callback: (fn(...))?`. Parameters inside function types follow the same rule. A parameter retained across its invocation is written `callback: escaping fn(...)`, or `callback: (escaping fn(...))?` when it may be null. `escaping` precedes the qualified function type, and only where the parameter is that function itself. A function in a variable, a field, an element, a result, a `ref` parameter or a rest parameter can always be kept, and `escaping` in these places is an error. Where no function type follows, it is an ordinary name.

- A non-escaping parameter can be called, forwarded to another non-escaping parameter, bound to a local constant or variable, selected by a conditional expression, and captured by a non-escaping local closure. A nullable one can also be compared with `null`, narrowed and unwrapped. Aliases, conditional values, unwrapped functions and capturing closures preserve its restriction.
- Non-escaping values cannot enter fields, arrays, Map, Set, aggregates or module storage, leave through a return, be captured by an escaping closure, reach an `escaping` parameter, or be written into a `ref` referent. Local binding and assignment preserve the restriction.
- Non-escaping values cannot be ordinary generic `T` values, or arguments or captures of `go`, Task or generators. Structured joining preserves this boundary. Monomorphization preserves the storable contract of an original `T` parameter.
- Function types in fields, ordinary local storage, collections and results retain their escaping rules. Values in the variable referred to by `ref fn(...)` retain their existing storable rules.
- The suspension summary of a function comes from its body: whether it suspends by itself, and which non-escaping function parameters it calls. Each call substitutes its own arguments. Recursive forwarding retains parameter dependencies. Whether a function allocates has a summary of the same form. The promises of `@strict(suspend)` and `@strict(alloc)` (§5.2.11) must hold for every argument that the signature allows.
- A non-escaping closure may capture loans such as Slice and `ref`. A closure retaining a loan cannot escape, and violations report `E0383`. Borrow origin, lifetime and exclusive-access checks continue to apply.
- Overrides, interface implementations and function-type matching require exact equality of each function parameter's `escaping` flag.
- A non-escaping parameter crossing its invocation reports `E0398` at the offending use with the parameter name, destination and a suggested `escaping fn(...)` or `(escaping fn(...))?` declaration. `throws` remains declared in the signature and is not inferred from callback arguments.

<!-- xr-source:example types-nonescaping-parameters -->
```xray @check
fn apply(callback: fn() -> i64) -> i64 {
    const thunk = fn() -> i64 { return callback() + 1 }
    return thunk()
}
fn compose(f: escaping fn(i64) -> i64, g: escaping fn(i64) -> i64) -> fn(i64) -> i64 {
    return fn(x: i64) -> i64 { return f(g(x)) }
}
```
<!-- /xr-source -->

<!-- xr-source:example types-nullable-callback -->
```xray @run
fn each(xs: Array<i64>, f: (fn(i64))?) -> i64 {
    if (f != null) { for (x in xs) { f(x) } }
    return len(xs)
}

var sum = 0
print(each([1, 2, 3], (x) => { sum += x }), sum)
print(each([4, 5], null), sum)
```
```output
3 6
2 6
```
<!-- /xr-source -->

A final READ rest is written `fn(...T) -> R`, or `fn(P, ...T) -> R` with a fixed prefix. Rest is an authentic callable type fact: the physical Array in the body does not make it equal or implicitly adaptable to `fn(Array<T>) -> R` or a fixed-arity type. Function values, generic substitution, nested types, formatting and cold-library reception retain the fact. Errors, the thread and `suspend` are still matched by their own rules; this does not introduce a C varargs ABI.

#### 2.8.1 Function Error Types and Closures

A throwing function type places `throws(E)` between its parameters and result, as in `fn(string) throws(ParseErr) -> i64`; a Unit-returning type is `fn(string) throws(ParseErr)`. Omitting the clause guarantees no business error. The error clause is part of type identity for function-value assignment, overload resolution, and interface matching. Panic is not an error type.

When parameters, parameter modes, and results meet their existing matching rules, error types are covariant by subset: a non-throwing function can be assigned to any throwing function type, and `throws(A)` can be assigned to `throws(A | B)` or `throws(Error)`. Reverse assignments reject. This adds no general parameter/result variance and performs no implicit error-payload conversion.

A fn lambda with explicit `throws(E)` first checks its body against that clause, then matches an expected type by error subset; the expected type cannot widen its explicit declaration. A closure without an explicit clause uses its expected function type, or infers its errors locally from its own body when there is no expected type. An arrow lambda cannot write the clause. An outer `try` region does not extend into a nested closure body. An `E: Error` generic parameter is inferred from call arguments: a non-throwing argument can infer `E = Never`. A call propagates the complete instantiated error bound. For example, `throws(E | IoErr)` can still raise `IoErr` when `E = Never`.

<!-- xr-source:example 003-2-type-system-example-023 -->
```xray @check
fn map<T, U, E: Error>(xs: Array<T>, f: fn(T) throws(E) -> U) throws(E) -> Array<U> {
    var out: Array<U> = []
    for (x in xs) { out.push(f(x)) }
    return out
}
```
<!-- /xr-source -->

### 2.9 Type Inference

See §7.4 for details. In summary:

<!-- xr-source:example types-inference -->
```xray @check
var x = 1               // x: i64
var y = 1.5             // y: f64
var z = "hello"         // z: string
var a = [1, 2, 3]       // a: Array<i64>
var m = {"a": 1}    // m: Map<string, i64>
struct Named { name: string }
var p = Named{name: "A"} // p: Named
var f = (x: i64) => x   // f: fn(i64) -> i64 — explicit parameter, inferred return
```
<!-- /xr-source -->

### 2.10 Type Compatibility and Conversion

#### 2.10.1 Implicit Conversion

| From | To | Allowed and condition |
|--|--|--|
| `T` | `T` | ✅ identity |
| `i8 → i16 → i32 → i64` | a wider type on the chain | ✅ lossless widening |
| `u8 → u16 → u32 → u64` | a wider type on the chain | ✅ lossless widening |
| `f32` | `f64` | ✅ lossless widening |
| Integer literal | a unique integer / floating context | ✅ direct typing; the integer target represents it, or the floating target represents it exactly |
| Typed integer | another signedness, a narrower type, or fixed-width ↔ `isize`/`usize` | ❌ explicit `as` required |
| Typed integer | any floating type | ❌ explicit `as` required |
| Typed f64 | any integer type or `f64 → f32` | ❌ explicit `as` required |
| `T` | `T?` | ✅ |
| `i64` / `f64` / `string` / `bool` / `null` | `JSON.Value` | ✅ zero-materialization JSON scalar widening |
| composite type | `JSON.Value` | ❌ `JSON.value(value)` required, and the type must satisfy `JSON.Encodable` |
| `Map<string, JSON.Value>` | `JSON.Object` | ✅ pure-alias identity |
| `null` | `T?` | ✅ |
| Subtype | Supertype (class) | ✅ |

Fixed-field types convert by nominal identity. Matching field sets grant neither an implicit conversion nor an interface implementation. Typed JSON boundaries use structs and explicit `JSON.parse<T>` / `JSON.decodeObject<T>`; schema-less data uses `JSON.Object`.

#### 2.10.2 Explicit `as`

<!-- xr-source:example types-cast -->
```xray @pending
fn cast(x: JSON.Value) {
    var n = x as i64        // throws TypeError on failure
    var m = x as i64?       // returns null on failure (safe cast)
}
```
<!-- /xr-source -->

Applies to:
- Between number types, and from a number, a `bool` or a `rune` to `string`: `expr as T`.
- Runtime checks from `JSON.Value` to scalar types: `expr as T?`; composite typed decoding uses `JSON.decode<T>` / `JSON.decodeObject<T>`.

`as` does not take a union to a member; see §2.10.3. A value of a parent class does not convert to its child.

Numeric `as` is independent of the host C compiler, optimization level, and VM/AOT backend: integer-to-integer conversion reduces modulo the target width and interprets the same bit pattern with the target signedness; integer-to-f64 and `f64 → f32` use IEEE-754 round-to-nearest, ties-to-even, overflow produces signed infinity, and NaN sign/payload are unspecified until the observable boundaries of §2.3.2; f64-to-integer truncates toward zero and panics with `E0422`, with message `numeric conversion is out of range`, for NaN, infinity, or a value outside the target range.

An integer as operand is typed independently of the target. A direct positive literal (parentheses allowed) above the i64 maximum and at most the u64 maximum retains its u64 source magnitude before reducing to the target width. `18446744073709551615 as i8` is -1; `200 as i8` still wraps explicitly rather than first range-checking the literal as i8.

`expr as T?` is for a `JSON.Value` only; it is not a numeric checked-cast form. Numeric conversions use `expr as T` and follow the deterministic rules above.

#### 2.10.3 `is` Check

<!-- xr-source:example 003-2-type-system-example-026 -->
```xray @check
struct User { name: string }

fn show(v: User | string) {
    if (v is User) {
        print(v.name)       // the compiler narrows v to User in this branch
    }
}
```
<!-- /xr-source -->

Acts only as a type guard; does not change the value.

### 2.11 typeOf / typeName / Type Enum

<!-- xr-source:example 003-2-type-system-example-027 -->
```xray @pending
var value = 42
var kind = typeOf(value)     // returns a Type enum value (represented as i64)
var name = typeName(value)   // returns the type name as a string
```
<!-- /xr-source -->

`Type` enum members:

`Type.i64`, `Type.f64`, `Type.string`, `Type.bool`, `Type.null`,
`Type.Array`, `Type.Map`, `Type.Set`, `Type.Channel`,
`Type.function`, `Type.class`, `Type.struct`, `Type.enum`, `Type.module`, ...

Use `typeName(value)` to obtain the concrete debug name of a value's type.

### 2.12 Metadata and Type Identity Boundary

Xray keeps only the minimal type identity layer by default:

- `typeOf(x)` returns a stable `Type` / `TypeId` for branches, `match`, and analyzer narrowing.
- `typeName(x)` returns a debug/logging type-name string and is a cold-path capability.
- See §13.3 for the current XIR closed-value subset, the Unit/null distinction and unimplemented generic/Error/static-query forms; debug names grant no additional type capability.
- Nominal type checks use `x is T`; do not compare type-name strings.
- Field, method, and constructor enumeration is not a default runtime capability. Structured metadata for serialization, inspect, RPC schema, and similar use cases is generated explicitly by `@derive(...)` or compile-time tooling.

Runtime type queries use `typeOf(value)`, `typeName(value)`, and `TypeId`. Reflection metadata is not exposed as a traversable or callable object graph.

### 2.13 Flow-Sensitive Type Narrowing

> Implementation reference: `src/hir/xhir_tree_infer_flow.inc.c` (facts and control-flow propagation), `src/xir/xxir_source_flow.inc.c` (reads with the narrowed type).

**Narrowing** tightens the **static type** of a binding at a specific control-flow position to a subtype of its declared type. Narrowed types feed member lookup, overload resolution, `match` exhaustiveness, and **code generation**, so narrowing is **semantics**, not a diagnostic optimization: for the same program the VM and AOT backends must compute identical narrowing results.

Rules `N-1` … `N-13` in this section are normative. Each has a conformance case under `tests/compile_errors/narrowing/` or `tests/regression/16_narrowing/`.

#### 2.13.1 Narrowable Subjects

**N-1** Only **simple bindings** narrow, named by a bare identifier: local `var` / `const` bindings, parameters, and a top-level `const` of the current module. A top-level `var` never narrows, because any called function can assign it. A `const` imported from another module never narrows; extract a local binding (N-3) when one is needed.

**N-2** The following positions **never narrow**, even after a null check or an `is` check: field access `p.f`, `this.f`, index `a[i]`, tuple component `t[0]`, call results `f()`, and any other non-identifier expression. A check on such a position determines the type of the check expression itself only; it does not affect later accesses spelled the same way.

> Rationale: only a simple binding has all of its write sites statically enumerable; a top-level `const` has none after its initialization. Fields and elements can change through an alias, another coroutine, or a method call; narrowing them would require place equivalence plus alias invalidation analysis, whose cost and uncertainty exceed the benefit.

**N-3** To get flow sensitivity for a non-narrowable position, extract a local binding first:

<!-- xr-source:example narrowing-extract-binding -->
```xray @check
class Address { city: string
    init(city: string) { this.city = city } }
class User { address: Address?
    init(address: Address?) { this.address = address } }

fn show(u: User) {
    var addr = u.address          // extract into a simple binding
    if (addr != null) {
        print(addr.city)          // OK: addr is narrowed to Address
    }
}
```
<!-- /xr-source -->

#### 2.13.2 Facts and Operators

**N-4** A condition expression produces **facts** in two directions: a true fact and a false fact. The table below is the complete list; forms not listed produce no facts in either direction. `x` is a narrowable subject (N-1); `e` is any condition expression.

| Condition form | True branch | False branch |
|--|--|--|
| `x: bool` | no type-narrowing fact | no type-narrowing fact |
| `!e` | false fact of `e` | true fact of `e` |
| `(e)` | true fact of `e` | false fact of `e` |
| `x == null` / `null == x` | keep only `null` | remove `null` |
| `x != null` / `null != x` | remove `null` | keep only `null` |
| `x is T` | intersect with `T` | remove the part intersecting `T` |
| `typeOf(x) == Type.K` | keep members of kind `K` | remove members of kind `K` |
| `typeOf(x) != Type.K` | remove members of kind `K` | keep members of kind `K` |
| `e1 && e2` | true facts of `e1` then `e2` | no fact |
| `e1 \|\| e2` | no fact | false facts of `e1` then `e2` |

**N-5 (short-circuit inheritance)** In `e1 && e2`, `e2` is analyzed under the true fact of `e1`; in `e1 || e2`, `e2` is analyzed under the false fact of `e1`. Because `T?` cannot be used directly as a condition (§2.5), this rule makes the two forms below the standard way to work with nullable values:

<!-- xr-source:example narrowing-short-circuit -->
```xray @check
fn check(a: string?) -> bool {
    if (a != null && len(a) > 0) { return true }     // e2 analyzed with a: string
    if (a == null || len(a) == 0) { return false }   // e2 analyzed with a: string
    return true
}
```
<!-- /xr-source -->

**N-6 (intersection semantics)** True direction of `x is T`: when the declared type is a union, keep the members that intersect `T` (none → `Never`); otherwise the result is `T` when the two intersect and `Never` when they do not. The false direction symmetrically removes the intersecting part. `x is T` treats primitive types, named types, and generic instances alike.

#### 2.13.3 Propagation

**N-7** Facts take effect in: the then / else body of `if`, both arms of a conditional expression `c ? a : b`, the loop-body entry and the code after `while` / `for` (false fact), the right operand of `&&` / `||`, and the code following `assert(c)`.

**N-8 (early exit)** When a branch necessarily terminates (`return` / `throw` / `break` / `continue`), the code after it inherits the opposite-direction fact:

<!-- xr-source:example narrowing-early-return -->
```xray @check
fn nameLen(s: string?) -> i64 {
    if (s == null) { return 0 }
    return len(s)                 // s is narrowed to string here
}
```
<!-- /xr-source -->

**N-9 (join)** The type at a join point is the union of the types on all predecessor paths; unreachable predecessors contribute `Never` and are absorbed by the union.

**N-10 (loops)** The type at a loop header is the union of the entry edge and every back edge. A back edge that assigns the binding contributes the assigned expression's type; a back edge that reaches the header **without** an assignment leaves the value unchanged and contributes nothing to the union. An assignment inside the loop body therefore makes the next iteration re-derive the condition narrowing from the joined type, while a narrowing established before the loop survives a body that never writes the binding:

<!-- xr-source:example narrowing-loop -->
```xray @check
fn drain(first: string?) {
    var cur = first
    while (cur != null) {         // cur is string at loop-body entry
        print(cur)
        cur = null                // back edge contributes null; header re-joins
    }
}
```
<!-- /xr-source -->

#### 2.13.4 Invalidation

**N-11** Narrowing is invalidated by:

1. **assignment** / compound assignment / `++` / `--`: the static type resets to the static type of the assigned expression;
2. the binding itself being passed as a `ref` argument: resets to the declared type. `ref x!`, `ref x.f`, and `ref x[i]` lend only a part of `x` and leave its narrowing in place;
3. after successful consumption of `x`: the binding becomes unusable (§2.14.5);
4. being **assigned inside any closure body**: the binding does not narrow anywhere in the body of the function that declares it, because when the closure runs is unknowable. The rule does not depend on where the closure appears — one written after the narrowing site suppresses it just the same. The diagnostic names this cause; the fix is a fresh binding that is never written. Inside a closure that **captures** the binding, it depends on who can write it while the closure runs (a `defer` block belongs to the function it stands in):
   - a function body **other than** the declaring function and this closure assigns it: the binding does not narrow, because any call may run that body;
   - the declaring function itself assigns it: narrowing is unaffected, because that function waits at its call until the closure returns. When either of the two is a generator the binding does not narrow, because a generator stops at each `yield` and lets the other one go on;
   - only this closure assigns it: the binding narrows, but only up to the next operation that may run a function of the program, because that operation may enter this closure once more. These operations are a call (methods of built-in types and the `Set` constructor included; built-in functions that run no function of the program, such as `print`, `len` and `assert`, and constructors of the other built-in types excepted), `await`, `yield`, `select`, a task `scope`, a struct literal that runs initial values of fields, `for-in` over an iterator or a receiver, a Map literal and reading or writing a Map whose keys have a user-defined type, and leaving a block whose `defer` blocks contain such an operation;
5. apart from the captured bindings of item 4, an ordinary function call does **not** invalidate narrowing — N-1 / N-2 guarantee that no other narrowable subject can be written by a callee.

**N-11.1 (function-body boundary)** Every function body — named function, method, or closure — owns its flow graph: facts from the enclosing body do **not** enter a closure body, and facts inside a closure do not escape it. Re-check inside the closure when narrowing is needed there.

**N-11.2 (`defer` bodies)** A `defer` body runs when its scope ends, so it keeps only the facts that are known where it is registered and still hold then: a `const` binding, and a parameter that nothing in the function writes, stay narrowed; a `var` does not. Facts inside the body do not escape it.

<!-- xr-source:example narrowing-invalidation -->
```xray @check
fn f(input: string?) {
    var a = input
    if (a != null) {
        print(len(a))             // OK
        a = null                  // assignment invalidates the narrowing
        print(a ?? "")            // must be unwrapped again
    }
}
```
<!-- /xr-source -->

#### 2.13.5 Narrowing and Null Diagnostics

**N-12** When the static type of a receiver can still be `null` (including a type that is always `null`), member access, indexing, calls, arithmetic, `len()`, and iteration all report `E0379` (`XR_ERR_ANALYZE_POSSIBLY_NULL`); see §18.2. Three exceptions: `==` / `!=`, which is how narrowing starts; `&&` / `||`, whose operands are checked as conditions; and **string concatenation** — when either side of `+` is a `string`, a null operand renders as `"null"` per §2.5.

**N-13** There are exactly three unwrapping forms, each independent of N-4:

- `x!`: takes the exact element type and value from one outer Optional layer; outer absence produces a null-unwrap panic, which is **not** undefined behavior. It does not recursively unwrap an Optional element;
- `x ?? d`: inspects only the outer layer, taking its payload when present and evaluating d only when absent. Its result is checked under the expected context and ordinary type rules without flattening an Optional payload;
- `x?.f`: optional chaining with **whole-chain short-circuit**; the optional access adds one Optional layer around its result and preserves any Optional already in that result (§3.6).
### 2.14 Values, Identity, and Borrows

This section defines language contracts determined by declared types, parameter modes, and intraprocedural dataflow. Layout, reference counting, and COW are implementation mechanisms and must not change source legality. Built→Checked checks these rules; specialization operates on Checked and is rechecked before Lowered selects concrete copy, detachment, and release operations. See §17 for implementation qualification of complete declaration families. Freezing a specification is not completion of its implementation.

#### 2.14.1 Logical values and identity boundaries

Array / Map / Set / string, copyable structs, enums, tuples, and anonymous records copy by value. A copy is a distinct logical value. Implementations may share immutable storage or use COW, but mutation of value-semantic components through one copy must not change another. An Array returned by a call obeys the same contract; callers need not inspect the callee body to prove storage uniqueness.

`copy x` makes its value where it is evaluated: every Array / Map / Set in the result has storage of its own, however deep it lies. Its time and memory grow with the data, and the first write afterwards copies nothing. Strings never change and may still be shared, and class instances, channels and other values with an identity stay the same ones. A snapshot taken with `=` is the opposite: taking it does not depend on the amount of data, and the two values part at the first write.

Class instances and synchronized objects have identity. A copied reference still names the same object; recursive aggregate copying stops at that boundary. Copying an Array of class elements therefore does not copy the class objects. Object-state mutation may be visible through other references, while replacing an Array element affects only that array's logical value.

`const` fixes the binding and its value-semantic components, not the entire reachable graph. `const xs = [Counter()]` prevents replacing or appending array elements through `xs` but does not freeze Counter's identity state. When the path of a write or a `ref` goes through an object, whether it may change is decided from that object's field on, so `xs[0].log.push(x)` is allowed. Object methods and synchronized APIs retain their own contracts. Sharing across execution boundaries depends on the complete type's Sendable property; neither `const` nor atomic reference counting proves it.

#### 2.14.2 Initialization, permissions, and borrow facts

At each program point the following must be proved separately:

| Fact | Required condition |
|--|--|
| Initialization and consumption state | A read requires complete initialization; operations needing ownership cannot use a consumed or possibly consumed value |
| Place permission | A write requires a writable destination; READ parameters and the value-semantic components of `const` cannot be written directly |
| Value and declaration contract | Type, copy or consumption capability, parameter mode, storage, and return permissions satisfy the declaration |
| Active borrows | Access does not conflict with a live shared or exclusive borrow, whose source and lifetime remain valid |

Initialization and consumption are control-flow facts, permissions come from bindings and declarations, and borrows protect specific places and necessary paths. These proofs cannot substitute for each other. Missing a required proof is an error, but uniqueness of an Array backing store is not a language admission condition for ordinary assignment, saving a copy, returning, or mutation. An Array variable without an initializer starts as an empty array (§5.1.1).

#### 2.14.3 Ordinary copies and storage sharing

A binding that owns a value gives logical copies without a word, except that a type declared `move` has no copies at all (§5.4.3): `var b = a`, returning an Array of the function itself, and storing it in another permitted container or aggregate. They do not create a language-level alias to the source array's mutable storage, do not permanently mark its binding `ESCAPED`, and do not require other copies to die before the source can be mutated. Backing-store uniqueness may only optimize away detachment or copying.

<!-- xr-source:example 003-2-type-system-example-033 -->
```xray @run
var a = [1, 2, 3]
var b = a
const snapshot = a
b[0] = 9
a.push(a[0])                 // evaluate arguments before exclusive receiver access
print(snapshot[0])          // 1
print(len(snapshot))        // 3
print(b[0])                 // 9
print(len(a))               // 4
```
```output
1
3
9
4
```
<!-- /xr-source -->

When a conditional expression, `match` or `??` supplies a value to keep, each possible result is checked at its own source and with its own type. The rules for borrows, unique values and large copies apply to each arm even when the result is a union.

**Keeping a borrowed container takes a word.** What a function reads through an ordinary or `ref` parameter, a receiver or a `ref` name belongs to somebody else, and so do its fields, elements, loop variables, pattern bindings, view elements and the result of `map.get(key)`. When such a value has an Array / Map / Set / `JSON.Value` in it (also inside a struct, an enum, a tuple or a nullable value, and also as the value of a type parameter), giving it a new name, returning it, storing it in a variable, a field, an element or a new value, handing it to a task, a thread or a `provide`, and using it in an escaping function value (a closure, or a method taken as a value) must say what is meant, or report `E0383`:

| Form | Meaning |
|--|--|
| `const name = ref x` | Use it in place, without a copy (§5.1.4) |
| `copy x` | A value of its own |
| a parameter declared `move` | The caller gives its value away, and the function owns it (§5.2.4) |

Numbers, bool, string, function values, class references and aggregates of only these that take no more than 128 bytes can be kept directly. An object owns its fields: reading `store.items` gives a snapshot without a word. The caller owns what a function, a method or a computed property returns. The `..rest` of an array pattern is a new array, and only its elements are borrowed.

<!-- xr-source:example types-lent-container -->
```xray @error=E0383
fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = xs             // error: xs is borrowed; write copy xs
    result.sort()
    return result
}

print(sorted([2, 1]))
```
<!-- /xr-source -->

<!-- xr-source:example types-lent-container-kept -->
```xray @run
class Store {
    items: Array<i64>
    init(items: move Array<i64>) { this.items = items }   // takes the caller's array over
}

fn sorted(xs: Array<i64>) -> Array<i64> {
    var result = copy xs        // a value of its own
    result.sort()
    return result
}

fn total(rows: Array<Array<i64>>) -> i64 {
    var sum = 0
    for (row in rows) {
        const cells = ref row   // used in place, not copied
        for (cell in cells) { sum += cell }
    }
    return sum
}

fn main() {
    const xs = [2, 1]
    const same = xs             // main owns xs, so no word is needed
    print(sorted(xs), same, total([xs, [3]]), Store(copy xs).items)
}

main()
```
```output
[1, 2] [2, 1] 6 [2, 1]
```
<!-- /xr-source -->

**A large value is kept with a word.** Each copy moves all the bytes that the value itself takes, so a value of more than **128 bytes** never gets a second one without a word. When a name, a field, an element, a pattern binding or `map.get(key)` has such a value already, giving it another name, storing it in a variable, a field, an element or a new value, taking it apart, and handing it to a `move` parameter, a task, `provide` or `yield` say what is meant. A borrowed one cannot simply be returned or used by an escaping closure either. Anything else is `E0330`:

| Form | Meaning |
|--|--|
| `const name = ref x` | use it in place, without a copy (§5.1.4) |
| `move x` | give the variable of this function away |
| `copy x` | get a value of its own |
| `Grid{...x}` | get one field by field, possibly with some fields changed. Container fields are snapshots |

Reading a field or an element, changing the value in place, passing it to an ordinary or a `ref` parameter, returning a variable of the function itself, and using a literal or the result of a constructor or a call directly are not limited by this rule. A borrowed value that also has a container is still `E0383`, as above.

The bytes are counted with this table. It is a rule of the language, the same on every target, and says nothing about how the compiler lays a value out:

| Type | Size in bytes |
|--|--|
| `bool`, `i8`, `u8` | 1 |
| `i16`, `u16` | 2 |
| `i32`, `u32`, `f32`, `rune` | 4 |
| `i64`, `u64`, `isize`, `usize`, `f64` | 8 |
| `[T; n]` | `n` times `T` |
| struct, tuple | the sum of all fields, private ones included, without the gaps that alignment leaves. A struct with `align(n)` is rounded up to a multiple of `n` |
| enum, union, `T?` | the largest case plus 1 |
| any other type, such as string, a container, a class, an interface, a function value, a channel or a task | 8, without what it refers to |

<!-- xr-source:example types-large-value -->
```xray @error=E0330
struct Grid { cells: [i64; 17] }

fn main() {
    var a = Grid{cells: [1; 17]}
    const b = a                 // error: 136 bytes; write ref a, move a or copy a
    a.cells[0] = 5
    print(b.cells[0])
}

main()
```
<!-- /xr-source -->

<!-- xr-source:example types-large-value-kept -->
```xray @run
struct Grid { cells: [i64; 17] }

fn sum(grid: Grid) -> i64 {    // an ordinary parameter only borrows
    var total = 0
    for (i in 0..len(grid.cells)) { total += grid.cells[i] }
    return total
}

fn main() {
    var a = Grid{cells: [1; 17]}
    const view = ref a          // used in place
    print(sum(view), view.cells[3])
    const b = copy a            // a second one
    a.cells[0] = 5
    const c = Grid{...a}        // a second one as well
    const d = move a            // a is gone from here on
    print(b.cells[0], c.cells[0], sum(d))
}

main()
```
```output
17 1
1 5 21
```
<!-- /xr-source -->

A copy must acquire independently releasable result ownership; failure must not publish a partially initialized result. Self-assignment and reading an element before replacing or appending it must preserve this responsibility, without double release or access to freed storage caused by physical sharing. Evaluation follows §3.0 E2/E5. Copy or automatic-move optimizations must not change the established order of errors, destruction, or external side effects.

#### 2.14.4 Place borrows and captures

A `ref` parameter, and a `var` name declared with `ref` (§5.1.4), is an exclusive writable place borrow; a `const` name declared with `ref` is a shared read-only one. E2 evaluates the receiver and all arguments before establishing the `ref` borrow and entering the callee. Conflicting access through another path is forbidden while it is live. The same rules hold for a container that a reading parameter borrows, from the evaluation of that argument on. When a call lends a module-level `var`, a variable that a closure captures, or part of one, neither the callee nor any function it calls, creates, dispatches to or iterates, nor any function value it receives and may invoke, may read or write that binding by name; a call whose executed code cannot be fully determined is rejected as well. A generator that is given up at a `yield` runs its registered cleanups (§3.16.3). A function counts as running them wherever it ends an Iterator: by writing over it, at the end of a scope, or by removing it from a container. What is written through a `ref` parameter is in its place before the old contents end. So if the function does not use the parameter afterwards, the cleanups of the old contents may use that same place. Assignment still follows E5: location subexpressions, index, right-hand side, then storage. COW implementation does not change that order.

While a class field is lent, a function may run a function value that it received, or pass it to a function that runs it. Such a function asks something of the function that it is given: to leave this field of this class alone. The compiler derives this from the body, and it is part of the public contract of the function. Each call checks the function that it passes, and rejects one that may access the field and one that is not known (`E0382`). Objects of one class are not told apart, and a default argument counts as not known. Only a call that names the callee can check this, so a function that asks for it cannot be a function value, implement a method of an interface, or override a method that does not ask for the same. While a module variable is lent, no received function value may run. Rule 6 of §2.4.2 applies as well, which is why `each` below is marked `@strict(suspend)`.

<!-- xr-source:example types-field-lent-to-callback -->
```xray @error=E0382
class Bag {
    private items: Array<i64> = [1, 2]
    @strict(suspend)
    each(f: fn(ref i64)) {
        for (var i = 0; i < len(this.items); i++) { f(ref this.items[i]) }
    }
    clear() { this.items = [] }
}

const bag = Bag()
bag.each(fn(x: ref i64) { x += 1 })
bag.each(fn(x: ref i64) { bag.clear() })   // error: E0382
```
<!-- /xr-source -->

Every `ref` argument and `ref` receiver in one call must be pairwise non-overlapping. Same-root paths diverging into different struct or class fields at the same level are disjoint. Equal paths and prefix paths overlap. An index never proves disjointness, even between different constants: same-root paths that differ only at indices overlap, so array exchange uses `swap(i, j)`; paths that split into different fields after an index are disjoint, such as `items[0].a` and `items[1].b`. Different roots that reach the same field of one class are rejected as overlapping, because nothing proves at compile time that the objects differ; different fields are disjoint. Other different roots are disjoint. A value that a reading parameter of the same call borrows where it is may not overlap a `ref` argument either, as in `f(box, ref box)` or `JSON.set(root, path, root)`; store what is read in a `const` first.

`for (ref …)` exclusively borrows its container for the entire loop. The body cannot access the container through another path or change its length. Ordinary `for-in` preserves snapshot semantics. Overlap and conflicting access use `E0382`. Qualification of reference iteration is specified in §17.

Shared `Slice` and exclusive `MutSlice` borrows follow §2.4.2. Class-field borrows additionally retain the object, and their conflicts are decided at compile time. Sharing a backing store cannot remove these rules. Conversely, ordinary Array logical copies do not become borrows merely because they share backing storage.

Ordinary closures capture outer `var` bindings through shared cells; `const` and ordinary READ parameters of copyable non-view types are captured by value, and an escaping closure cannot use a borrowed container or a large borrowed value (§2.14.3). Shared-cell identity must not be disguised as a temporary non-escaping loan; its storage and release responsibilities remain explicit. A variable captured through a shared cell can be lent, but while the borrow is live no closure that uses it may run and nothing may suspend (§2.4.2). View captures and borrowing callbacks require the explicit contracts in §2.4.2, not guesses from a callee body or argument syntax.

#### 2.14.5 Consumption and unadmitted surfaces

A consuming parameter transfers ownership and final destruction responsibility for copyable types, including Array, as well as noncopyable resources. A method cannot take over its receiver (§5.4). The declaration determines ownership acquisition, independently of the concrete ABI. A container that exists already is handed to a consuming parameter with `move` or `copy` (§5.2.4), while a copyable value without one is passed as it is and stays usable; `move x` guarantees transfer without copying and invalidates the source binding until reinitialization. Consuming it again in a loop without reinitialization on every relevant path must be rejected. READ and `ref` parameters are borrows and cannot themselves be consumed. A rejected operation must not incorrectly mark a valid source as consumed.

Standalone `move x` accepts only an initialized local variable, local constant or consuming parameter binding of the current function; the top-level statements can also move the bindings of the entry file (§5.2.8). Fields, indexes, call results, bindings of library modules and READ/ref parameters are not valid sources, and an active borrow prevents transfer. All nontrivial values may be explicitly moved; trivial scalars are also allowed, with an optional no-benefit diagnostic. `copy array` uses prefix-expression syntax, and ordinary Array copying retains a logical copy. The general type-position `const T` form is removed and creates no type identity or conversion. See §17 for current declaration-family qualification: these language rules do not admit unfinished consumption, view or resource entry points.

The compiler may move implicitly at the last owning use on every path. Implicit movement and explicit `move` have the same observable result. Binding and temporary release timing is specified in §16.8, with current qualification in §17.

#### 2.14.6 Struct-field copying and initialization

A copyable struct copies fields according to their declared types. Array / Map / Set and other container fields preserve logical copies, string retains immutable value semantics, and class or synchronized fields copy identity references only. A struct must not be rejected merely because it contains an Array, another owned container, or a class reference. Nor may a struct with class fields be described as a wholly independent reachable graph.

Fields still satisfy ordinary storage, initialization, and copyability requirements. Views cannot enter ordinary user aggregates. A noncopyable field or payload requires its containing struct / enum to be noncopyable, with that declaration family admitted separately. §5.1.1 states which value a field takes when none is given.

### 2.15 Worked Examples

Self-contained programs that run as-is and pass `xray check` (comments show the real output).

Arrays:

<!-- xr-source:example 003-2-type-system-example-034 -->
```xray @run
fn main() {
    var nums = [1, 2, 3]
    nums.push(4)
    print(nums)          // prints [1, 2, 3, 4]
    print(len(nums))     // prints 4
    var doubled = nums.map(fn(x: i64) -> i64 { return x * 2 })
    print(doubled)       // prints [2, 4, 6, 8]
    var evens = nums.filter(fn(x: i64) -> bool { return x % 2 == 0 })
    print(evens)         // prints [2, 4]
}

main()
```
```output
[1, 2, 3, 4]
4
[2, 4, 6, 8]
[2, 4]
```
<!-- /xr-source -->

Maps and Sets:

<!-- xr-source:example types-map-set-usage -->
```xray @run
fn main() {
    var scores = {"alice": 95, "bob": 88}
    scores.set("carol", 77)
    print(scores.get("alice") ?? 0)   // prints 95
    print(len(scores))                 // prints 3

    var seen = Set<i64>()
    seen.add(1)
    seen.add(2)
    seen.add(2)
    print(len(seen))          // prints 2
    print(seen.contains(1))   // prints true
}

main()
```
```output
95
3
2
true
```
<!-- /xr-source -->



Nullable types with `??`:

<!-- xr-source:example 003-2-type-system-example-036 -->
```xray @run
fn main() {
    var name: string? = null
    print(name ?? "anonymous")   // prints anonymous
    var city: string? = "NYC"
    print(city ?? "unknown")     // prints NYC
}

main()
```
```output
anonymous
NYC
```
<!-- /xr-source -->

---

## 3. Expressions

> Implementation reference: `src/frontend/parser/xparse_expr.c`, AST node types in `src/frontend/parser/xast_types.h` such as `AST_BINARY_*` / `AST_UNARY_*` / `AST_TERNARY` / `AST_*`.

### 3.0 Evaluation Order

> Implementation reference: `src/hir/xhir_tree_expression.inc.c`, `src/xir/xxir_source_expression.inc.c`. This section defines where the sequenced-before relation of the §16.9 memory model comes from. Precedence (§3.1) fixes only the **structure** of an expression; this section fixes **when** its parts are evaluated. They are independent rules.

xray's evaluation order is **fully determined**: the language has no unspecified and no undefined evaluation order, and the VM and AOT backends must produce exactly the same sequence of side effects.

This is a requirement rather than a conservative preference. Differential testing uses "the same program is byte-identical on both backends" as its correctness criterion; the moment an order is declared unspecified, a backend divergence at that point stops being a defect and the criterion itself stops working. The `tests/diff/cases/semantics/evaluation_order/` gate enforces the agreement.

**E1 (general rule)**: expressions are evaluated **left to right, depth first**. A subexpression is fully evaluated, side effects included, before its parent expression uses its value.

**E2 (calls)**: `callee(a1, …, an)` evaluates the callee expression (the receiver for a method call) → `a1` → … → `an`, and then enters the call. Default arguments are evaluated at the call site in declaration order, after all explicit arguments.

Numbers, strings, function values and class references are taken when their turn comes. A read-only parameter borrows containers, unique values and values containing either in place. A type parameter is borrowed too unless a constraint such as `Integer`, `AtomicValue` or `Class` guarantees a direct read. `Copyable` still admits containers.

The borrow lasts from evaluation of the argument or read-only receiver until the call returns. No later argument, callee or code it runs may change that place in the meantime (`E0382`). Passing a `ref` parameter on to another `ref` parameter lends the original place for writing. Finish reading a unique value before giving it away or changing it. For a copyable value, a `const` can hold a copy made before the change. The place of a `ref` argument is found when its turn comes, and its borrow starts after every argument has been evaluated and before the callee is entered (§2.14.4).

Other operations that only read containers borrow them in the same way until their result is there: the operands of a comparison, the source of an index or of a `copy` range, and the source of a spread `...`. A value stored in a variable, a field or a new container is a value of its own, which later changes do not affect.

**E3 (binary operators)**: the left operand is fully evaluated, side effects included, before evaluation of the right operand begins. The short-circuit operators (E4) are the only exception.

**E4 (short-circuit points)**: `&&`, `||`, `??`, `?:`, `?.` and `?[` are **all** of the language's short-circuit points. No other operand is ever conditionally skipped.

**E5 (assignment)**: `place = rhs` evaluates the place's location subexpressions (receiver, or array expression → index expression) → `rhs` → the store. Place before value, as in C# and Java, and unlike Rust. An assignment is a statement and gives no value (§3.4).

**Receivers that read a container and receivers that change one**: `a[index]`, `a.get(index)` and the other reading methods borrow `a` as E2 says, so neither index nor the other arguments nor a callback may change `a`. A `ref` method or index assignment instead binds the root place once, without reading the container or establishing exclusive access yet. After every argument, or index and RHS, has been evaluated, exclusive access is established to the binding's **current value**. If an argument or the RHS rebinds the same root, mutation applies to the new value and bounds use its new length. So the `f` of `a[i] = f()` and of `a.push(f())` may change `a`, and `a.push(a[0])` is valid, because the element is taken before the change.

<!-- xr-source:example eval-order-lent-argument -->
```xray @error=E0382
fn total(list: Array<i64>, extra: i64) -> i64 {
    return list[0] + extra
}

fn grow(list: ref Array<i64>) -> i64 {
    list.push(1)
    return len(list)
}

fn main() {
    var list = [1, 2]
    const before = list
    print(total(before, grow(ref list)))    // fine: it reads before
    print(total(list, grow(ref list)))      // error: total still borrows list
}

main()
```
<!-- /xr-source -->

**E6 (compound assignment)**: `place op= rhs` is equivalent to `place = place op rhs`, **except that each subexpression of the place is evaluated exactly once**. The order is: place subexpressions → read the place → `rhs` → compute → write the place back. `x++` / `x--` are equivalent to `x += 1` / `x -= 1` and follow the same rule. The target of a compound assignment is a variable, a member or an element (see §3.4); `++` / `--` take only a variable.

**E7 (literals)**: Array, Set and tuple elements are evaluated in source order; Map and object literals are evaluated entry by entry in source order, key before value within an entry; a spread `...` is evaluated in sequence at the position where it appears.

**E8 (string interpolation)**: interpolated fragments are evaluated left to right in source order.

**E9 (match)**: the scrutinee is evaluated before any arm, exactly once. Arms are tried in source order; an `if` guard is evaluated only once its pattern has matched.

**E10 (slices and ranges)**: `a[lo:hi]` evaluates a → lo → hi; `lo..hi` and `lo..=hi` evaluate lo → hi.

**E11 (statements)**: statements are evaluated in source order. A `defer` establishes a static cleanup edge where it appears, while its outer bindings are read when cleanup executes; see §4.9 for timing.

<!-- xr-source:example eval-order-rules -->
```xray @run
fn t(tag: string, v: i64) -> i64 { print(tag); return v }
fn add(a: i64, b: i64) -> i64 { return a + b }
fn pick(tag: string) -> fn(i64, i64) -> i64 { print(tag); return add }

class Counter {
    hits: i64 = 0
}

fn mk(tag: string) -> Counter { print(tag); return Counter() }

// E2: the callee is evaluated before the arguments
var sum = pick("callee")(t("arg1", 1), t("arg2", 2))   // callee, arg1, arg2

// E5: place subexpressions are evaluated before the right-hand side
var arr = [0, 0, 0]
arr[t("index", 0)] = t("value", 5)                     // index, value

// E6: a complex receiver is evaluated exactly once
mk("receiver").hits += t("delta", 1)                   // receiver, delta
```
```output
callee
arg1
arg2
index
value
receiver
delta
```
<!-- /xr-source -->

### 3.1 Precedence and Associativity

Full precedence table (highest → lowest; operators at the same level share associativity):

| Level | Operators | Assoc. | Description |
|--|--|--|--|
| 17 | `(...)` `[...]` `.x` `?.x` `?[...]` `f()` `e!` | left | postfix: grouping, index, member, optional chain, call, force unwrap |
| 16 | prefix `-` `+` `!` `~` `move` `await` `go` `unsafe` `comptime` | right | unary prefix + coroutine/FFI/compile-time boundary operators |
| 15 | `as` `is` | left | type cast / check (`as T?` is the safe form via a nullable target type, not a separate `as?` operator) |
| 14 | `*` `/` `%` | left | multiplication / division / modulo |
| 13 | `+` `-` | left | addition / subtraction |
| 12 | `<<` `>>` | left | shifts |
| 11 | `..` `..=` | none | range: endpoints are arithmetic, so `0..n+1` is `0..(n+1)`; non-associative, `a..b..c` is a syntax error |
| 10 | `<` `<=` `>` `>=` | left | relational |
| 9 | `==` `!=` | left | equality |
| 8 | `&` | left | bitwise AND |
| 7 | `^` | left | bitwise XOR |
| 6 | `\|` | left | bitwise OR (also union types) |
| 5 | `&&` | left | logical AND (short-circuit) |
| 4 | `\|\|` | left | logical OR (short-circuit) |
| 3 | `??` | left | null coalescing |
| 2 | `? :` | right | ternary |
| 0 | `,` (only in `match` multi-value arms, argument lists, etc.) | — | not a real operator |


### 3.2 Unary Expressions

<!-- xr-source:grammar 004-3-expressions-grammar-01 -->
```ebnf
UnaryExpr ::= ('-' | '+' | '!' | '~') UnaryExpr
           |  TryExpr
           |  'copy' UnaryExpr
           |  'move' UnaryExpr
           |  'await' UnaryExpr
           |  GoExpr
           |  'unsafe' Block
           |  PostfixExpr
```
<!-- /xr-source -->

| Operator | Applicable types | Result type | Notes |
|--|--|--|--|
| `-x` | numeric | same | negation; preserves f64 NaN |
| `+x` | numeric | same | identity, almost never useful |
| `!x` | `bool` | `bool` | logical not; **rejects non-bool** (unlike JS) |
| `~x` | integer | same | bitwise complement |
`++` / `--` are **not expressions**: expression-position uses such as `var y = x++`, `f(x++)`, `a[i++]`, and `return x++` are compile errors. Statement-level increment/decrement is specified in §4.1.

#### `unsafe { }`

`unsafe { ... }` is an explicit FFI/raw-pointer boundary expression. Inside the block, xray permits calls to `extern "C"` functions and to `unsafe fn` functions (§5.2), reads/writes through `Ptr<T>` / `MutPtr<T>` foreign memory, and `deref()` calls that dereference raw pointers.

<!-- xr-source:example 004-3-expressions-example-002 -->
```xray @fragment
unsafe extern "C" {
    fn malloc(n: usize) -> MutPtr<u8>
    fn free(p: MutPtr<u8>)
}

var p = unsafe { malloc(1) }      // the final expression is the block result
unsafe {
    p[0] = 7                      // MutPtr writes must be inside unsafe
    print(p.deref())              // dereference must be inside unsafe
    free(p)                       // extern calls must be inside unsafe
}
```
<!-- /xr-source -->

`unsafe` does not change the expression's result type; in a multi-statement block, the trailing expression statement yields the block value, otherwise the result is `()`. `unsafe` also does not disable ordinary type checking: `Ptr<T>` is still read-only, and writes require `MutPtr<T>`; null pointers, bounds, lifetimes, and alignment remain the caller's responsibility.

The permission covers only code written directly in the block. A closure or a `defer { }` inside the block has a body of its own, which needs its own `unsafe { }` for these operations; so does the body of an `unsafe fn`.

#### `comptime expr` / `comptime { ... }`

`comptime` requires a closed expression or block to evaluate during compilation. Ordinary Source constructs authentic XIR through complete Built/Checked, specialization reverification and Lowered, then enters the sole bounded CTFE service. Independent ordinary Source replays and completely checks the result. Failure is a positioned compile error, with no runtime, AST-evaluator or host-execution fallback. Ordinary runtime call legality does not depend on CTFE admission.

Admitted ordinary and higher-order calls, finite recursion and loops use the same numeric/CFG kernel. The complete reachable closure includes actual Function and cleanup targets; unexecuted reachable bodies still require admission, and the promises of a function type grant no determinism. Compiler-private locals, temporary allocation, authentic refs and cleanup retain the same ownership, loan and resource checks. External mutable module state, clock/entropy/environment, file/network/process I/O, scheduling/synchronization, unknown extern and arbitrary native calls are unadmitted.

Exportable results are admitted scalars, String, Unit, Tuple, Nullable, Array and closed struct/enum data; finite recursive nominal data follows17.68. Internal Class/Function/Cell values may participate under their specific rules, but their identities or external resource handles cannot become constant results. Private-field constant replay uses authentic declaration bindings from17.67 without granting private construction authority to consumers. Type-description and derivation services do not thereby become arbitrary CTFE values or field permissions.

A known local integer such as `const k = 1` can be used directly in `pair[k]`. The expression `comptime k` establishes a separate evaluation scope, which currently cannot read an enclosing local binding. Evaluation runs no module initializer. It can read a module `const` of an integer type, bool or rune whose initial value is known at compile time. Every other module `const` and every module `var` is currently rejected. Put the required local declarations inside the same `comptime { ... }` block to require evaluation of the calculation.

<!-- xr-source:example 004-3-expressions-example-003 -->
```xray @check
fn fact(n:i64)->i64 { return n==0 ? 1 : n*fact(n-1) }
export fn run()->i64 { return comptime fact(6) }
```
<!-- /xr-source -->

Ordinary block locals, assignments, conditions and loops retain ordinary Source checking. A trailing expression statement produces the block value; an empty block or a block ending in an ordinary statement produces Unit. Return cannot jump from a comptime block into its enclosing function or substitute for its trailing expression. A block does not implicitly capture enclosing runtime locals or parameters. Comptime in a generic source scope captures no enclosing runtime values. Enclosing type parameters retain their lexical meaning. Program expressions depending on them undergo ordinary generic checking, actual specialization and the sole Lowered CTFE for each closed instance, then bind private literal providers through complete canonical keys (17.78). Already closed thunks follow17.71. Future Library instances still require complete relocation; neither one Value per syntax site nor runtime fallback represents actual instance results.

<!-- xr-source:example 004-3-expressions-example-004 -->
```xray @check
fn noop() {}
export fn run()->i64 { return comptime { comptime noop(); 42 } }
```
<!-- /xr-source -->

Steps, whole-stack depth/frame, temporary heap, logical output and type/field traversal all charge the original compiler job; returns and failures reset no cumulative quota. Infinite loops, excessive recursion and huge output deterministically refuse while preserving an empty result; the wall-clock watchdog records a separate environment failure. Admission, target/profile, complete budgets, output policy2, failure cleanup and independent replay follow the CTFE execution provisions in section17.

### 3.3 Binary Expressions

<!-- xr-source:grammar 004-3-expressions-grammar-02 -->
```ebnf
BinaryExpr ::= UnaryExpr (BinOp UnaryExpr)*
BinOp ::= '+' | '-' | '*' | '/' | '%'
       | '&' | '|' | '^' | '<<' | '>>'
       | '<' | '<=' | '>' | '>='
       | '==' | '!='
       | '&&' | '||'
       | '??'
```
<!-- /xr-source -->

#### 3.3.1 Arithmetic Operators

The table lists built-in operations. User types can declare binary `+`, `-`, `*`, `/`, `%` and unary `-` under §5.9. The compiler selects the operator by exact operand types without implicit widening. Evaluation takes the left operand first. Evaluating the right operand preserves the value already read on the left.

For a numeric literal without its own type, the operator, parameter position and exact type of the other operand determine the possible numeric types. A decimal literal considers only floating types. A single available type wins. With multiple candidates, an integer literal takes `i64` and a decimal literal takes `f64`. A missing default among multiple candidates is an error. A typed variable must match exactly. Use an explicit `as` conversion when needed.

Compound assignment `a += b` uses the result of `a + b`, which must have exactly the type of `a`. The target is located once and its value is read before evaluating `b`. The same rules apply to `-=`, `*=`, `/=` and `%=`.

| Operator | same-kind integers | same-kind floats | losslessly widenable numeric | integer×f64 | string / other |
|--|--|--|--|--|--|
| `+` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | `string + string` concatenates; other ❌ |
| `-` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `*` | original integer type | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `/` | original integer type (truncating) | original floating type | unique wider type | ❌ (explicit `as` required) | ❌ |
| `%` | original integer type | ❌ | unique wider integer type | ❌ | ❌ |

“Losslessly widenable” means only a same-signed integer chain or `f32 → f64`. A direct numeric literal may acquire the unique context of the other already-typed operand; two already-typed operands never use C-style usual arithmetic conversions.

An operand made of literals only has no type of its own. Such an operand is built from numeric literals through parentheses, unary `-` and `~`, arithmetic and bitwise operations, the left operand of a shift, or a conditional whose two arms are both of this kind. When the other operand has a type of its own, every literal in it takes that type and the whole operand is computed in that type; neither the form of the other operand nor the type expected outside the operation changes this. With `a` of type `i32`, for example, `a * (1 + 2)` and `-a * (1 + 2)` are both computed in `i32`. Only when both operands are made of literals do they use the outer numeric context, and the default type without one. Conditions and shift counts inside are typed on their own, and evaluation still runs from left to right.

**Special semantics**:
- `i64 / 0` → throws `XR_ERR_DIV_BY_ZERO` (E0420) at runtime.
- `i64 % 0` → throws `XR_ERR_MOD_BY_ZERO` (E0421) at runtime.
- Division whose result type is `f64`/`f32` follows IEEE-754: `1.0 / 0.0` produces `+inf`, `-1.0 / 0.0` produces `-inf`, and `0.0 / 0.0` produces `NaN`; use `math.isNaN(x)` to test for NaN.
- `%` accepts integer operands only; modulo of an f64 (e.g. `5.0 % 2.0`) is the compile error `E0324`.
- Integer overflow: see §2.3.1.
- `string + string` concatenation takes O(n) time. See §14.15 for repeated appends and joining existing parts.
- `rune` is an independent Unicode scalar type and does not participate in arithmetic; use `i64(c)` explicitly when the code point is needed.

#### 3.3.2 Bitwise Operators

`&` `|` `^` `~` `<<` `>>`

- Apply only to integer types.
- Shift counts for every fixed-width integer are taken modulo 64, including negative counts. The result keeps the left operand's type: narrow left shifts truncate to that width; right shifts by an effective count at least that width produce zero or -1 for signed negative values. For example, a u8 value of 1 shifted left by 8 is 0, and shifted left by 64 is 1.
- `>>` is an **arithmetic right shift** (preserves the sign bit). For unsigned shifts, use the corresponding exact type (`u8`, `u16`, `u32`, or `u64`).
- `bool` does not participate in bitwise operations (use `&&` `||`).
- `rune` does not participate in bitwise operations; use `i64(c)` explicitly when the code point is needed.

#### 3.3.3 Comparison Operators

| Operator | Semantics |
|--|--|
| `==` | Value equality. Numeric operands must have the same type or a unique lossless common type. Mixing integers and floats or integers of different signedness requires an explicit conversion. Strings compare by content. A user type can declare `operator ==` or derive `Eq` (§5.9). |
| `!=` | inverse of `==` |
| `<` `<=` `>` `>=` | Numbers, strings and types satisfying `Comparable` support ordering (§9.2). |

**Difference vs. JS / C**: xray's `==` does not perform string↔number conversion, integer↔f64 promotion, or implicit signedness changes.

For a user type, both operands must have exactly the same type, including its arguments. Evaluate the left operand first and then the right, each once. Keep the original left value even when the arguments change places or the right operand changes the variable read on the left. `a != b` negates `a == b`, and `a > b` computes `b < a`. For a hand-written `<`, `a <= b` means `!(b < a)` and `a >= b` means `!(a < b)`.

`==` and `expectEqual` use IEEE equality for floating-point values. NaN is unequal to every value and signed zeros compare equal. All four ordering comparisons involving NaN are false. Collection lookup and sorting have separate rules for NaN (§9.2, §14.7).

Tuples compare member by member. Equality requires every pair to compare equal. The first unequal pair determines the order, and no later pair is compared. If that pair is unordered, `<`, `>`, `<=` and `>=` are all `false`. When all members compare equal, `<=` and `>=` are `true`. Derived comparisons follow the same rule (§5.9).

When both operands are tuple literals, evaluate every member of the left operand from left to right, then every member of the right operand in the same order, before comparing. The comparison borrows the members without constructing tuples or copying arrays. Noncopyable members can be compared this way.

#### 3.3.4 Logical Operators

`&&` `||`:

- Both operands **must** be `bool` (checked at compile time).
- Short-circuit evaluation: `false && X` does not evaluate `X`; `true || X` does not evaluate `X`.
- Result type is `bool` (unlike JS, which returns one of the operands).
- **Narrowing inheritance (§2.13 N-5)**: in `e1 && e2`, `e2` is analyzed under the true fact of `e1`; in `e1 || e2`, `e2` is analyzed under the false fact of `e1`. Since `T?` cannot be used directly as a condition, `a != null && a.f` and `a == null || a.f` are the standard forms for nullable values.

#### 3.3.5 Null Coalescing `??`

<!-- xr-source:example expr-null-coalesce -->
```xray @check
var nullable_expr: i64? = null
var default_value = 5
var v = nullable_expr ?? default_value
```
<!-- /xr-source -->

- Returns `default_value` when `nullable_expr` is `null`; otherwise returns `nullable_expr` itself.
- **Short-circuit**: `default_value` is evaluated only when the left side is null.
- Type inference: if `nullable_expr: T?` and `default_value: T`, the result type is `T` (non-null).
- Applies only to nullable types; using `??` on a non-null `T` is a compile warning/error.

### 3.4 Assignment and Compound Assignment

<!-- xr-source:grammar 004-3-expressions-grammar-03 -->
```ebnf
Assignment ::= AssignLValue '=' Expression
            |  AssignLValue CompoundOp Expression
            |  '(' TupleAssignTarget ',' (TupleAssignTarget (',' TupleAssignTarget)* ','?)? ')' '=' Expression
AssignLValue ::= Identifier | MemberAccess | IndexAccess
TupleAssignTarget ::= Identifier | '_'
CompoundOp   ::= '+=' | '-=' | '*=' | '/=' | '%='
               | '&=' | '|=' | '^=' | '<<=' | '>>='
```
<!-- /xr-source -->

**Semantics**:
- **A1 (an assignment is a statement)** An assignment or compound assignment stores once and gives no value; parentheses do not make it an expression. It may stand by itself, be the initializer or the step of a `for`, or be the body of a `match` arm when the value of that `match` is not used. Every other position is a compile error (`E0207`): the chain `a = b = c`, the initial value `var n = (a += 3)`, `return (a = b)`, the condition `if (ok = true)`, the argument `f((n = 1))`, the returned expression of a closure `(x) => n = x`, and an arm that has to give the value of its `match`. Two names take one value in two statements: `b = make()`, then `a = b`.
- **A2 (order of the store)** An Array assignment saves a logical copy. All fallible ownership acquisition precedes the store commit; the replaced value is released afterwards. Failure does not undo earlier right-hand side effects.
- `x op= y` is equivalent to `x = x op y`, but each subexpression of `x` is evaluated exactly once (important: `obj.f += 1` does not call `f`'s getter twice, and `mk().f += 1` calls `mk()` once). For the full ordering see §3.0 E6.
- **An element as the target of a compound assignment**: `a[i] op= v` and `m[k] op= v` evaluate the container expression and the index once each, then read the element, then evaluate `v`. An index out of range or a missing key panics at the read, before `v` is evaluated; `m[k] += 1` does not create a missing key. The write is that of `a[i] = r`: it applies to the binding's **current value** and checks the bounds again. The result must have exactly the element type, without implicit narrowing; a nullable element must first be known not to be null. The same rule covers the elements of an `Array`, a `Map`, a fixed array and a `MutSlice`. Tuple elements are immutable (`E0373`), and neither an element of a read-only `Slice` nor a byte of a string can be the target.
- Cannot assign to a `const` (compile error `E0353`).
- Flat Tuple destructuring assignment is a statement, for example `(a, b) = (b, a)`. Every non-`_` target must be an initialized, writable, distinct identifier; no new name is declared. Evaluate the RHS once; it must have the exact Tuple arity and each stored field must have exactly its target binding type. Project all fields before any target write, then store through ordinary assignment in source target order. `_` receives and discards its field without creating a binding. Ordinary value ownership and release rules apply; no additional runtime transaction rollback is promised across the stores.
- This assignment subset rejects Array, object, rest, nested and member/index targets. Ordinary single-target member/index assignment is unchanged. Keep the trailing comma for a singleton target, for example `(a,) = (1,)`.


**Special cases**:
- An ordinary read parameter permits reading a value and saving a copyable one; one with a container in it is saved with `copy` (§2.14.3). It does not permit modifying that value through the parameter. A class reference may still invoke methods that change the referenced identity. `ref` grants exclusive writable access to a place; a declared `move` parameter transfers ownership of a noncopyable resource.
- Array/Map elements: `a[i] = v` calls the built-in setter; user types cannot define indexing.

### 3.5 Ternary `? :`

<!-- xr-source:grammar 004-3-expressions-grammar-04 -->
```ebnf
TernaryExpr ::= NullCoalesceExpr ('?' Expression ':' Expression)?
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-006 -->
```xray @check
var a = 3
var b = 5
var max = a > b ? a : b
```
<!-- /xr-source -->

- **Right-associative**: `a ? b : c ? d : e` = `a ? b : (c ? d : e)`.
- The condition must be `bool`. The condition is evaluated once and only the selected branch executes; both branches are statically checked, including branches skipped by a constant condition.
- The two branches share a unified type (taken as the common supertype or a union). Without outer context, same-signedness integer branches are typed independently and then use the wider type, converting only on the selected path. Direct branch literals independently default to i64.
- **Narrowing (§2.13 N-7)**: the true fact of the condition applies to the then arm and the false fact to the else arm, exactly as in `if` — `a != null ? len(a) : 0` is legal.

### 3.6 Null Coalescing `??` and Optional Chaining `?.` / `?[`

See §3.3.5 (`??`) and below (`?.` / `?[`).

#### Optional chaining `?.` / `?[`

<!-- xr-source:grammar 004-3-expressions-grammar-05 -->
```ebnf
OptionalChain ::= Primary ('?.' Identifier | '?.' '(' ArgList? ')' | '?[' Expression ']')+
```
<!-- /xr-source -->

<!-- xr-source:example expr-optional-chain -->
```xray @check
struct Address { street: string }
struct User { address: Address }

fn read(user: User?, arr: Array<i64>?, callback: (fn(i64) -> i64)?) {
    var address = user?.address     // optional property access
    var item = arr?[0]              // optional index
    var value = callback?.(1)       // optional function call
    var road = user?.address.street // whole-chain short-circuit: null when user is null
}
```
<!-- /xr-source -->

**Semantics**:
- If the LHS of `?.` or `?[` is `null`, the **entire postfix chain** short-circuits to `null`; every later `.` / `[` / `(` in the chain is skipped.
- `?.` is for property access, method calls, and function calls: `obj?.prop`, `obj?.method()`, `func?.(args)`.
- `?[` is for index access: `arr?[0]`. Symmetric with regular indexing `arr[0]` — just add `?` before `[`.
- `func?.(args)` does not evaluate its arguments when the function value is `null`; it returns `null` directly.
- **Whole-chain short-circuit**: `a?.b.c.d` means "`null` when `a` is `null`, otherwise evaluate `a.b.c.d`". Every `?.` is a short-circuit point; a `.` after a short-circuit point needs no `?` and does **not** raise `E0379`, because it is evaluated only when the prefix is non-null.
- When a link itself yields a nullable value (`b: T?` in `a?.b`), continuing with `.` on that value still requires `?.`: the short-circuit covers a null LHS of `?.`, not a null result on its RHS.
- Result type: the type of the whole chain plus `?` (already-nullable types remain unchanged). §2.13 N-13.

### 3.7 Force Unwrap `!`

> Full error-handling semantics are in §8. This section only lists the expression syntax and brief semantics.

#### Force unwrap `expr!`

<!-- xr-source:example 004-3-expressions-example-008 -->
```xray @check
var nullable_int: i64? = 42
var v: i64 = nullable_int!      // panics with E0413 when null
```
<!-- /xr-source -->

Legal only when `expr` is known to be a nullable type (`T?`) at compile time; using `!` on a non-null `T` is a compile error.

When `expr` is a place, `expr!` is a place too: the value inside the nullable one. It can be changed there and lent as a `ref` argument. The check for `null` happens when the place is changed, after indices and the other arguments are evaluated, like the bounds check of an index. A narrowed name needs no `!`:

<!-- xr-source:example force-unwrap-place -->
```xray @run
fn extend(target: ref Array<i64>) { target.push(3) }

fn edit() {
    var items: Array<i64>? = [1]
    items!.push(2)              // appends in place
    extend(ref items!)          // lends the array, not the nullable binding
    if (items != null) {
        items[0] = 9            // no `!` after narrowing
        print(items)            // [9, 2, 3]
    }
}
edit()
```
```output
[9, 2, 3]
```
<!-- /xr-source -->

### 3.8 `as` / `is`

#### `is` runtime type check

<!-- xr-source:grammar 004-3-expressions-grammar-06 -->
```ebnf
IsExpr ::= UnaryExpr 'is' Type
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-009 -->
```xray @check
struct User { name: string }

fn show(v: User | string) {
    if (v is User) {
        // v is narrowed to User in this branch
        print(v.name)
    }
}
```
<!-- /xr-source -->

- Result type: `bool`.
- **Type guard**: when `v` is a simple binding, the analyzer narrows it to its intersection with `T` in the true branch and removes that intersection in the false branch, per §2.13 N-4 / N-6.
- Applies to unions, nullable values, class hierarchies, and runtime category checks on `JSON.Value`.
- **Fixed-width numeric types**: a dynamically erased value keeps only its i64 or f64 family, not its width, so `v is i32` asks whether the value is exactly representable in `i32` — the only form the erased value can answer. `is i64` / `is f64` hold for the whole family. `v as T?` uses the same predicate and yields `null` when it does not hold.

#### `as` type cast

<!-- xr-source:grammar 004-3-expressions-grammar-07 -->
```ebnf
AsExpr ::= UnaryExpr 'as' Type
        |  UnaryExpr 'as' Type '?'
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-010 -->
```xray @pending
fn cast(v: JSON.Value) {
    var n = v as i64           // throws TypeError on failure
    var m = v as i64?          // returns null on failure (the "as nullable" safe form)
}
```
<!-- /xr-source -->

| Form | Failure behavior | Use case |
|--|--|--|
| `expr as T` | a float outside the range of the integer panics with `E0422`; no other conversion fails | between number types, and from a number, a `bool` or a `rune` to `string` |
| `expr as T?` | returns `null` | reads a `JSON.Value` as a number, a `bool` or a `string` |

**Supported conversions**:
- Between numeric types: integer-to-integer reduces modulo the target width and is interpreted with the target signedness; integer-to-f64 and `f64 → f32` use IEEE-754 round-to-nearest, ties-to-even; f64-to-integer truncates toward zero and panics with `E0422` for NaN, infinity, or an out-of-range value. Numeric conversion uses only `expr as T`, never the nullable form.
- `JSON.Value →` scalar type, only as `expr as T?` (runtime category check); use `JSON.decode<T>` for composites.

Any other conversion is the compile error `E0352`. To take a member out of a union, write an `is` check or a `match`: they narrow the type in the branch where it holds. A value of a parent class does not convert to its child.

### 3.9 Range `..` / `..=` and Spread `...`

#### Range `a..b` / `a..=b`

<!-- xr-source:grammar 004-3-expressions-grammar-08 -->
```ebnf
RangeExpr   ::= ShiftExpr (('..' | '..=') ShiftExpr)?
```
<!-- /xr-source -->

<!-- xr-source:example expr-range -->
```xray @check
var halfOpen = 0..10   // left-closed right-open (includes 0, excludes 10)
var closed = 0..=10    // closed interval (includes both 0 and 10)
var r = 1..100
var n = 10
for (i in 0..n) { print(i) }
for (i in 0..=n) { print(i) }
for (i in 0..n+1) { print(i) }   // endpoint binds first: 0..(n+1)
```
<!-- /xr-source -->

- **The type is `Range<T>`, and the ends decide `T`**, which is one of the eight fixed-width integers:
  - Two ends of the same type give that type. When one end consists of literals only, it takes the type of the other: with a `u8` named `n`, `0..n` is a `Range<u8>`.
  - Two signed ends, or two unsigned ones, of different widths give the wider type.
  - When both ends consist of literals only, the range is the `Range<T>` that its place asks for, and otherwise a `Range<i64>`.
  - Where the place asks for a `Range<T>`, each end is checked against `T` by itself and can widen like any other integer.
  - A signed end with an unsigned one, or an end that is a floating-point number, is refused with `E0324`; convert one of them with `as`.
- A range that exists does not change its type: a `Range<i32>` is no `Range<i64>`.
- The variable of a `for-in`, `start`, `end`, the argument of `contains` and the elements of `toArray()` have the type `T`; `len(range)` and `count()` are `i64`.
- `range[i]` is the value number `i` from the start and has the type `T`. `i` is an `i64` with `0 <= i < len(range)`, and any other index panics (`E0430`).
- **Precedence (see §3.1)**: `..` / `..=` bind looser than every arithmetic operator (`* / % + - << >>`), so endpoints group first — `0..n+1` is `0..(n+1)` and `1..2*3` is `1..(2*3)`; they bind tighter than comparison and logical operators, so `0..n == 0..m` is `(0..n) == (0..m)`.
- **Non-associative**: ranges do not chain; `a..b..c` is a syntax error. Parenthesize an endpoint if a nested range is intended.
- `a..b` is the half-open interval `[a, b)`: `a` is included, `b` is not.
- `a..=b` is the inclusive interval `[a, b]`: both endpoints are included. The end can be the largest number of `T`, and no iteration steps past it: `0..=255` as a `Range<u8>` has exactly 256 numbers.
- `for-in`, `Range.contains`, `len(range)`, `Range.toArray()`, and range patterns in `match` all use the corresponding endpoint semantics.
- Primary uses: `for-in` loops, range checks in pattern matching.

#### Spread `...`

Allowed in the following positions only:
- **Rest parameter declaration of a function or method**: `fn f(...args: i64)`, or `f(...args: i64)` for a method
- **Function call spread**: `f(...args)` accepts a Tuple with statically known arity. An authentic rest call also permits one final `Array<T>` spread, as below.
- For static Tuple call spread, evaluate and retain each source tuple once in written order, then place its fields at the declaration's logical parameter positions. This is not runtime varargs. The original call declaration checks expanded total arity, ordinary generic inference, contextual conversions and trailing defaults; defaults execute after every explicit argument. An empty tuple/Unit spread contributes zero arguments while retaining evaluation effects. Expanded fields are ordinary READ values: they cannot replace `ref` arguments or acquire borrowing permission from a storage representation. Separately written `ref` arguments still require authentic named places, and the call's borrow starts after every argument has completed. Suspension and errors follow ordinary call rules without reevaluating retained spreads or rolling back prior effects.
- A dynamic Array spread fills only an authentic rest tail, never fixed parameters, an ordinary trailing Array parameter or a fixed-arity call. Permit at most one, as the final argument, after any ordinary rest arguments. Its source must be the exact `Array<T>`, without Slice, MutSlice or a whole `Array<U>` conversion. The source is borrowed from its evaluation until the rest array is complete (§3.0 E2). Static Tuple fields use positional conversions, rest elements use T, and only a complete owned Array is published. Ordinary allocation, suspension, errors and failed cleanup apply without reevaluation or rollback of completed effects.
- Native Array methods with value operands follow the same spread and conversion rules. Evaluate the receiver before its arguments. A query borrows the receiver from its evaluation on, and the arguments may not change it (§3.0 E2). A mutation first binds an authentic writable place, then uses that root's current value after the arguments complete, so the arguments may rebind it. Spread grants no additional write permission, and each `concat` operand still requires the same exact `Array<T>`.
- **Tuple literal spread**: `(head, ...tail)`; the spread source must be a tuple whose arity is statically known.
- Evaluate a tuple spread once at its written position and append its statically ordered fields. Ordinary entries and expanded fields use the existing contextual type checks and conversions at their result positions. Nested tuple literal spreads may consume the corresponding outer positional context; runtime values never determine arity. Spreading `()` contributes zero fields while retaining its evaluation effects; an ordinary `()` entry still contributes one Unit field. The expanded total arity must exactly match an expected tuple; zero fields produce Unit, while one field remains a unary tuple. Ordinary value copying, class/synchronization identity, suspension, errors and failed cleanup apply without publishing a partial result or rolling back prior effects. An unconstrained generic cannot assume it is a tuple from a later instantiation.
- **Array literal spread**: `[...a, x, ...b]`; the spread source must be an array. The result is a new array built by runtime concatenation (O(n)).
- Array spread uses the exact element-type contract of ordinary `Array<T>` concatenation. Under an expected `Array<T>`, a spread source must be that same `Array<T>`; ordinary elements use the existing `T` context, without an implicit conversion of a whole `Array<U>`. Without an expected type, existing literal inference determines `T`. Evaluate every ordinary element and spread source once at its written position, then construct the result. An ordinary element is a value of its own, which later rebinding or mutation does not affect. A spread source is borrowed until the result is complete, and later elements may not change it (`E0382`, §3.0 E2). Suspension, errors and failed cleanup use ordinary call and ownership rules; failure publishes no partial result and does not roll back completed effects. Inputs and the result can be modified independently, nested values copy by value, and class/synchronization identities copy references only. Source array capacity is not preserved by contract.
- **Map spread**: `{...base, "x": 1}` overwrites in written order. **Struct spread**: `T{...src, field: value}` checks a fixed nominal target and gives explicit fields priority. See §3.10.

<!-- xr-source:example expr-spread-collections -->
```xray @check
var a = [1, 2]
var b = [3, 4]
var nums = [...a, 99, ...b]            // [1, 2, 99, 3, 4]

var base = {"x": 1, "y": 2}
var point = {...base, "y": 20, "z": 3}   // { x: 1, y: 20, z: 3 }
```
<!-- /xr-source -->

### 3.10 Literal Construction

An expression-leading `{` begins a Map literal. A statement-leading brace or a brace immediately after `=>` begins a block; return a Map directly with `x => ({"key": x})`. A struct literal requires its type-name prefix, and field names are not evaluated as variables. Hash-prefixed Map/Set literals, anonymous structural objects, and field shorthand are not syntax.

<!-- xr-source:grammar 004-3-expressions-grammar-09 -->
```ebnf
ArrayLit ::= '[' (ArrayElem (',' ArrayElem)* ','?)? ']'
ArrayElem ::= '...' Expression | Expression
MapLit   ::= '{' (MapEntry (',' MapEntry)* ','?)? '}'
MapEntry ::= '...' Expression | Expression ':' Expression
StructLit ::= NamedType '{' (StructEntry (',' StructEntry)* ','?)? '}'
StructEntry ::= '...' Expression | Identifier ':' Expression
```
<!-- /xr-source -->

<!-- xr-source:example expr-array-lit -->
```xray @check
var a = [1, 2, 3]
var emptyArray: Array<i64> = []
var mixed: Array<i64 | string> = [1, "hello"]
```
<!-- /xr-source -->

<!-- xr-source:example expr-map-lit -->
```xray @check
const KEY = "name"
var m = {KEY: 1, "age": 2}
var empty: Map<string, i64> = {}
var defaults = {"timeout": 30, "retries": 3}
var config = {...defaults, "retries": 5}
```
<!-- /xr-source -->

<!-- xr-source:example expr-set-lit -->
```xray @check
var s = Set([1, 2, 3])
var emptySet = Set<i64>()
```
<!-- /xr-source -->

<!-- xr-source:example expr-struct-lit -->
```xray @check
struct Point { x: i64; y: i64 }
var p = Point{x: 1, y: 2}
var moved = Point{...p, x: 10}
```
<!-- /xr-source -->

#### Keys, Context, and Duplicates

- Every Map key is an expression. Evaluate each key before its value, and all entries and spread sources once in written order. A bare identifier reads its binding. An undefined bare key receives a note suggesting a quoted string key such as `"name"`.
- Empty Arrays, Maps, and Set construction without type arguments require an expected type. Without context, Array elements need one type, and Map keys and values each need one type; inference does not silently form unions. Existing contextual conversions apply, including scalar widening into JSON.Value in a JSON.Object literal.
- Two explicit keys equivalent under existing key equivalence are duplicates. Syntactic compile-time keys include string, integer, rune and bool literals, payload-free enum variants, explicit `comptime` expressions, and names holding compile-time constants of the key type under §5.1.2, including integer arithmetic and constant string concatenation. Duplicates in these classes report `E0325: duplicate key "name" in Map literal`, at the later key, with `the key first appears here` at the first key.
- Other duplicates panic with E0434 during construction. The message includes the key and both explicit-entry positions, for example `duplicate key "name" in Map literal (entries at app.xr:3:12 and 3:24)`. Reuse the insertion probe's hit result without another lookup; the constructor owns provenance storage and failure cleanup.
- Map spreads overwrite in written order. Overwriting between a spread and an explicit entry is allowed. Two explicit entries must remain distinct even when a spread separates them.

#### Struct Spread

In `T{...src, field: value}`, every source must be a struct whose fields all occur in T with identical names and types. Reject classes, Maps, tuples, and sources with extra fields. Each target field comes from an explicit field or one unique source. Explicit fields override all sources regardless of position. Multiple sources for a field without an explicit override are errors. A field with neither an explicit value nor a source follows the existing declaration-default and nullable-field omission rules in §5.4; a required field still lacking a value is an error. Evaluate every source and explicit expression once in written order.

Spreading a noncopyable struct transfers ownership to the new struct. Even if every field is an integer, `Token{...a}` cannot duplicate a `move struct Token` (`E0397`). An owner can write `Token{...move a}` and can no longer use `a` afterwards.

This is field-by-field construction of a named target, not structural identity, width subtyping, implicit interface implementation, or struct destructuring. Existing struct field-omission rules remain unchanged.

#### Heterogeneous Literal Diagnostics

If a context-free literal cannot obtain one type, report one E0326 at the first value differing from the first value's type, with a note at the first value. For example, `Map literal values have different types: string and i64`, followed by `the first value is string; without a declared Map type, every value must be string`.

Offer repairs in order and only when applicable: a struct declaration and literal when every key is a string literal spelling a legal identifier (capitalize the binding name, or use Record without a binding); JSON.Object when all values enter JSON.Value; an explicit Map<K, A | B> when the types form a legal union. Omit inapplicable notes. Incompatible keys use `Map literal keys have different types: ...` with only a declared Map<K, V> repair. Arrays use `Array literal elements have different types: ...`, suggesting a tuple for a fixed element count and an explicit Array<A | B> only for a legal union.

Array<u8> and Channel construction follow §2.4.6 and §10.5.

### 3.11 Calls / Member Access / Indexing / Slicing

#### Function call

<!-- xr-source:grammar 004-3-expressions-grammar-10 -->
```ebnf
CallExpr  ::= Primary PostfixOp* '(' ArgList? ')'
ArgList ::= CallArg (',' CallArg)* ','?
CallArg ::= NamedCallArg | PositionalCallArg | '...' Expression | '_'
```
<!-- /xr-source -->

A call may use `f(a, name: value)`. Positional arguments precede named arguments. Names come from the directly called named function, method, or constructor declaration. Unknown names, duplicate bindings (including a parameter already supplied positionally), and positional arguments after named arguments are E0327. Rest arguments are positional only. Function values have no parameter names, including const aliases of named functions.

Evaluate the receiver or callee first, every explicit argument once in written order, and omitted defaults afterwards in declaration order. Binding does not reorder evaluation. Expected types and generic inference use the mapped formal position. Place `ref` / `move` before the value, as in `swap(left: ref a, right: ref b)`; existing place, lifetime and mode permissions remain. Parameter names are exported API and retain their declaration spelling across modules.

Static tuple spread and a real rest parameter's final Array spread follow §3.9. Spreading grants no named rest form and does not relax the final-position rule for dynamic Array spread. Missing required parameters remain errors; only declared defaults permit omission.

#### Member access

<!-- xr-source:grammar 004-3-expressions-grammar-11 -->
```ebnf
MemberAccess ::= Primary '.' Identifier
```
<!-- /xr-source -->

<!-- xr-source:example 004-3-expressions-example-017 -->
```xray @check
enum Color { Red, Green }

class Account {
    owner: string = "Ada"
    static bank() -> string { return "Xray" }
    greet(name: string) -> string { return "${name}: ${this.owner}" }
}

var account = Account()
var owner = account.owner             // obj.field
var greeting = account.greet("Hi")    // obj.method(args)
var bank = Account.bank()             // ClassName.staticMethod()
var color = Color.Red                 // EnumName.MemberName
```
<!-- /xr-source -->

- Field access: compile-time check that the type has the field.
- Method call: resolved to invoke (with IC cache optimization).
- Module member: `module.export_name`.
- Enum member: `Color.Red`.

#### Index access

<!-- xr-source:grammar 004-3-expressions-grammar-12 -->
```ebnf
IndexAccess ::= Primary '[' Expression ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-index-access -->
```xray @check
fn read(text: string, i: i64) {
    var arr = [1, 2, 3]
    var map = {"key": 1}
    var first = arr[0]
    arr[0] = 10
    var value = map["key"]
    var bytes: Slice<u8> = text.bytes()
    var byte = bytes[i]     // explicit byte-view index
}
```
<!-- /xr-source -->

- An `Array<T>` index has type `i64`, with valid range `0 <= i < len(array)`. Reading produces a logical copy of T. Writing requires a writable place and checks/converts the right-hand value against T. Negative indices and indices equal to the length enter the `E0430` panic channel, not a business throw.
- Index assignment follows E5: evaluate the root place and index once, then finish the right-hand side. Only then establish exclusive access, check bounds against the binding's current array, detach shared storage and commit. If the RHS rebinds the root, the new array is written; the old length cannot cause an early rejection. A raw element address cannot survive right-hand evaluation. Failure preserves the pre-commit array and other logical copies; earlier RHS effects, including rebinding, remain. A read borrows the array from the evaluation of the receiver until the element is taken (§3.0 E2).
- `Map` indexing: key type; missing key → `E0431`.
- Integer indexing a `string` is a compile error; use `runes().nth(i)` or `bytes()[i]` to select the unit explicitly.
- User types: cannot define indexing; element access is provided through methods.

<!-- xr-source:example array-read-borrows-its-array -->
```xray @error=E0382
var a: Array<string> = ["old"]
fn replaceForIndex() -> i64 {
    a = ["new"]
    return 0
}
const before = a
print(before[replaceForIndex()])  // old
print(a[replaceForIndex()])       // error: E0382
```
<!-- /xr-source -->

<!-- xr-source:example array-write-current-binding -->
```xray @run
var a: Array<string> = ["old"]
fn index() -> i64 { print("index"); return 1 }
fn replacement() -> string {
    print("rhs")
    a = ["new0", "new1"]
    return "stored"
}
a[index()] = replacement()
print(a[1])                 // Prints index, rhs, then stored; no old-length rejection
```
```output
index
rhs
stored
```
<!-- /xr-source -->

<!-- xr-source:example array-write-current-binding-bounds -->
```xray @check
var a: Array<string> = ["old0", "old1"]
fn shrink() -> string { print("rhs"); a = ["new"]; return "stored" }
a[1] = shrink()             // Prints rhs, then E0430 panic; rebinding to ["new"] remains
```
<!-- /xr-source -->

<!-- xr-source:example array-read-parameter-mutation-rejected -->
```xray @error=E0353
fn invalid(values: Array<string>) {
    values.push("x")       // error: a read parameter is not a writable receiver
}
```
<!-- /xr-source -->

#### Slice

<!-- xr-source:grammar 004-3-expressions-grammar-13 -->
```ebnf
Slice ::= Primary '[' Expression? ':' Expression? ']'
```
<!-- /xr-source -->

<!-- xr-source:example expr-slice -->
```xray @check
var arr = [10, 20, 30, 40, 50]
var middle: Slice<i64> = arr[1:4]  // elements [1, 4)
var head: Slice<i64> = arr[:3]     // first 3
var tail: Slice<i64> = arr[2:]     // from index 2 to the end
var whole: Slice<i64> = arr[:]     // full-length view (not a copy)
```
<!-- /xr-source -->

- Half-open interval `[start, end)`.
- Array slicing supports negative indices: a negative index is converted using `len(array) + index` and then clamped to the valid range. Omitted start is 0 and omitted end is the source length; both endpoints clamp to `[0, len]`, and start greater than end produces an empty result. An ordinary borrow selects the source position, evaluates start and end once in order, then borrows that position's current value. A `copy` range borrows the source from its evaluation on and then evaluates the bounds in the same order; the bounds may not change the source (`E0382`, §3.0 E2). This normalization is specific to Array and does not extend the existing subrange behavior of borrowed views.
- Strings do not support the slice operator; use strict rune-ordinal `s.slice(start, end)`.
- A slice targeting `Slice<T>` is a **shared read-only borrowed view**; no elements are copied. Neither writing through it nor mutating its owner is allowed while it is live. A writable view requires the explicitly admitted exclusive `MutSlice<T>` borrow in §2.4.2; a `Slice<T>` never silently gains write permission. Every form, including `arr[:]`, is a view rather than a logical copy. Use `copy arr[1:4]` when you need independent data.
- A slice expression is a borrow: while the view is live the owner is constrained by the borrow rules in §2.4.2, and the view itself must not escape the owner's scope. See §2.4.2 for the full rules.

### 3.12 Anonymous Functions and Lambdas

Xray has only two anonymous-function concepts: **arrow lambdas** and **fn lambdas**. A single unannotated read parameter may omit parentheses, so `x => expr` and `(x) => expr` are two parenthesizations of one concept, not two function kinds. Both compile to the same `AST_FUNCTION_EXPR` node; they differ in the signature information that source code may carry.

<!-- xr-source:grammar 004-3-expressions-grammar-14 -->
```ebnf
AnonFunction  ::= ArrowLambda | FnExpression
ArrowLambda ::= Identifier '=>' (Expression | Block)
              | '(' ArrowParams? ')' '=>' (Expression | Block)
ArrowBody     ::= Expression | Block
ArrowParams ::= ArrowParam (',' ArrowParam)* ','?
ArrowParam  ::= Identifier (':' ParamType)?
ParamMode ::= 'ref' | 'move'
FnExpression ::= 'fn' TypeParams? '(' ArrowParams? ')' ThrowsClause? ReturnType? Block
// Note: arrow lambdas cannot declare an explicit return type;
// use `fn(p: T) -> R { ... }` or annotate the binding (`var f: fn(T) -> R = ...`) instead.
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-forms -->
```xray @check
// ── Arrow lambda: each parameter may be annotated or inferred independently ──
var doubled = [1, 2, 3].map(x => x * 2)
var add: fn(i64, i64) -> i64 = (x: i64, y) => x + y

// Expression bodies return implicitly
var calculate = (x: i64) => x * 2

// ── fn lambda: explicit return type, generics, or a full parameter contract ──
var inc = fn(x: i64) -> i64 {
    var y = x + 1
    return y
}
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-ref -->
```xray @check
// ref only grants a writable loan
var doubleInPlace = (x: ref i64) => { x = x * 2 }
```
<!-- /xr-source -->

<!-- xr-source:example expr-lambda-generic -->
```xray @pending
var identity = fn<T>(x: move T) -> T { return x }     // generic fn lambda
```
<!-- /xr-source -->

**Selection rule**:

| Concept | Syntax | Capability and selection rule |
|---------|--------|-------------------------------|
| Arrow lambda | `x => expr` / `(x: T, y) => expr` / `(x: ref T) => { ... }` | Parameters may be annotated independently; the return type is always inferred; expression bodies return implicitly and block bodies explicitly |
| fn lambda | `fn(x: T) -> R { ... }` / `fn<T>(...) { ... }` | Use for an explicit return type, generics, or a full declaration-style signature |

**Key rules**:
- `->` introduces only a type. `=>` introduces an expression or block and associates to the right: `x => y => x + y` returns a lambda. Its body extends to the end of the containing expression. A `{` immediately after `=>` always opens a block; parenthesize a literal expression to return it. A type arrow in value position or value arrow in type position is rejected at that arrow with a replacement hint.
- Arrow parameter annotations are independent, so `(x: i64, y) => ...` is valid. Each unannotated parameter is inferred from binding types, callee signatures, container element types, and body constraints. Failed inference raises `E0365`; annotate that parameter or its binding, provide call-site context, or use a fully explicit `fn` signature.
- Parameter modes use the shared postfix annotation syntax: `x: ref T` and `x: move T`. `(ref x) => ...`, default parameters, and rest parameters are not arrow syntax; defaults and rest parameters belong to the declarations of named functions and methods.
- An arrow lambda has no return-type position. Both `(x: T): R => ...` and `(x: T) => R { ... }` are errors; an explicit return type requires `fn(x: T) -> R { ... }`.
- `=> expr` implicitly returns the expression value. `=> { ... }` supports multiple statements; value returns require `return value`, normal fallthrough returns `()`, and a final expression has no special implicit-return semantics.
- `ref` means that the caller supplies a writable loan; it does not mean automatic writeback. `(x: ref i64) => x * 2` only reads and returns a product, leaving the caller unchanged. `(x: ref i64) => { x = x * 2 }` mutates the caller in place and returns `()`. To mutate and return, assign in a block and then write `return x`.
- Tooling may emit a non-mandatory hint when an anonymous-function parameter is explicitly written as `ref` and complete effect analysis proves it is never mutated. The hint is suppressed when an expected callable contract requires `ref`, the mode was inferred, or effect analysis is incomplete; it never changes type checking or runtime semantics.
- Captures follow §7.4. `go` arguments and captures must satisfy Sendable, and closures cannot capture outer `var` bindings. Copyable values preserve logical copies and identity types retain identity. Loan and synchronization rules continue to apply, with current qualification in §17.

### 3.13 `match` Expression

<!-- xr-source:grammar 004-3-expressions-grammar-15 -->
```ebnf
MatchExpr ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

<!-- xr-source:example expr-match -->
```xray @fragment
var result = match (x) {
    1 => "one",
    2, 3, 4 => "few",                 // multi-value
    10..20 => "teen",                 // range
    n if (n > 100) => "big",          // guard
    Color.Red => "red",               // enum
    is User => "a user",              // type pattern
    _ => "default",                    // wildcard
}
```
<!-- /xr-source -->

**Semantics**:
- The parentheses around the scrutinee belong to `match` itself, as with `if (...)` and `while (...)`. They hold one expression, so a tuple keeps its own: `match ((a, b))`.
- Matches top-down, taking the first successful arm.
- All arm expressions must yield the same type (or a union). When the value of the `match` is not used, its arms give no value, and an arm body may also be an assignment (§3.4 A1).
- **Exhaustiveness**: when the scrutinee is an enum, a `bool`, a union, or a tuple whose elements are all closed types, the arms must cover every value, or compilation fails with `E0371`. Other types are not checked, and a value without an arm at runtime causes a fatal panic (`E0442`). See §6.10.
- Once unguarded patterns cover all possible values, no further arm is allowed. The sole exception is a final unguarded `_` on its own after explicit variant patterns alone cover a named enum. This arm still undergoes name resolution, type, ownership and effect checks. If variants are added later, values unmatched by earlier arms reach this arm.
- For pattern details see [§6](#6-patterns).

### 3.14 Construction expressions

<!-- xr-source:grammar 004-3-expressions-grammar-16 -->
```ebnf
ConstructExpr ::= Identifier TypeArgs? '(' ArgList? ')'
```
<!-- /xr-source -->

Construction has the same form as a function call: `TypeName(args)`. `new` is reserved and does not form an expression.

<!-- xr-source:example expr-new -->
```xray @check
class Point {
    x: f64
    y: f64
    init(x: f64, y: f64) { this.x = x; this.y = y }
}

var p = Point(1.0, 2.0)
var arr = Array<i64>()
const (tx, rx) = Channel<i64>(10)
var m = Map<string, i64>()
```
<!-- /xr-source -->

**Used for**:
- Class and struct instantiation (`TypeName(args)`).
- Constructing built-in container types (`Array` / `Map` / `Set` / `Channel` / `Array<u8>`, etc.; also `TypeName(args)`).
- Disambiguation is by symbol kind in the analyzer: type names construct, function names call (naming convention: types capitalized, functions lowercase).

**Relation to literals**:
<!-- xr-source:example expr-literal-constructor-relation -->
```xray @check
struct Point { x: i64; y: i64 }
var a = [1, 2, 3]              // equivalent to Array<i64>() + push
var m: Map<string, i64> = {}    // an empty Map requires a type context
var p = Point{x: 1, y: 2}      // struct literal
```
<!-- /xr-source -->

### 3.15 String Interpolation

See §1.6.5. In brief:

<!-- xr-source:example expr-string-interpolation -->
```xray @check
struct User { age: i64 }

var name = "Ada"
var user = User{age: 36}
var greeting = "Hello, ${name}! Age: ${user.age + 1}"
```
<!-- /xr-source -->

- `${...}` accepts any expression (calls, object access, arithmetic).
- Embedded string literals inside `${...}` may use the same quote as the outer template; the lexer matches expression braces by depth and skips nested strings / raw strings / rune literals.
- The expression type must support interpolation's text conversion. In a simple `const` initializer, a template with established constant values and built-in conversions produces its complete string during compilation (§5.1.2).

### 3.16 `yield` Statement

<!-- xr-source:example expr-yield -->
```xray @check
fn countTo(n: i64) -> Iterator<i64> {
    for (i in 1..=n) {
        yield i             // the generator produces a value and suspends
    }
}
```
<!-- /xr-source -->

`yield expr` is only valid inside a generator function declared to return `Iterator<T>`. Calling a generator function does not immediately execute its body; it returns a lazy `Iterator<T>` (protocol in §5.3.5). `for-in` pulls through `hasNext()` / `next()`, and each `yield expr` produces one `T` before suspending until the next pull.

An `Iterator` keeps the values that the body uses until it ends itself: it has its own value of each parameter and of each `const` that the body uses, and shares each `var` that the body uses with the function around it. What the names outside do with their values later does not concern it. Three limits follow:

- A value that cannot be copied, one of a `move struct` or of a type parameter without the `Copyable` constraint, goes to a generator through a `move` parameter; a borrowed parameter, `this` and a capture report `E0383`.
- If the function around it gives a `var` away with `move`, a generator cannot use that variable and reports `E0382`.
- The next turn changes a variable that the head of `for (init; cond; step)` declares, so a generator cannot use it and reports `E0341`.

Cooperative CPU yielding uses `Task.yieldNow()` (see §10.10); bare `yield` is not an expression.

#### 3.16.1 Production and scheduling suspension

yield expr delivers one owned element and parks the producer; yield () delivers a real Unit element rather than EOS. Task.yieldNow() produces no element and returns the current task to the scheduler queue. Neither keeps a suspended call on the host C stack.

hasNext() may advance the producer to a yield, terminal outcome or actual external wait. Repeated hasNext() preserves a cache without advancing again. next() transfers one element owner and reports E0432 on exhaustion (§5.3.5). Whether consumption can suspend follows the producer that reaches it. Creating a lazy Iterator neither executes production nor immediately inherits its throw.

#### 3.16.2 Generator waits and one consumer

A producer owns an independent frame driven by its original Instance executor. Actual I/O or Timer waits suspend the current consumption; temporary absence of an element never means EOS. One Iterator admits one driver at a time. Reentry, self-driving, second drivers and cancellation arbitration authenticate the actual owner, activation, generation and one-shot wake; backends are never recursively driven.

See §17.39 for implemented Source types, operations, borrowed-environment and platform limits. This grants no implementation claim for unadmitted await/select/Channel or parallel platform paths.

#### 3.16.3 Early abandonment and registered cleanup

Early exit or dropping an Iterator never resumes the producer's ordinary remaining body, but must close it and run every registered, unfinished cleanup exactly once. Consumer cancellation and producer failure use the same exit driver. Final external drop only publishes a close request; the original executor drains it iteratively. Instance close drains before code retirement, and drop callbacks never recursively execute a backend.

Other Iterators that an abandoned producer lets go of while it closes, whether a `for` drives them or a variable holds them, close after all of its cleanups have finished, in the order in which it let go of them. Each is followed by those that it lets go of itself, before the next one. Their cleanups read the Context values in force where the Iterator was let go of. When a producer itself reaches the exit of a loop, the Iterator that the loop drives still closes there.

<!-- xr-source:example generator-abandoned-order -->
```xray @run
fn lines(name: string) -> Iterator<i64> {
    defer { print("${name} closed") }
    yield 1
    yield 2
}
fn doubled(source: move Iterator<i64>) -> Iterator<i64> {
    defer { print("doubled closed") }
    for (x in source) { yield x * 2 }
}

for (x in doubled(lines("source"))) {
    print(x)
    break
}
```
```output
2
doubled closed
source closed
```
<!-- /xr-source -->

Generators allow defer with ordinary registration, exit order and the prohibition on asynchronous cleanup. An unstarted producer has registered nothing, so close must not invent defer execution. Physical memory release does not prove language cleanup. Iterator adds no Source close() method; lifecycle and cancellation drive internal close.

---

## 4. Statements

> Implementation reference: `src/frontend/parser/xparse_stmt.c`, `src/frontend/parser/xast_nodes_stmt.h`.

Xray statements are separated by `\n` or `;`; the trailing `;` is optional in most positions, only the three sections of a `for` loop (init / cond / step) require `;` separators.

### 4.1 Expression Statements and Blocks

<!-- xr-source:grammar 005-4-statements-grammar-01 -->
```ebnf
ExprStmt ::= Expression (';' | LineBreak)
AssignStmt ::= Assignment (';' | LineBreak)
DiscardStmt ::= '_' '=' Expression (';' | LineBreak)
IncDecStmt ::= Identifier ('++' | '--') (';' | LineBreak)
Block    ::= '{' Statement* '}'
```
<!-- /xr-source -->

<!-- xr-source:example 005-4-statements-example-001 -->
```xray @check
fn foo() -> i64 { return 1 }

var x = 0
foo()                  // expression statement; its result is discarded
x = 1                  // assignment statement; produces no value
x++                    // increment statement; produces no expression value
{                      // block
    var y = 2
    print(x + y)
}
```
<!-- /xr-source -->

`++` / `--` are pure statements or `for` step items, and can only be written as `name++` / `name--`. They are equivalent to `name = name + 1` / `name = name - 1` and produce no value; expression-position uses such as `var y = x++`, `f(x++)`, `a[i++]`, and `return x++` are compile errors.

`_ = expr` evaluates `expr` and discards the result, which is released as usual. It states that a result that must be used is ignored on purpose, such as a channel message that was not sent (§10.5). `_` is not a variable and cannot be read.

**Note**: a block is **not an expression** — it has no value. To get a value out of a block, use `match` or wrap it in an immediately-invoked function.

### 4.2 `if` / `else`

<!-- xr-source:grammar 005-4-statements-grammar-02 -->
```ebnf
IfStmt    ::= 'if' '(' Expression ')' Block ('else' 'if' '(' Expression ')' Block)* ('else' Block)?
ElseIfChain ::= ('else' 'if' '(' Expression ')' Block)+
ElseClause  ::= 'else' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-if -->
```xray @check
var x = 3
if (x > 0) {
    print("positive")
} else if (x == 0) {
    print("zero")
} else {
    print("negative")
}
```
<!-- /xr-source -->

**Constraints**:
- The condition **must** be parenthesized (unlike Go/Rust).
- The condition must be `bool`; every nullable `T?`, bare `i64`, `string`, collection, etc. is a compile error. Test presence explicitly with `value != null` (see §2.3.3).
- Branch bodies must be blocks `{...}`; **no** single-statement-without-braces form.
- `if` is not an expression; for an expression form use the ternary `? :` or `match`.

### 4.3 `while`

<!-- xr-source:grammar 005-4-statements-grammar-03 -->
```ebnf
LoopLabel ::= Identifier ':'
WhileStmt ::= LoopLabel? 'while' '(' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-while -->
```xray @check
var i = 0
while (i < 10) {
    print(i)
    i++
}
```
<!-- /xr-source -->

There is no `do-while` form.

**Loops that only `break` leaves.** Only `break` leaves a `while` whose condition is `true` or a `for` without a condition. When no `break` in it names the loop, nothing behind the loop runs. A function with a result may therefore end with such a loop and needs no `return` that is never used.

<!-- xr-source:example stmt-endless-loop -->
```xray @run
fn firstPowerAbove(limit: i64) -> i64 {
    var n = 1
    while (true) {
        if (n > limit) { return n }
        n *= 2
    }
}
print(firstPowerAbove(100))
```
```output
128
```
<!-- /xr-source -->

### 4.4 `for` (C-style) and `for-in`

#### C-style `for`

<!-- xr-source:grammar 005-4-statements-grammar-04 -->
```ebnf
ForStmt ::= LoopLabel? 'for' '(' ForInit? ';' Expression? ';' ForStep? ')' Block
ForInit ::= VarDecl | Assignment | Expression
ForStep ::= Assignment | Expression | Identifier ('++' | '--')
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-c -->
```xray @check
for (var i = 0; i < 10; i++) {
    print(i)
}
for (var j = 100; j > 90; j--) {
    print(j)
}
```
<!-- /xr-source -->

- Variables declared in `ForInit` are scoped to the loop body.
- `i++` / `i--` in the step position must be the entire step; put multiple updates at the end of the loop body.
- All three sections may be omitted: `for (;;)` is an infinite loop.
- A `var` in `ForInit` is one variable for all turns, and the step changes it after each of them. A function value that may be used after its turn cannot use this variable and reports `E0341`; storing it, returning it, handing it to a task or an `escaping` parameter, and leaving it for the next turn in a variable from outside the loop all count. Write `const index = i` in the loop body and let the function value use `index`, or use `for-in`. A callback that ends within the turn can use the variable itself.

<!-- xr-source:example stmt-for-c-own-constant -->
```xray @run
var jobs: Array<fn() -> i64> = []
for (var i = 0; i < 3; i++) {
    const index = i
    jobs.push(() => index)
}
for (job in jobs) { print(job()) }
```
```output
0
1
2
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-c-kept-variable -->
```xray @error=E0341
var jobs: Array<fn() -> i64> = []
for (var i = 0; i < 3; i++) { jobs.push(() => i) }    // error: E0341
```
<!-- /xr-source -->

#### Single-variable `for-in`

<!-- xr-source:grammar 005-4-statements-grammar-05 -->
```ebnf
ForInStmt ::= LoopLabel? 'for' '(' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

The `for-in` iteration variable is a fresh immutable binding for each iteration; a closure captures the value of that iteration's binding when the closure is created.

The collection expression of a built-in `Array<T>` is evaluated once and iteration owns a snapshot of that logical value. Mutating or rebinding the original array in the loop does not change the sequence being traversed. A pair binding uses a zero-based `i64` index; `_` creates no referenceable binding. Class elements preserve object identity rather than deeply copying objects (§14.7). Binding type annotations are not accepted.

<!-- xr-source:example stmt-for-in -->
```xray @check
const n = 3
var count = 0
var someMap = {"a": 1, "b": 2}
var jsonObject: JSON.Object = {"name": "Alice"}

for (item in [1, 2, 3]) { print(item) }
for (i in 0..n) { print(i) }                  // range iteration (half-open)
for (ch in "hello") { print(ch) }             // string characters (by Unicode scalar)
for (key in someMap) { print(key) }           // single variable over Map → key
for (key in jsonObject) { print(key) }        // JSON.Object is a Map; single variable → key
for (_ in 0..n) { count++ }                   // discard with placeholder
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-in-enum -->
```xray @pending
enum Color { Red, Green, Blue }
enum Event { Opened { id: i64 }, Closed }

for (color in Color) { print(color.name) }    // unit-only enum; yields Color values
for (variant in Event.variants) {             // any concrete enum; yields EnumVariant<Event>
    print(variant.name)
}
```
<!-- /xr-source -->

#### Two-variable `for-in` destructuring

A direct pair binding receives the collection pair yield; an inner Tuple pattern destructures each yielded element itself. They are not interchangeable index syntax for arbitrary collections:

<!-- xr-source:grammar 005-4-statements-grammar-06 -->
```ebnf
ForInPairStmt ::= LoopLabel? 'for' '(' Identifier ',' Identifier 'in' Expression ')' Block
ForInTupleStmt ::= LoopLabel? 'for' '(' '(' Identifier ',' Identifier ')' 'in' Expression ')' Block
```
<!-- /xr-source -->

<!-- xr-source:example stmt-for-pairs -->
```xray @check
var someMap = {"a": 1, "b": 2}
var someArray = ["x", "y"]

// Form A: two bare identifiers (more common)
for (k, v in someMap) { print("${k}=${v}") }     // Map → (key, value)
for (i, e in someArray) { print("${i}: ${e}") }  // Array → (index, element)
for (i, c in "hello") { print("${i}:${c}") }     // string → (index, rune)

// Form B: tuple-parenthesized (pairs well with .entries())
for ((k, v) in someMap.entries()) { print("${k}-${v}") }
for ((i, e) in someArray.entries()) { print("${i}=${e}") }
```
<!-- /xr-source -->

The following mapping describes form A. Form B applies existing Tuple declaration destructuring to the single-variable yield: for example, `for ((k,v) in pairs)` over `Array<(string,i64)>` binds both fields of each element; it does not replace `k` with the Array index. Per-iteration scope, snapshot and ownership follow ordinary iteration and declaration destructuring. The admitted head has flat identifiers or `_`; this does not admit rest or nested loop patterns.

Iteration source / yield mapping:

| Collection type | Single-variable yield | Two-variable yield |
|---|---|---|
| `Array<T>` / `T[]` | element | (index, element) |
| `Map<K, V>` | key | (key, value) |
| `JSON.Object` / Map | key | (key, value) |
| `string` | `rune` | (index, rune) |
| `Range<T>` (`a..b`) | T | — |
| Concrete enum type `E` with unit-only variants | actual `E` values (declaration order) | — |
| Enum type `E` containing a payload variant | **compile error**; use `E.variants` | — |
| `EnumVariants<E>` | `EnumVariant<E>` descriptors (declaration order) | — |
| `EnumPayloads<E>` | `EnumPayloadField<E>` descriptors (declaration order) | — |
| Custom `Iterator<T>` | T | — |

Enum type domains and descriptor views are compiler-recognized static domains. They do not make enums conform to `Iterable`, and they do not implicitly construct arrays or iterator objects. `E` must have a compile-time-known concrete enum layout; `E.variants` on an unconstrained type parameter is rejected. See §5.6.5.

#### Custom iterators

Implement an `iterator()` method that returns an `Iterator<T>` protocol object (with `hasNext()` and `next()`) and the value becomes usable in `for-in`. See §5.3.5.

#### Reference Iteration

<!-- xr-source:grammar 005-4-statements-grammar-07 -->
```ebnf
ForRefStmt ::= LoopLabel? 'for' '(' 'ref' Identifier 'in' Expression ')' Block
             | LoopLabel? 'for' '(' Identifier ',' 'ref' Identifier 'in' Expression ')' Block
```
<!-- /xr-source -->

`for (ref x in xs)` and `for (i, ref x in xs)` iterate Array, fixed arrays and MutSlice with exclusive references to actual elements. `for (k, ref v in m)` iterates a Map with read-only keys and references to actual entry values. The loop exclusively borrows the entire container once and performs necessary COW detachment before iteration. Each iteration writes directly to its actual element.

The body cannot access the container through another path or change its length. Each iteration reference ends with that iteration, and `continue` starts the next iteration while the container loan remains until loop exit. `break`, return, errors, panic and cancellation end the loans being exited. Ordinary `for-in` continues to iterate snapshots. Current qualification of reference iteration and conflict checks is specified in §17.

### 4.5 `match` Statement

<!-- xr-source:grammar 005-4-statements-grammar-08 -->
```ebnf
MatchStmt ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
```
<!-- /xr-source -->

**Key syntax**:
- The matched expression **must** be parenthesized: `match (x) {...}`.
- Commas between arms are required; a trailing comma is optional and the formatter supplies it. Arms use `=>`; an immediately following `{` always opens a block.
- Guard expressions following `if` must be parenthesized: `n if (n > 0)`.

<!-- xr-source:example stmt-match -->
```xray @check
import log

fn start_engine() { print("running") }
fn stop_engine() { print("stopped") }

fn handle(x: i64, action: string) {
    match (x) { 1 => print("one"), _ => print("other"), }

    match (action) {
        "start" => {
            log.info("starting")
            start_engine()
        },
        "stop" => stop_engine(),
        _ => log.warn("unknown"),
    }
}
```
<!-- /xr-source -->

`match` may serve as either a statement or an expression (see §3.13); when used as an expression, the arm body must be a single expression or end with one as the last expression of a block. As a statement, its arm body may also be an assignment, such as `1 => n = 2` (§3.4 A1).

For pattern details see [§6](#6-patterns).

### 4.6 `break` / `continue`

<!-- xr-source:example stmt-break-continue -->
```xray @check
outer: for (i in 0..10) {
    for (j in 0..10) {
        if (j == 2) { continue }              // proceed to the innermost loop's next iteration
        if (j == 8) { break }                 // exit the innermost loop
        if (i * j == 12) { continue outer }   // proceed to the next iteration of the loop labeled outer
        if (i * j > 20) { break outer }       // exit the loop labeled outer
    }
}
```
<!-- /xr-source -->

**Constraints**:
- Must appear inside a `while` / `for`; otherwise the compile errors `E0304` / `E0305`.
- `break` / `continue` inside a `match` does **not** affect `match` itself; it exits the enclosing loop.
- Loop labels are written as `label: for (...)` or `label: while (...)` and may only annotate loops; `label:` before a non-loop statement is a compile error.
- `break label` / `continue label` must refer to an active enclosing loop label; unknown labels and duplicate labels in the active loop stack are compile errors.
- Unlabeled `continue` targets the innermost loop. Labeled `continue` targets the named loop: `while` rechecks its condition, C-style `for` runs its step before rechecking, and `for-in` advances to the next item.

### 4.7 `return`

<!-- xr-source:grammar 005-4-statements-grammar-09 -->
```ebnf
ReturnStmt   ::= 'return' (Expression | '(' Expression (',' Expression)+ ')')?
ReturnValue ::= Expression | '(' Expression (',' Expression)+ ')'
```
<!-- /xr-source -->

<!-- xr-source:example stmt-return -->
```xray @check
fn done() {
    return                 // implicitly returns () (Unit)
}

fn answer() -> i64 {
    return 42
}

fn pair(a: i64, b: i64) -> (i64, i64) {
    return (a, b)          // multi-value return must wrap a tuple in parens
}
```
<!-- /xr-source -->

> **Note**: multi-value returns must use the tuple form `return (a, b)`; the bare-comma form `return a, b` is the compile error `E0801`.

**Constraints**:
- Allowed only inside a function body (including closures); a top-level `return` is the compile error `E0306`.
- The returned value's type must be compatible with the function's declared return type.

### 4.8 `throw` / `try` / `catch`

<!-- xr-source:grammar 005-4-statements-grammar-10 -->
```ebnf
ThrowStmt ::= 'throw' Expression
TryStmt   ::= 'try' Block CatchClause+
CatchClause ::= 'catch' '(' CatchHeader ')' Block
CatchHeader ::= Identifier (':' Type)?
             |  EnumPattern (',' EnumPattern)*
```
<!-- /xr-source -->

<!-- xr-source:example stmt-try -->
```xray @check
import log

enum AppError { NotFound, Timeout { milliseconds: i64 } }

// Recoverable errors: enum values flow through the value-return channel,
// caught by catch (e)
try { throw AppError.NotFound } catch (e) {
    match (e) {
        AppError.NotFound => log.error("not found"),
        AppError.Timeout { milliseconds: ms } => log.error("timeout after ${ms}ms"),
    }
}

throw AppError.NotFound
```
<!-- /xr-source -->

**Semantics**:
- A `try` statement requires at least one `catch` clause.
- `catch (e)` catches recoverable errors propagated through the value-return channel (a user `throw <enum>`); use `match (e)` to destructure the error value.
- `catch (e: T)` filters by a concrete enum type, and `catch (Enum.Variant { … })` filters by variant patterns of one enum (see §8.1.2); an ordinary `catch` header is always parenthesized.
- `catch` handles business errors. A runtime panic terminates the process.
- `throw` propagates an enum value through the error channel. A call that can return an error needs only a predictable branch on success.
- There is no `finally`: use `defer` (§4.9) for deterministic cleanup.
- For full error semantics see [§8](#8-error-handling).

### 4.9 `defer`

<!-- xr-source:grammar 005-4-statements-grammar-11 -->
```ebnf
DeferStmt ::= 'defer' Block

// print is a normal global function call, syntactically an ExprStmt.

// go is an expression returning Task<T, E>. It is not a separate statement category (it appears wrapped in ExprStmt).
```
<!-- /xr-source -->

<!-- xr-source:example stmt-defer -->
```xray @check
import io
import log
import { Path } from path

fn read_first(path: string) throws(Error) -> string? {
    var reader = io.BufReader(io.File.open(Path(path)))
    defer {                          // always runs before the function returns
        try { reader.close() } catch (e) { log.warn("not closed") }
    }
    return reader.readLine()
}

fn cleanup() { print("clean") }

fn process() {
    defer {
        log.info("done")
        cleanup()
    }
    print("working")
}
```
<!-- /xr-source -->

<!-- xr-source:example stmt-defer-late-binding -->
```xray @run
fn late_binding_and_copy() {
    var n = 1
    defer { print("late", n) }        // reads 2 at exit
    const saved = copy n
    defer { print("saved", saved) }   // explicit copy remains 1
    n = 2
}                                      // prints saved 1, then late 2

late_binding_and_copy()
```
```output
saved 1
late 2
```
<!-- /xr-source -->

**Semantics**:
- `defer` accepts only a block. A call expression, assignment, bare value, or any other non-block body is a syntax error.
- The body runs at block exit and reads the local bindings that exist then (late binding). Code that needs a registration-time value must first create an explicit copy with `copy value` or an ordinary value binding and read that copy from the block.
- A cleanup block reads the bindings of the exit, so every variable that it reads must hold a value on each exit path that runs it. After such a variable is moved, a path that leaves the block before it is assigned again reports `E0396`; business errors and cancellation count as such paths. Assigning it again before every exit is legal. Ordinary rebinding and mutation are always legal. `return` computes its value before the cleanup runs, so returning the variable is legal and the cleanup does not change the value already computed.
- A `defer` belongs to the nearest enclosing real block `{ ... }`. A function body is a block, so a top-level function-body `defer` still runs before the function exits.
- **LIFO**: multiple `defer` statements in the same block run in reverse declaration order.
- A `defer` runs on fallthrough, loop transfer, return, business-error propagation and cancellation unwinding. Panic runs no `defer` (§8.2.1).
- A `defer` inside a loop body runs at the end of each iteration, not at the end of the function.
- `defer` is Xray's only deterministic-cleanup mechanism (replacing other languages' `finally`): it is bound to lexical block exits, not to a single function tail.
- **No business error may escape a `defer` body**: the cleanup block's static error type must be `Never`, otherwise `E0387` is reported; business errors must be caught inside the `defer` body, or cleanup must use a non-throwing API. Business errors have no runtime fallback path. Full rules are in §8.3.1; the independent rules for panic during cleanup are in §8.2.5.
- A cleanup block must not return from the owning function or break/continue to a target outside the block (`E0395`).
- A cleanup block may suspend and may create tasks; new cancellation requests are masked while it runs (§10.4). The cleanup block of a generator function is the exception: it must not directly or transitively suspend or create a task (`E0392`).
- A cleanup block may contain local branches, loops, local `try` / `catch`, and nested `defer`; nested cleanup also runs LIFO.

### 4.10 Built-in Print Functions

`print` / `dump` are **built-in global functions** (not keywords; see §13.1), listed here for convenience:

<!-- xr-source:example stmt-print-dump -->
```xray @run
const a = 1
const b = true

print("hello")                 // appends exactly one newline
print("a:", a, "b:", b)        // arguments separated by exactly one space
print()                        // writes just that newline
```
```output
hello
a: 1 b: true

```
<!-- /xr-source -->

<!-- xr-source:example stmt-dump -->
```xray @pending
dump([1, 2])                   // debug output, with type info and structure
```
<!-- /xr-source -->

**Behavior**:
- Accepts any type and any number of arguments (variadic); each argument is automatically converted via its `toString()` or built-in formatter.
- Arguments are evaluated left to right, exactly once each, before rendering begins.
- Multiple arguments are separated by exactly one space.
- Exactly one newline is appended; `print()` with no arguments writes that newline and nothing else.
- `print` writes to stdout. User code called during formatting can panic.
- On targets with an operating system, a write or flush failure in `print` or another output operation with no error result immediately terminates the process with exit code 74 in both the VM and native runtime. This includes an in-process embedding host. Even inside a `defer`, no further cleanup runs. Bytes already written remain written. A broken pipe produces no diagnostic. For other failures the runtime tries to report the operation, source location and system error code to stderr.
- To handle output failures, use `io.writeStdout` or `io.writeStderr`, which throw `io.IoError` on failure (§15.1.1). On targets that support processes, a host that must survive can run the program in a child process.
- `dump` is for debugging; output includes type tags and internal structure.
### 4.11 Worked Examples

Combining `if` / `match` / `for-in` control flow:

<!-- xr-source:example 005-4-statements-example-013 -->
```xray @run
fn classify(n: i64) -> string {
    if (n < 0) { return "negative" }
    return match (n) {
        0 => "zero",
        1..=9 => "small",
        _ => "large",
    }
}

fn main() {
    for (i in [-1, 0, 5, 100]) {
        print(classify(i))
    }
}

main()
```
```output
negative
zero
small
large
```
<!-- /xr-source -->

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
```xray @check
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
```xray @check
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @error=E0382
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
```xray @check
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
```xray @run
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
```xray @check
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
```xray @check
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
```xray @check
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
```xray @error=E0397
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @error=E0363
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
```xray @error=E0339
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
```xray @run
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
```xray @run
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
```xray @error=E0338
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
```xray @check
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
```xray @check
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
```xray @fragment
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
```xray @check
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @check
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
```xray @check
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
```xray @run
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
```xray @pending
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @run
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
```xray @run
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

---

## 6. Patterns

> Implementation reference: `src/frontend/parser/xparse_match.c`, `src/xir/xxir_source_pattern.inc.c` (type checks), `src/xir/xxir_source_pattern_coverage.inc.c` (exhaustiveness).

Patterns appear in `match` expressions/statements, in `var` / `const` destructuring, and in parenthesized `catch` headers (enum variant patterns only, see §8.1.2).

### 6.1 Literal Patterns

<!-- xr-source:example 007-6-patterns-example-001 -->
```xray @fragment
match (x) {
    0 => "zero",
    3.14 => "pi",
    "hello" => "greeting",
    true => "yes",
    null => "nothing",
    _ => "other",
}
```
<!-- /xr-source -->

- Matching uses the same semantics as `==`.
- The `null` pattern matches only `null` itself.

### 6.2 Range Patterns `a..b` / `a..=b`

<!-- xr-source:example 007-6-patterns-example-002 -->
```xray @check
fn stage(age: i64) -> string {
    return match (age) {
        0..13 => "child",
        13..20 => "teen",
        20..=65 => "adult",
        _ => "senior",
    }
}
```
<!-- /xr-source -->

- `a..b` is the half-open interval `[a, b)`; `a..=b` is the inclusive interval `[a, b]`.
- Integer-only.

### 6.3 Enum Patterns

#### 6.3.1 Simple variants (no payload)

<!-- xr-source:example 007-6-patterns-example-003 -->
```xray @check
enum Color { Red, Green, Blue }

fn label(color: Color) -> string {
    return match (color) {
        Color.Red   => "red",
        Color.Green => "green",
        Color.Blue  => "blue",
    }
}
```
<!-- /xr-source -->

- Must be fully qualified as `EnumName.Variant`.

#### 6.3.2 ADT variant (with payload) destructuring

The scrutinee is evaluated once. Pattern bindings are immutable values scoped to the arm's guard and body; a pattern cannot bind the same name twice. Ordinary copy and ownership rules apply, with no authority to write back into the scrutinee. Payload lifetime remains valid across suspension and escaping closures. Generic variant patterns take omitted type arguments from the scrutinee's static type without supplying missing definition-site constraints.

ADT variant patterns select payload fields by name. Omitted fields are ignored, and `{}` tests only the tag of a payload variant:

<!-- xr-source:example 007-6-patterns-example-004 -->
```xray @check
enum Option<T> { Some { value: T }, None }
enum NetErr { ServerFault { code: i64 } }
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn handle(event: NetEvent, opt: Option<i64>, msg: Option<NetEvent>) throws(NetErr) {
    // `{ reason }` binds the same name; `message: msg` picks another
    match (event) {
        NetEvent.Connected                         => print("connected"),
        NetEvent.Disconnected { reason }           => print("by:", reason),
        NetEvent.DataReceived { bytes }            => print(len(bytes)),
        NetEvent.Error { code, message: msg }      => print(code, msg),
    }

    match (opt) {
        Option.Some { value: v } => print("got:", v),
        Option.None    => print("nothing"),
    }

    // List only fields that are observed
    match (event) {
        NetEvent.Error { code } if (code >= 500) => { throw NetErr.ServerFault { code: code } },
        _                                        => print("ignored"),
    }

    // Nested destructuring
    match (msg) {
        Option.Some { value: NetEvent.DataReceived { bytes } } => print(len(bytes)),
        Option.None                                           => print("skipped"),
        _                                                     => print("skipped"),
    }
}
```
<!-- /xr-source -->

#### 6.3.3 Exhaustiveness check

When `match` is performed on an ADT enum, the compiler runs **exhaustiveness analysis**:

- The check passes when unguarded patterns cover every payload value of every variant (including an unguarded `_` catch-all). Naming a variant while restricting its fields with refutable patterns does not cover that entire variant.
- If a variant is missed, compilation fails with `E0371 XR_ERR_ANALYZE_MATCH_NOT_EXHAUSTIVE`, listing the missing values (written as in §6.10).

<!-- xr-source:example 007-6-patterns-example-005 -->
```xray @error=E0371
enum NetEvent {
    Connected,
    Disconnected { reason: string },
    DataReceived { bytes: Array<u8> },
    Error { code: i64, message: string },
}

fn describe(event: NetEvent) -> string {
    return match (event) {      // error: missing variants DataReceived and Error; add `_ => ...` as catch-all
        NetEvent.Connected                     => "ok",
        NetEvent.Disconnected { reason: r }    => "down: ${r}",
    }
}
```
<!-- /xr-source -->

> Both simple enums (no payload) and ADT enums **require** exhaustiveness; an unguarded `_` catch-all covers every remaining value; guarded arms do not count as unconditional coverage. `bool`, unions and tuples of these types must be covered as well; open types such as `i64` and `string` need not be (see §6.10).

### 6.4 Type Patterns `is T`

<!-- xr-source:example 007-6-patterns-example-006 -->
```xray @check
struct User { name: string }

fn describe(value: i64 | string | User | bool) -> string {
    return match (value) {
        is i64 n => "i64: ${n}",       // bind the narrowed value
        is string => "a string",
        is User u => "user: ${u.name}",
        _ => "unknown",
    }
}
```
<!-- /xr-source -->

- Tests the dynamic type; optionally binds a narrowed variable.

### 6.5 Guard Conditions `if`

<!-- xr-source:example 007-6-patterns-example-007 -->
```xray @check
fn size(x: i64) -> string {
    return match (x) {
        n if (n > 0 && n < 10) => "small positive",
        n if (n < 0) => "negative",
        _ => "other",
    }
}
```
<!-- /xr-source -->

- The guard must be `bool`; nullable values require an explicit comparison (see §2.3.3), identical to `if` / `while` condition rules.
- On guard failure, matching falls through to the next arm.

### 6.6 Multi-value Patterns

<!-- xr-source:example 007-6-patterns-example-008 -->
```xray @check
enum Color { Red, Yellow, Blue }

fn size(x: i64) -> string {
    return match (x) {
        1, 2, 3 => "small",
        _ => "other",
    }
}

fn tone(color: Color) -> string {
    return match (color) {
        Color.Red, Color.Yellow => "warm",
        _ => "other",
    }
}
```
<!-- /xr-source -->

- Alternatives are tried in source order; the first success skips the remaining alternatives of that arm.
- Every alternative must bind the same names with exactly the same static types. Bindings are immutable and belong to the common arm scope.
- After joining the successful bindings, the arm guard runs once. A false guard advances to the next arm without retrying the remaining alternatives of the current arm.
- Unguarded alternatives contribute coverage together; a guarded arm contributes no unconditional coverage.

### 6.7 Wildcard `_`

- Matches any value without binding.
- Typically used as the trailing default arm.
- Usable in destructuring to skip positions: `var [_, b, _] = arr`.

### 6.8 Variable-binding Patterns

<!-- xr-source:example 007-6-patterns-example-009 -->
```xray @check
fn describe(http_status: i64) -> string {
    return match (http_status) {
        200 => "ok",
        code if (code >= 400) => "error: ${code}",
        code => "other: ${code}",
    }
}
```
<!-- /xr-source -->

- A bare `Identifier` always matches and binds the value.

### 6.9 Destructuring Patterns

Array and tuple bindings follow §5.1.3. Anonymous-object destructuring, object patterns and struct destructuring are not syntax. Named payload-field patterns of ADT variants remain governed by §6.3 and are unaffected by removing structural objects.

<!-- xr-source:example 007-6-patterns-example-010 -->
```xray @check
fn divmod(a: i64, b: i64) -> (i64, i64) { return (a / b, a % b) }

var some_array = [1, 2, 3]
var [a, b, c] = some_array
var (q, r) = divmod(17, 5)

fn show(p: Array<i64>) {
    match (p) {
        [_, mid, _] => print(mid),
        [a, b, ..rest,] => print(a, b, rest),
        _ => print("short"),
    }
}
```
<!-- /xr-source -->

Array patterns match length: exactly the element count without `..rest`, and at least that count with a rest. Non-rest entries are bindings or wildcards; use guards for value tests. Maps provide no field pattern. Use nominal structs and ordinary field access for fixed fields. This change does not introduce or-pattern `|`.

### 6.10 Exhaustiveness and Match Failure

The values of a **closed type** can all be listed. The closed types are:

- enums, including ADT enums with payloads;
- `bool`;
- unions, whatever their members are, because `is T` covers a whole member;
- tuples whose elements are all closed types, also nested, such as `((Req, bool), Code)`.

Integers, floats, `rune`, `string`, arrays, structs, classes, nullable types and type parameters are not closed types, and neither is a tuple that contains one of them.

When the scrutinee is a closed type, every possible value needs an arm without a guard, or compilation fails with `E0371`:

- an unguarded `_` or a name covers every value at its position, and a guarded arm covers none;
- a literal, a range or another refutable pattern in a payload covers only the values that it matches;
- a union needs an `is T` arm for each member, or a `_`, also inside a tuple.

`E0371` points at the `match` keyword and lists up to three missing values in declaration order, with the members of a union in canonical order, followed by ` and more` when there are others. A variant without any arm is written `Enum.Variant`, and a payload that is covered in part shows the fields that are still open, such as `Ev.Fail { retry: false }`. A `bool` is written `true` or `false`, a tuple `(a, b)`, a union member `is T`, and a position that takes any value `_`.

<!-- xr-source:example 007-6-patterns-example-011 -->
```xray @check
enum Req { A, B, C }
enum Code { BadRequest, Unauthorized, NotFound }

fn message(req: Req, code: Code) -> string {
    return match ((req, code)) {
        (Req.A, Code.BadRequest) => "A: bad request",
        (Req.A, Code.Unauthorized) => "A: unauthorized",
        (Req.A, Code.NotFound) => "A: not found",
        (Req.B, _) => "B: failed",
        (Req.C, Code.NotFound) => "C: not found",
        (Req.C, _) => "C: failed",
    }
}
```
<!-- /xr-source -->

Without the last arm, two combinations have none:

<!-- xr-source:example 007-6-patterns-example-012 -->
```xray @error=E0371
enum Req { A, B, C }
enum Code { BadRequest, Unauthorized, NotFound }

fn message(req: Req, code: Code) -> string {
    return match ((req, code)) {      // error: missing '(Req.C, Code.BadRequest)', '(Req.C, Code.Unauthorized)'
        (Req.A, Code.BadRequest) => "A: bad request",
        (Req.A, Code.Unauthorized) => "A: unauthorized",
        (Req.A, Code.NotFound) => "A: not found",
        (Req.B, _) => "B: failed",
        (Req.C, Code.NotFound) => "C: not found",
    }
}
```
<!-- /xr-source -->

A union inside a tuple is checked by its members too:

<!-- xr-source:example 007-6-patterns-example-013 -->
```xray @check
type Value = i64 | string

fn show(value: Value, quoted: bool) -> string {
    return match ((value, quoted)) {
        (is i64 n, _) => "${n}",
        (is string text, true) => "'${text}'",
        (is string text, false) => text,
    }
}
```
<!-- /xr-source -->

Other types are not checked, and a value without an arm at runtime causes a fatal panic with code `E0442` (see §18.x). For them, always provide a `_` fallback.

---

## 7. Scoping and Name Resolution



### 7.1 Lexical Scoping and Hoisting

Xray uses **lexical scoping**: a name's visibility is determined entirely by the source code structure.

**Scope kinds**:

| Scope | Triggered by | Example |
|--|--|--|
| Module | Each `.xr` file | top-level `var` `const` `fn` `class` |
| Function / closure | Entering `fn` / arrow function | parameters + function body |
| Block | `{...}` | `if` `while` `for` `match` arm body |
| `scope` block | `scope { ... }` keyword | explicit lexical scope + structured concurrency (see §10.7) |
| `for` header | `for (var i=0; ...)` | `i` is visible only within the loop body |
| `catch` parameter | `catch (e)`, `catch (E.V { x })` | `e` and pattern binding `x` are visible only within the catch body |
| Class body | `class` definition | fields, methods |

**Hoisting rules**:

- Top-level `fn` `class` `struct` `interface` `enum` `type` are **hoisted** to the top of the current scope — they may be referenced before their textual definition.
- `var` / `const` are **not hoisted** — they must appear before any use.
- Duplicate names: declaring two same-named variables in the same scope is a compile error (nested scopes may shadow).

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-001 -->
```xray @error=E0372
main()                    // OK: uses the hoisted fn
fn main() { print("hi") }

var y = x                 // error: x is not declared yet
var x = 10
```
<!-- /xr-source -->

#### Shadow rules

A nested block may shadow a same-named variable in an outer scope:

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-002 -->
```xray @run
var x = 1
{
    var x = "hello"           // shadow: OK
    print(x)                 // hello
}
print(x)                     // 1
```
```output
hello
1
```
<!-- /xr-source -->

### 7.2 Closure Capture Semantics

A closure captures variables from outer scopes as **upvalues**.

#### Plain synchronous closures

Ordinary `var` captures retain a shared cell; copyable non-view `const` and ordinary read parameters are captured by logical value copy:

<!-- xr-source:example 008-7-scoping-and-name-resolution-example-003 -->
```xray @run
fn make_counter() -> fn() -> i64 {
    var count = 0
    return fn() -> i64 {
        count += 1                  // mutates the outer count
        return count
    }
}

var c = make_counter()
print(c())      // 1
print(c())      // 2
```
```output
1
2
```
<!-- /xr-source -->

- The closure and the original variable **share state**.
- After the outer scope exits, a captured variable remains alive through its closure cell/upvalue and the corresponding reference counts.
- Every read/write capture has exactly one shared cell. Outer assignments and
  every capturing closure access that same cell; the cell and each newly stored
  value follow ordinary strong-reference transfers and releases, with no hidden
  keepalive rule.
- The `var` of a C-style `for` head is one variable for all turns, so a closure that may outlive its turn cannot use it (`E0341`, §4.4).
- Once `move` has given the value of `x` away, a closure that uses `x` can no longer run, whether `x` is a `var`, a `const` or a `move` parameter: if it can still be called after the move, the move reports `E0382`. So where a function has `move x`, a closure that uses `x` cannot leave that function: returning it, storing it, or passing it to an `escaping` parameter reports `E0382` too. Let the closure use a `copy`, or give a `copy` away. A closure that `go` starts has a value of its own from the start, so this does not concern it.

#### Closure optimization

The compiler analyzes upvalues:
- read-only → may be implicitly copied (avoiding closure conversion).
- read/write → promoted to a closure box.
- See §17.5 for details.

#### XIR source closure admission

Ordinary closures capture according to the binding: local const and ordinary read parameters of copyable, non-view types produce logical value copies; local var retains one shared cell. Only lexically used free bindings are collected, once per binding. Shadowing, invisibility before initialization and for-header scope obey ordinary name resolution. Free variables needed by nested closures pass through each enclosing closure. An escaping closure cannot use a borrowed container (`E0383`) or a large borrowed value (`E0330`); let it use a `copy` with a name of its own (§2.14.3). Module names continue to use module state and authority rules rather than local environment snapshots.

The XIR source producer admits fn expressions and arrow closures with explicitly typed parameters. An omitted return annotation infers one exact type from return expressions at definition; all returns must agree and a non-unit result must cover every path. No parameter, constraint or effect is inferred from an invocation target or one instantiation. A closure cannot declare first-class generic parameters of its own. Enclosing type parameters and frozen constraints belong to its private implementation, specialized and rechecked with capture types on Checked before sealing.

Immutable value captures and ordinary var shared cells are admitted; unused external bindings do not enter environments. Shared cells permit only same-instance access, convey no Sendable or cross-worker capability, and retain the OPEN strong-cycle reclamation boundary in section 17.19. Ref/move/view captures and unadmitted noescape, Sendable or effect promises fail closed instead of becoming copies or implicit promises. Source functions and captures use only the XIR/environment path in section 17.18.

### 7.3 Ownership and `move`

Assignment, parameters and returns preserve logical copies of owned copyable values, and a borrowed container or a large value is kept with `copy` (§2.14.3). Copies of identity types refer to the same identity. `move x` guarantees transfer without copying and makes the source binding unavailable. Permitted source positions and loan restrictions are specified in §2.14.5, and parameter modes in §5.2.4.

The compiler may move implicitly at the last owning use on every path. An implicit move and explicit `move` have the same observable result, with release timing governed by §16.8. Implementation qualification for these optimizations and the complete syntax is specified in §17.

When an argument is the last use of its binding, the call transfers that ownership to the callee, even for a parameter of the default read mode. An owning use of that parameter in the callee (initializing a binding, assignment, return, or passing it on as an argument) takes that reference without making a copy. An argument that the caller still reads after the call keeps an ordinary logical copy, and the callee modifies its own copy. The transfer is a guarantee, not an optional optimization: it depends only on the caller's data flow and on the callee's uses of the parameter, so different spellings of the same data flow behave alike. Read-mode restrictions are unchanged; the callee still cannot modify the caller's value through the parameter or rebind it. Implementation qualification is specified in §17.

### 7.4 Cross-Task Data Transfer

Cross-task transfer requires `Sendable`. Copyable Sendable values preserve independent logical copies, while Sendable classes and synchronization handles preserve identity. Copyable values can be passed as explicit arguments without an additional marker. `move` can guarantee transfer without copying, and noncopyable Sendable resources obey consuming-parameter rules.

A `go` closure cannot capture an outer `var`, including read-only uses. Pass the required value as an explicit argument. Shared mutable identities are accessed through synchronized operations of `Channel`, `Atomic`, `sync.Mutex` or `sync.RwLock`. Initialization, publication and reachable identities of a module `const` follow §5.1.2, §16.9 and the synchronization rules of its identity types.

To mutate a value parameter, first create a mutable local binding with `var own = copy value`. That binding holds a logical copy and mutations obey value semantics. Current qualification of cross-task entry points and synchronization primitives is specified in §17.

### 7.5 Memory Management and Object Lifetime

On scope exit, bindings release the values they own under §16.8, excluding bindings whose ownership has transferred. Releasing the final strong reference starts reference-counted destruction. A loan preserves its owner's lifetime and acquires no independent ownership.

Objects can refer to each other in a cycle. Reference counting does not release the objects of a cycle, and nothing collects them, neither at the end of a task nor while the program runs. One of the references has to go: make it a `Weak<T>`, set the field to `null`, take the object out of its container, or offer a method that closes the group. §16.3 has the rules.

A READ struct method value `receiver.method` evaluates the receiver once at binding and saves its logical value snapshot without executing the method body. The callable signature contains only explicit parameters and the result, after substituting the struct arguments. Later writes to the original binding do not change the snapshot; identity handles retain their identity semantics. Private/protected access is checked at binding; a declaring body may explicitly return an authorized callable without granting callers direct member access. The callable remains subject to its originating Instance's revocation and cleanup, with no implicit Sendable/no_suspend promise. Ref receivers must not degrade to READ binding. An escaping method value takes its receiver along, under the rules of a closure: the receiver cannot be a borrowed container (`E0383`), a large borrowed value (`E0330`) or a value that cannot be copied (`E0383`). A method value that is only used during the call is not restricted.

---

## 8. Error Handling

> Implementation reference: `src/xir/xxir_local_errors.inc.c` (error signatures), `src/xir/xxir_source_catch.inc.c` (`catch`), `src/xir/xxir_source_cleanup.inc.c` (`defer`), `src/xir/xxir_error_value.inc.c` (error values).

### 8.0 Business errors and fatal faults

Xray separates two channels:

| Channel | Syntax | Purpose |
|--|--|--|
| Value errors | `throws(E)`, `throw`, `try`, `catch` | Business errors and recoverable failures |
| Panic | No handler syntax | Faults such as an out-of-bounds access or division by zero terminate the process at the fault (§8.2.1) |

- An error is an enum value. Propagation preserves its type and payload.
- **Signatures determine error types**: omitting `throws` means `Never`, a guarantee of no business errors. `throws(E)` declares the permitted escaping error type; `throws(Error)` permits every error. See §2.2 and §5.2 for signatures and callable types.
- **Checking is local**: each function is checked using its body and callee signatures, without inspecting callee bodies or whole-program error inference. A named function without a clause never acquires an inferred throwing signature; see §5.2 for closures.
- Calls, awaits and scope exits propagate business errors by default. The signature must cover any remaining errors. Using `try?`, `try!` or a `try` statement without a business-error source reports `E0336`.
- **Panic stays outside signatures**: a non-throwing function may still panic; `try?` never absorbs panic.
- A possible panic adds no status check to a successful call. Only declared business errors and cancellation delivered at suspension points require status propagation.
- **`defer` replaces `finally`**: cleanup belongs to the nearest real `{}` block and must statically have no escaping business errors (`E0387`, §8.3.1).

This chapter specifies the target language rules of Task329. Smoke results determine example execution support; successful document generation does not establish implementation of `throws`, the new Task shape, or the new diagnostics.

### 8.1 Value-return error channel

#### 8.1.1 `throw` statement

`throw expr` raises an enum error value. Its actual value must be an enum variant; its static type may be a concrete enum, the built-in `Error`, or an ordinary type parameter whose `Error` constraint is proved at definition:

<!-- xr-source:example 009-8-error-handling-example-001 -->
```xray @check
enum AppErr { NotFound, InvalidInput { message: string } }

throw AppErr.NotFound                       // ✅ simple enum variant
throw AppErr.InvalidInput { message: "bad format" } // ✅ ADT enum variant with payload
```
<!-- /xr-source -->

After a throw:

```
throw point → deliver an independently owned error value → return up the call stack → run static cleanup regions on every crossed scope edge → catch handles → otherwise keep returning → top-level diagnostic
```

- No stack frame unwinding (unlike traditional exception unwinding)
- No object allocation and no stack unwinding on the happy path; call boundaries that may propagate or catch errors go through only a predictable error-flag branch
- Unhandled top-level errors print `[Uncaught Error] <enum value>`, exit code = 1

Debugger caught/uncaught classification of value-return errors uses the synchronous call chain of the current logical execution flow. Selection of a catch in that flow is caught; escape from the authenticated Instance root or current Task root is uncaught. A stored Task error rethrown by await in another flow is classified again in that awaiting flow. A Task failure therefore does not imply whole-program failure. Observation precedes actual throw delivery, handler execution, and cleanup effects. Classification requires complete Source route facts and authenticated execution boundaries; missing facts or unauthenticated native boundaries remain unknown and cannot establish uncaught.

A same-proof mixed debug Program must receive the generator's current observation descriptor, verify selected native callbacks and frame offsets, and own copied registration metadata; missing or old protocols are rejected before execution. The protocol provides pre-instruction Source origins and resolved callee, instruction ordinal and invoke facts after ordinary CALL preparation. The receiver owns those primitives and still requires actual child ENTER, complete executor binding, frame identity, thread and depth to prove admission. It neither reads ancestor execution state nor lends an ancestor CallView. Complete authenticated Source routes and origin coverage support all, caught and uncaught across the real synchronous VM/native chain. Recursion uses actual frame identities, and Task roots do not cross to a future await receiver. Incomplete origin coverage rejects all; incomplete handler routes reject caught/uncaught. Failed configuration preserves the previous filters. An admitted all filter retains UNKNOWN for a missing handler route rather than guessing uncaught. Generated-native stops precede the instruction for the original Source throw, including local jumps and lexical error exits. Continuation executes that instruction once; propagated returns and the internal dispatcher are not new Source throws. An owned exception snapshot retains native frame identity, Source instruction and enum value without native locals or execution state, and does not guarantee subsequent cleanup or handler completion. Canonical Source launch may receive a same-proof native ProgramSpec, current descriptor, selection and code lease from a trusted host provider. Failures are closed without VM fallback; after successful receiving only the last real code owner releases the lease. All entries may select native without an unused VM entry. Restart receives anew and preserves the old stop on failure. Detached execution uses its independent owner and original code lease after adapter disposal. JSON stacks project only authenticated Source coordinates already in the snapshot, without native locals or machine addresses. Native instruction breakpoints, startup pauses with a native initializer or entry and manual pauses in a native-only program are explicitly unsupported. Arbitrary native source stepping, dynamic-library CLI loading and full safety qualification are not granted.

#### 8.1.2 `try` / `catch`

<!-- xr-source:example 009-8-error-handling-example-002 -->
```xray @check
enum IOErr { Timeout, Refused { reason: string } }

fn connect(host: string) throws(IOErr) { throw IOErr.Refused { reason: host } }

try {
    connect("example.com")
} catch (e) {
    match (e) {
        IOErr.Timeout => print("timeout"),
        IOErr.Refused { reason } => print("refused: " + reason),
    }
}
```
<!-- /xr-source -->

**Execution order**:

1. Run the `try` block.
2. If a `throw` escapes, try each `catch` clause in declaration order; the first match runs its body.
3. If no `catch` matches, the error keeps propagating up the call stack.

**Typed catch and multiple catch clauses**:

A `catch` variable may be typed `catch (e: T)`; the runtime uses `is T` to test the enum type. Multiple `catch` clauses are matched in declaration order:

<!-- xr-source:example 009-8-error-handling-example-003 -->
```xray @check
enum NetErr { Timeout, Refused }
enum DbErr { ConnLost, QueryFailed { query: string } }

fn riskyIO() throws(Error) { throw NetErr.Timeout }

try {
    riskyIO()
} catch (e: NetErr) {
    print("network:", e)
} catch (e: DbErr) {
    print("database")
} catch (e) {
    print("unexpected")
}
```
<!-- /xr-source -->

**Rules**:
- An untyped `catch (e)` is the catch-all and matches every remaining business error. Its binding has the concrete error enum type when declaration-site contracts, type arguments and lexical handling leave exactly one concrete enum reachable after complete coverage by inner handlers and earlier clauses. Partial patterns do not remove an entire enum. The binding has type `Error` for multiple types, unresolved error parameters, open `Error`, or no reachable errors.
- A typed `catch (e: SomeErr)` matches only when the error value satisfies `is SomeErr`, where `SomeErr` is a concrete enum error type.
- Multiple `catch` clauses are tried in declaration order; the first match wins.
- If every typed clause fails and there is no catch-all, the error continues propagating.
- A `try` statement requires at least one `catch` clause.

The built-in `Error` is an owned value type containing only enums. Converting an enum to Error preserves its concrete nominal identity, generic arguments, active variant, and payload; copying, storing, returning, and rethrowing obey the same value-ownership rules. Error grants no arbitrary field, construction, or visibility authority and does not implicitly prove `Sendable`. Accessing a concrete variant payload requires authorized type narrowing. Ordinary generic conversion is checked against constraints at definition and rechecked after specialization; a concrete enum at a call site cannot supply a missing definition-time proof.

Catch bindings are visible only in their handler, and both the binding and its value-semantic portion are read-only. Create a local logical copy with `var local = e` when rebinding is needed. Every handler undergoes complete static checking even when the try body has no error predecessor: invalid names, types, generic constraints, visibility, initialization, and read-only writes must still be rejected. An unexecutable constructor handler is checked from the initialization state at try entry; writes inside it cannot establish initialization in the normal successor. Branches and loops within the handler follow the ordinary must/may initialization rules. Handler returns still participate in the enclosing function's return-type inference.

**Enum variant pattern catch**:

An ordinary `catch` header is always parenthesized. Inside the parentheses, an identifier followed by `:` or `)` is a binding (`catch (e)`, `catch (e: T)`); anything else is an enum variant pattern:

<!-- xr-source:example 009-8-error-handling-example-004 -->
```xray @check
enum DbErr { ConnLost, Timeout, QueryFailed { query: string, code: i64 } }

fn runQuery() throws(DbErr) { throw DbErr.Timeout }
fn retry() { print("retry") }

try {
    runQuery()
} catch (DbErr.QueryFailed { query, code: 500..=599 }) {
    print("server rejected:", query)
} catch (DbErr.ConnLost, DbErr.Timeout) {
    retry()
}
```
<!-- /xr-source -->

- Every alternative is `Enum.Variant` or `Enum.Variant { fields }`, optionally module-qualified; field sub-patterns follow §6 (literals, ranges, nested enums, `_`, and bindings). A payload variant must write its braces, and `{}` tests only the tag; a unit variant cannot use `{}`.
- Comma-separated alternatives must belong to one enum type. The first alternative determines the handler's enum type. An Error carries no static type arguments, so a generic enum must state all of its type arguments there (for example `Event<string>.Failed { message }`); later alternatives must name the same declaration, take omitted type arguments from that type, and must repeat explicit ones exactly.
- The handler first tests whether the error value has that enum type, then tries the alternatives in source order. A type, variant, literal, or range mismatch continues with the next `catch` clause; if none matches, the original error keeps propagating unchanged. A pattern handler needs no exhaustiveness and never raises a match failure (`E0442`).
- All alternatives must bind the same names with exactly the same static types. Pattern bindings are read-only and visible only in their handler, like a catch binding.
- A single identifier is a catch-all binding except for uppercase-leading names and bare `_`. A single uppercase-leading identifier such as `catch (NetErr)` reports `E0334` with a suggestion to write `catch (e: NetErr)`; it is neither a type filter nor a binding. `_`, literals, ranges, tuples, objects, arrays and `is` type patterns are not catch heads.
- A `catch` clause requires a parenthesized header.
- Generic enum targets are checked against their constraints at definition. An unexecutable pattern handler still receives complete name, type, constraint, visibility, field, and binding checks.

<!-- xr-source:example 009-8-error-handling-example-005 -->
```xray @error=E0334
enum NetErr { Failed }
fn work() throws(NetErr) { throw NetErr.Failed }
fn main() {
    try { work() } catch (NetErr) { print("failed") } // error: use catch (e: NetErr)
}
main()
```
<!-- /xr-source -->

#### 8.1.3 Rethrowing and error conversion

A `catch` block may rethrow the original error or throw a different enum variant:

<!-- xr-source:example 009-8-error-handling-example-006 -->
```xray @check
enum LowErr { Fail }
enum HighErr { Upstream }

fn lowLevelCall() throws(LowErr) { throw LowErr.Fail }

try {
    lowLevelCall()
} catch (e: LowErr) {
    print("low-level failed")
    throw HighErr.Upstream
}
```
<!-- /xr-source -->

#### 8.1.4 Recommended enum error design

Define business errors as ADT enums with context-carrying payloads:

<!-- xr-source:example 009-8-error-handling-example-007 -->
```xray @check
enum HttpErr {
    NotFound { message: string },
    ServerError { code: i64, message: string },
    Timeout,
}

enum ParseErr {
    Empty,
    InvalidChar { value: string, offset: i64 },
    Overflow,
}

struct User { id: i64 }

fn fetchUser(id: i64) throws(HttpErr) -> User {
    if (id <= 0) { throw HttpErr.NotFound { message: "user not found" } }
    return User{id: id}
}

try {
    var user = fetchUser(-1)
} catch (e: HttpErr) {
    match (e) {
        HttpErr.NotFound { message: msg } => print("404:", msg),
        HttpErr.ServerError { code, message: msg } => print(string(code) + ":", msg),
        HttpErr.Timeout => print("timeout"),
    }
}
```
<!-- /xr-source -->

ADT enums allow `match` to check exhaustiveness at compile time.

#### 8.1.5 Errors and coroutine boundaries

`go f(...)` records the return and declared error types of `f` in `Task<T, E>`; the default error argument is `Never`. Spawning does not propagate the child's business errors to the caller, and an independent child failure does not automatically cancel its parent.

- `await t` returns `T` on success and propagates business errors as `E`. A cancelled child starts cancellation unwinding in the waiter (§10.3). A panic in any task immediately terminates the process.
- `t.awaitResult()` returns `Success`, `Error` or `Cancelled` of `TaskResult<T, E>` without rethrowing business errors. The waiter itself can still be cancelled.
- Default scope cancels siblings on child failure. Isolated scope lets siblings continue and aggregates child business errors as `TaskFailures<E>`. Both forms drain all members before exit. Body errors B and child errors E form `B | E` and `B | TaskFailures<E>` respectively, for the enclosing signature or a catch clause to cover. See §10.7.

<!-- xr-source:example 009-8-error-handling-example-008 -->
```xray @check
fn fetch(url: string) -> string { return url }

var task = go fetch("https://a")
var value = await task
var outcome = task.awaitResult()
```
<!-- /xr-source -->

Waiting on a child that ended `Cancelled` makes the waiter itself enter cancellation unwinding, exactly as cancellation of the current task does. Either way the task runs its defers and unwinds; no catch can intercept it and it is not part of that function's error signature (§10.3, §10.4). Only `awaitResult()` / `poll()` return cancellation as the value `TaskResult.Cancelled`.

#### 8.1.6 `try` expressions and local error checking

Ordinary calls propagate business errors by default. `try? expr` converts a business error to `null`. `try! expr` raises a panic carrying the original error. The expressions act on business errors.

Each expression covers the entire following expression, bounded by parentheses, argument separators and statement endings. Combine `try?` with `??` as `(try? expr) ?? fallback`.

<!-- xr-source:example 009-8-error-handling-example-009 -->
```xray @run
enum ParseErr { Empty }
fn parse(s: string) throws(ParseErr) -> i64 {
    if (len(s) == 0) { throw ParseErr.Empty }
    return 42
}
fn forward(s: string) throws(ParseErr) -> i64 { return parse(s) }
fn main() throws(ParseErr) {
    print(forward("ok"))
    print((try? parse("")) ?? 8080)
    print(try! parse("ok"))
}
main()
```
```output
42
8080
42
```
<!-- /xr-source -->



Catch clauses handle matching business errors from the body of `try { }`. Its region excludes closure bodies, nested functions and its own handlers. A nested handler can still belong to an outer protected region. The enclosing function must declare errors that can still escape. Entry-file statements and module-state initializers propagate at their entry boundaries (§5.2.8). The entry file can call `main()` directly, and `main` is checked as an ordinary function.

A business error that escapes beyond the function signature reports `E0331`.

<!-- xr-source:example 009-8-error-handling-example-011 -->
```xray @error=E0331
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn caller() { fail() } // error: undeclared escaping error
fn main() { caller() }
main()
```
<!-- /xr-source -->

`try?`, `try!` and a `try` statement report `E0336` when they have no business-error source.

Sources include direct `throw`, calls declared to throw, and `await` or `scope` exposing business errors. The check uses declared signatures at the definition site: a call whose error type is `Never` does not count, and one whose error type mentions an unsubstituted type parameter counts as throwing, so instantiating that generic body with `Never` does not reject the body. A redundant marker at a caller that sees the complete `Never` instantiation still rejects. Actually evaluated arguments, defaults and generated initializers contribute their authentic error contracts. Nested function or closure definitions and the statement's own handlers do not contribute body sources. An inner `try?`, `try!` or ordinary catch consuming an error does not erase a source already present in an outer body; E0336 is not dead-handler analysis. Waiting on a `Task<T, Never>` is written `await t`, and sending on a channel takes no `try` either: the returned value reports a closed channel (§10.5).

<!-- xr-source:example 009-8-error-handling-example-014 -->
```xray @error=E0336
fn add(a: i64, b: i64) -> i64 { return a + b }
fn main() {
    print(try? add(1, 2))   // error: redundant try
}
main()
```
<!-- /xr-source -->

<!-- xr-source:example 009-8-error-handling-example-014-await -->
```xray @error=E0336
fn worker() -> i64 { return 1 }
fn main() {
    var t = go worker()
    print(try! await t)     // error: redundant try, the task cannot fail
}
main()
```
<!-- /xr-source -->

### 8.2 Panic channel

#### 8.2.1 What is a panic

A panic represents a **program bug or runtime invariant violation**, not business logic:

- Array out-of-bounds access
- Integer division by zero
- Non-exhaustive match
- Null reference dereference
- Runtime type assertion failure
- Reading a value of the current module before its initializer ran (`E0505`, §11.6)
- Waiting for another thread while holding an OS lock (`E0445`, §10.9)

A panic terminates the process at the fault in every task, test and embedding host. It does not unwind the stack, run pending `defer` blocks or release live owners. Hosts that need isolation run the program in a child process. Static checking rejects `catch panic` (`E0337`).

Physical failures such as allocation failure and reference-count overflow use the same fatal exit. During compile-time evaluation the evaluator reports a diagnostic at the `comptime` expression, releases its own resources and keeps the compiler alive.

An out-of-bounds index terminates the process before the caller receives a result.

<!-- xr-source:example fatal-index -->
```xray @check
fn item(a: Array<i64>, i: i64) -> i64 {
    return a[i]
}
print(item([1, 2, 3], 9))
```
<!-- /xr-source -->

A task fault terminates the process. The waiter receives no panic result.

<!-- xr-source:example fatal-task -->
```xray @check
fn worker(n: i64) -> i64 {
    return 42 / n
}
const task = go worker(0)
print(await task)
```
<!-- /xr-source -->

Standard output retains `before`. The program never prints `cleanup`.

<!-- xr-source:example fatal-defer -->
```xray @check
fn readAt(i: i64) {
    const values = [1, 2, 3]
    defer { print("cleanup") }
    print("before")
    print(values[i])
}
readAt(9)
```
<!-- /xr-source -->

#### 8.2.4 Panic diagnostics

The runtime flushes standard output, writes the main diagnostic to stderr and exits with code 1. See §8.2.5 for a double fault during cancellation.

```
[Uncaught Panic] E<code>: <message>
```

When the panic occurs in a `defer` that runs while a business error propagates (§8.2.5), print the replaced error on the line immediately after the main diagnostic. Format `<original error value>` using the business-error value format in §8.1.1. Omit the line when no error was replaced:

```
[Replaced Error] <original error value>
```

For example, division by zero prints `[Uncaught Panic] E0420: division by zero`,
and an out-of-bounds write prints
`[Uncaught Panic] E0430: array index out of range: 9 (length 3)`.

**Backend contract**: the VM (`xray run`) and AOT (`xray build`) produce
**byte-identical** observable results for the same fault — exit code, stdout (including
which `defer` blocks ran), the main stderr diagnostic and the optional `[Replaced Error]`
line (the code, message and error value come from shared formatters). The contract
covers exactly that surface.

**Presentation details, outside the contract**:

- The **stack trace** is an opt-in diagnostic, off by default. With
  `XRAY_BACKTRACE=1` the VM appends a `Stack trace:` frame list after the report
  line; the AOT native path carries no unwind state and appends nothing. Keeping
  the trace off by default is exactly what lets the two backends' default output
  agree.
- **Colour** follows whether stderr is a TTY: the `[Uncaught Panic]` tag is bold
  red on an interactive terminal and plain text when piped or redirected.

> Compare the value-return channel (§8.1.1): an uncaught top-level error prints
> `[Uncaught Error] <enum value>` and likewise exits 1. The two channels share
> the `[Uncaught Error]` / `[Uncaught Panic]` prefix style.

#### 8.2.5 Panic during cleanup

A panic during `defer` terminates the process immediately, without further cleanup. Normal scope exit uses the main diagnostic in §8.2.4. Two contexts provide additional information.

- During business-error propagation the diagnostic includes `[Replaced Error]` and the original error value. The exit code is 1.
- During cancellation unwinding this is a double fault. The exit code is 70. The diagnostic preserves the new panic code and message, the cleanup context and the cancellation.

### 8.3 `defer` — resource cleanup

`defer` runs on block fallthrough, `break`, `continue`, `return`, business-error propagation and cancellation unwinding. A panic triggers no cleanup. See §4.9 for syntax.

A cleanup block reads its outer bindings at exit. Each variable that it reads must hold a value on every exit path that runs it: leaving after a move of the variable without assigning it again reports `E0396` (§4.9). Code that needs a registration-time value must create an explicit copy first. This rule is independent of the error-channel rules below.

<!-- xr-source:example 009-8-error-handling-example-019 -->
```xray @check
enum FetchErr { Empty }

class Conn {
    read() -> string { return "" }
    close() { print("closed") }
}

fn fetch() throws(FetchErr) -> string {
    var conn = Conn()
    defer { conn.close() }                   // conn is guaranteed to close

    var data = conn.read()
    if (len(data) == 0) {
        throw FetchErr.Empty                 // defer still runs
    }
    return data
}
```
<!-- /xr-source -->

**Rules**:
- `defer` belongs to the nearest real `{}` block; a top-level function-body `defer` still runs when the function exits
- Multiple `defer`s in the same block run in **LIFO** order
- `defer` covers fallthrough, `break`, `continue`, `return`, business-error propagation and cancellation unwinding.
- A `defer` in a loop body runs as each iteration exits
- No business error may escape a `defer` body (see §8.3.1)
- A `defer` body may suspend, also while a cancelled task unwinds; cancellation is masked while it runs. The `defer` body of a generator function is the exception: it must not directly or transitively suspend or create a task (`E0392`)
- `return` and any `break` / `continue` that crosses the cleanup boundary are illegal (`E0395`); a local jump within a cleanup-owned loop is legal
- The compiler expands a `defer` body in place at every exit of its block; no closure, callback object, or dynamic defer stack is generated

#### 8.3.1 `defer` and errors

A `defer` is a cleanup edge. No business error may escape its body, and a new business error from cleanup cannot replace an error already in flight. Panics follow Rule D3.

**Rule D1 (static)**: the escaping error type of the cleanup body must be `Never`, otherwise report `E0387`. Checking uses the cleanup body and callee signatures, including `throws(E)` on indirect callable values. Unknown errors are not accepted through a runtime fallback. A cleanup API without `throws` guarantees no business errors.

**Rule D2 (satisfaction)**: use non-throwing cleanup APIs or handle their errors completely inside the cleanup. The valid and invalid examples are separate:

<!-- xr-source:example defer-must-not-throw -->
```xray @run
enum CloseErr { Failed }
fn close() throws(CloseErr) { throw CloseErr.Failed }
fn main() {
    defer {
        try { close() } catch (e: CloseErr) { print("close failed") }
    }
    print("body")
}
main()
```
```output
body
close failed
```
<!-- /xr-source -->



<!-- xr-source:example 009-8-error-handling-example-021 -->
```xray @error=E0387
enum CloseErr { Failed }
fn close() throws(CloseErr) { throw CloseErr.Failed }
fn main() {
    defer { close() } // error: error escapes cleanup
}
main()
```
<!-- /xr-source -->

**Rule D3 (panic)** A cleanup body may still panic. Section 8.2.5 applies.

### 8.4 Optional and error handling

`T?` denotes the language item `Optional<T>`; every layer has an independent presence tag, without decomposing into a union with null. `T | null` rewrites to `T?` only at the syntax boundary. Ordinary `Optional<Optional<T>>` does not flatten (§2.5). Use Optional for presence or absence without a failure reason; use `throws(E)` and `throw` when the reason matters.

`try?` has a specific result rule: a non-Optional operand of type `T` yields `T?`; an operand already typed `Optional<U>` keeps that type, without adding an outer layer or recursively flattening existing layers. Business errors become `null` and successful values are preserved. It catches neither panic nor cancellation unwinding.

<!-- xr-source:example 009-8-error-handling-example-022 -->
```xray @run
enum LookupErr { Failed }
fn lookup(ok: bool) throws(LookupErr) -> i64? {
    if (!ok) { throw LookupErr.Failed }
    return 7
}
fn main() {
    var found: i64? = try? lookup(true)
    print(found ?? 0)
    print((try? lookup(false)) ?? 0)
}
main()
```
```output
7
0
```
<!-- /xr-source -->



A negative input is a recoverable business error. Zero terminates the process at the division.

<!-- xr-source:example fatal-business -->
```xray @check
enum InputError { Negative }
fn checked(n: i64) throws(InputError) -> i64 {
    if (n < 0) { throw InputError.Negative }
    return 12 / n
}
try { print(checked(-1)) } catch (e) { print("negative") }
```
<!-- /xr-source -->

If users can supply zero, check the divisor and report a declared error before dividing.

<!-- xr-source:example checked-divisor -->
```xray @check
enum ArithmeticError { Zero }
fn divide(a: i64, b: i64) throws(ArithmeticError) -> i64 {
    if (b == 0) { throw ArithmeticError.Zero }
    return a / b
}
print(try? divide(10, 0))
```
<!-- /xr-source -->

When an index outside the array is expected, the function can return an optional value.

<!-- xr-source:example checked-index -->
```xray @check
fn at(a: Array<i64>, i: i64) -> i64? {
    if (i < 0 || i >= len(a)) { return null }
    return a[i]
}
print(at([1, 2, 3], 10) ?? -1)
```
<!-- /xr-source -->

### 8.5 Decision tree: which mechanism to choose

Choose by "**how the caller has to handle the failure**":

```
Does the caller need to handle the failure?
│
├─ No (fatal / unrecoverable / program bug)
│   ↓
│   panic (the process ends at the fault)
│
├─ Yes, with structured causes
│   ↓
│   throw <enum>, catch to handle (low-overhead value-return channel)
│
├─ Yes, but the failure simply means "no value"
│   ↓
│   T? + ?? / ?.
│
├─ Yes, and the function has ≥3 normal states
│   ↓
│   User ADT enum directly as the return type
│
└─ Yes, returning multiple co-equal values (not success/failure)
    ↓
    tuple (a, b, ...)
```

Reference table:

| Case | Recommended | Example |
|--|--|--|
| Business errors, recoverable failures | `throw <enum>` + `catch` | `throw ParseErr.Empty` |
| Map lookup, optional fields | `T?` | `map.get(k) -> Value?` |
| Runtime fault | Panic terminates the process | Array bounds, division by zero |
| Multi-branch result | enum | `nextEvent() -> NetEvent` |
| Primary result + metadata | tuple | `parse(s) -> (Ast, i64)` |

### 8.6 Common patterns

#### Pattern 1: enum errors + defer for resource cleanup

<!-- xr-source:example 009-8-error-handling-example-023 -->
```xray @run
enum ConnErr { Refused, Timeout }

// A tiny stand-in "connection" so the example runs on its own.
class Conn {
    alive: bool
    init(alive: bool) { this.alive = alive }
    isAlive() -> bool { return this.alive }
    close() { print("closed") }
}

fn fetchData(alive: bool) throws(ConnErr) -> string {
    var conn = Conn(alive)
    defer { conn.close() }             // runs whether we succeed or throw
    if (!conn.isAlive()) { throw ConnErr.Timeout }
    return "payload"
}

fn main() {
    try {
        print(fetchData(true))         // prints closed, then payload
    } catch (e: ConnErr) {
        print("connection error")
    }
}

main()
```
```output
closed
payload
```
<!-- /xr-source -->



#### Pattern 2: throw + catch for library APIs

Current implementation qualification of complete type and operation families is specified in §17.

#### Pattern 3: `??` for default values

<!-- xr-source:example 009-8-error-handling-example-024 -->
```xray @check
struct Config { port: i64 }
struct User { name: string }

fn findUser(id: i64) -> User? { return null }

fn start(config: Config?, guestUser: User) {
    var port = config?.port ?? 8080
    var user = findUser(7) ?? guestUser
}
```
<!-- /xr-source -->

### 8.7 Worked Examples

These self-contained target-language examples state expected stdout in `output` blocks; VM/AOT smoke gates must establish execution support.

#### Example 1: `throw` / `catch` / `match`

<!-- xr-source:example 009-8-error-handling-example-026 -->
```xray @run
enum ParseErr { Empty, BadChar { value: string } }

fn parseDigit(s: string) throws(ParseErr) -> i64 {
    if (len(s) == 0) { throw ParseErr.Empty }
    if (s == "x") { throw ParseErr.BadChar { value: s } }
    return 42
}

fn main() {
    try {
        print(parseDigit(""))
    } catch (e: ParseErr) {
        match (e) {
            ParseErr.Empty => print("empty input"),        // prints empty input
            ParseErr.BadChar { value: c } => print("bad char:", c),
        }
    }
}

main()
```
```output
empty input
```
<!-- /xr-source -->



#### Example 2: `defer` order (LIFO) on the error path

<!-- xr-source:example 009-8-error-handling-example-027 -->
```xray @run
enum E { Boom }

fn work() throws(E) {
    defer { print("defer 1") }
    defer { print("defer 2") }
    print("body")
    throw E.Boom                             // defers still run when throwing
}

fn main() {
    try { work() } catch (e) { print("caught") }
}

main()
```
```output
body
defer 2
defer 1
caught
```
<!-- /xr-source -->

---

## 9. Generics

> Implementation reference: `src/hir/xhir_tree_infer_solve.inc.c` (inference of type arguments), `src/xir/xxir_generic.c` and `src/xir/xxir_specialize.c` (specialization, see §17.11).

### 9.1 Type Parameter Syntax `<T>`

<!-- xr-source:grammar 010-9-generics-grammar-01 -->
```ebnf
TypeParams ::= '<' TypeParam (',' TypeParam)* ','? '>'
TypeParam  ::= Identifier (':' Type ('&' Type)*)?         // constraints use ':', multiple use '&'
ConstraintList ::= Type ('&' Type)*               // intersection constraints joined by '&'
TypeArgs    ::= '<' Type (',' Type)* '>'
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
```
<!-- /xr-source -->

<!-- xr-source:example generics-basic -->
```xray @check
// Generic function
fn identity<T>(x: move T) -> T {
    return x
}

var a = identity<i64>(42)
var b = identity("hello")               // T inferred as string

// Generic class
class Box<T> {
    value: T
    init(v: move T) { this.value = move v }
    get() -> T where T: Copyable { return copy this.value }
}

var b1 = Box<i64>(42)
var b2 = Box<string>("hi")

// Multi-parameter generic
class Pair<K, V> {
    key: K
    value: V
    init(k: move K, v: move V) {
        this.key = move k; this.value = move v
    }
}

// Generic interface
interface Ranked<T> {
    rank(item: T) -> i64
}

// Generic type alias: transparent syntax substitution, not a new type
type PairAlias<T> = (T, T)
```
<!-- /xr-source -->

Generic `type` aliases use `AliasTypeParams`: only a name list is allowed, with
no constraints. At each use site, the type arguments are substituted directly
into the alias RHS, so `PairAlias<i64>` is equivalent to `{ first: i64, second:
i64 }`. This happens at compile time and creates no runtime metadata,
monomorphization instance, or AOT branch; cyclic aliases are rejected.

### 9.2 Type Constraints: `<T: Constraint>` and Intersection Constraints `&`

Methods may declare their own type parameters, such as `map<U>(value: U)` inside `struct Box<T>`. Enclosing and method parameters have distinct declaration identities; method parameters cannot duplicate or shadow enclosing type parameters. In `Box<i64>.make<string>(value)`, the first argument group belongs to the type and the second to the static method. An instance call `box.map<string>(value)` obtains enclosing arguments from the receiver type. Explicit method function values use the same grouping: `Box<i64>.make<string>` and `box.map<string>`. Explicit lists must be complete; partial explicit lists are not filled automatically and one group cannot substitute for another. Wholly omitted call lists infer through original signatures and type evidence under §9.3. Contextual inference of method function values remains part of the later complete target.

Ordinary generic method signatures, bodies, defaults and nested closures are checked against both declared constraint scopes at definition time, even when unused; future arguments grant no additional capabilities. Defaults and captures inherit their original type-parameter identities and authority. Specialization substitutes only Checked parameters and rechecks before Lowered; ordinary instances exist before Program sealing. An instance method value evaluates and saves its receiver once, while a static value has no receiver. Both retain the full indirect-call signature and ordinary value ownership, effect, suspension and failure-cleanup rules.

Anonymous object shapes are not generic constraints. Declare a named interface for member capabilities and require the argument type to implement it explicitly. Existing built-in predicates and other constraint rules remain.

Xray's constraint syntax uses a colon `:` uniformly, with multiple constraints joined by `&` (read as "must satisfy simultaneously"). It **does not use** Java/TS `extends` / `implements` as constraint keywords.

<!-- xr-source:example generics-constraints -->
```xray @check
// Single constraint
fn first<T: Comparable>(a: move T, b: T) -> T {
    return a
}

// Multiple constraints (intersection) — T must satisfy Comparable, Hashable, and Stringable
fn passThrough<T: Comparable & Hashable & Stringable>(x: move T) -> T {
    return x
}

// Multiple type parameters, each independently constrained
fn pickValue<K: Hashable, V>(k: K, v: move V) -> V {
    return v
}
```
<!-- /xr-source -->

**Comparison constraints.** `Equal` and `Comparable` are built-in predicates. Types cannot declare them with `implements`. `<T: Equal>` and `where T: Equal` express the same requirement and combine with all other constraints. The compiler checks each generic body at its definition. Even an unused function must prove the requirements of each comparison.

- `T: Equal` permits `==`, `!=` and `expectEqual` on two values of `T`. Numbers, `string`, `bool`, `rune`, enums without payloads and types providing `==` satisfy it. `Array<T>` and `T?` satisfy it when `T` does. `x == null` tests only the outer presence tag (see §2). `Equal` alone grants neither ordering nor hashing.
- `T: Comparable` requires `<` and implies `Equal`. Numbers, strings and user types providing `<` satisfy it. `bool` and `rune` have an order only for sorting and derived field comparison. Arrays and nullable values do not support `<`.
- A tuple satisfies `Equal` when every member does. The same rule applies to `Comparable`. This rule does not give `Map`, `Set` or union types value equality. For user types the requirements depend on the chosen operator and actual type arguments (§5.9).

**Closed Atomic type predicates (frozen 2026-10-05; implementation pending)**: canonical prelude `AtomicValue` is exactly `{i64, f64, bool}`, `AtomicNumber` exactly `{i64, f64}`, and `AtomicBoolean` exactly `{bool}`. Number/Boolean entail Value, and Value entails Sendable. They grant no extra interface, member, reflection or construction permission, or implicit Equal proof. Users cannot implement these canonical predicates or declare a type with one of these names.

Type uses, construction and common methods of `Atomic<T: AtomicValue>` require a Value proof at definition time. Method `where T: AtomicNumber` governs add/sub/fetchAdd/fetchSub; `where T: AtomicBoolean` governs toggle without restricting the other methods. Reuse existing `<T: C>`, `&`, and method-where syntax rather than introducing union constraints. Unused definitions with unconstrained `T` reject too. Instantiation and description queries cannot supply missing proofs. Specialize Checked content and reverify it; ordinary instances exist before Program sealing.

**Second values: `Copyable`**: `Copyable` is a built-in predicate, not an interface that users can implement. A plain `T` does not promise that there can be two of its value: a body may move, hand over or drop a `T`, and keeping a second one takes `T: Copyable` and the word `copy`. The declaration alone decides, not the types that a program puts there, so a program that only uses `i64` is refused with `E0358` too. Every concrete type is `Copyable`, except the types declared `move struct` or `move enum` and the types that contain them (§5.4.3); copying a class value gives a reference to the same object (§2.14.1).

<!-- xr-source:example generics-copyable -->
```xray @run
struct Slot<T> {
    value: T
    // only moves, so no constraint
    ref replace(next: move T) -> T { return exchange(ref this.value, move next) }
    // this method takes a second value and asks for it here
    peek() -> T where T: Copyable { return copy this.value }
}

// Array<T> in the signature promises that T is copyable
fn doubled<T>(xs: Array<T>) -> Array<T> {
    var all: Array<T> = []
    for (x in xs) {
        all.push(copy x)
        all.push(copy x)
    }
    return all
}

fn twice<T: Copyable>(x: T) -> (T, T) { return (copy x, copy x) }

var slot = Slot<string>{value: "a"}
print(slot.replace("b"))
print(slot.peek())
print(doubled([1, 2]), twice(3))
```
```output
a
b
[1, 1, 2, 2] (3, 3)
```
<!-- /xr-source -->

- **A type written in the signature is a promise.** When a parameter or the result of a function, a method or an interface method names `Array<T>`, `Set<T>`, `Map<K, V>`, a channel endpoint or `Task<T, E>`, or its error type names `T`, then that `T` is `Copyable` and need not say so. The same holds for `Queue<T>` when the parameter of that type is declared `Copyable`.
- **A type written in the body is not.** When the signature does not mention it, `Array<T>` in a body is refused with `E0358`.
- **A type says it in its declaration.** Type parameters of classes, structs, enums and interfaces take nothing from fields or methods. When one method alone needs it, that method says `where T: Copyable`.
- `Class`, `Error`, `Integer` and the three Atomic predicates entail `Copyable`.

A `T` that a name, a field or an element already holds stays there when it is put somewhere else, so the program says what happens to it: `move x` gives the whole variable away, `copy x` keeps both, and `exchange(ref place, next)` leaves another value there. Without a word this is `E0397`, or `E0383` when the value is only borrowed (§2.14.3). A function that returns its own local, or a part of one, needs no word, because that place ends with the function.

<!-- xr-source:example generics-copyable-missing -->
```xray @error=E0358
fn twice<T>(x: T) -> (T, T) {
    return (copy x, copy x)     // error: nothing says that T is Copyable
}

print(twice(1))
```
<!-- /xr-source -->

**Integers: `Integer`**: `Integer` is a built-in predicate, exactly the eight fixed-width integers `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32` and `u64`; users cannot implement it. Values of a `T: Integer` take `+` `-` `*` `/` `%`, `&` `|` `^` `<<` `>>` and the comparisons among each other. They can be negated, converted from and to every numeric type with `as`, and written into a string interpolation. `Integer` entails `Equal`, `Hashable`, `Sendable` and `Copyable`, and like any other integer such a value needs no `copy` when it is put somewhere else.

- An operator takes two values of the same `T`. A `T` with an `i64`, or two different type parameters, is `E0324`; write `as` to mix them.
- A literal has to fit every type that `T` can be, so it is a number from `0` to `127`, and anything else is `E0352`; write `200 as T` for another one.
- `~` and methods of `T` itself are not available, because the definition does not know how wide `T` is.

<!-- xr-source:example generics-integer -->
```xray @run
fn sum<T: Integer>(values: Array<T>) -> T {
    var total: T = 0
    for (value in values) { total += value }
    return total
}

fn below<T: Integer>(end: T) -> Range<T> { return 0..end }

const small: Array<u8> = [1, 2, 3]
print(sum(small), sum([-5, 9]), below(4 as u16).toArray())
```
```output
6 4 [0, 1, 2, 3]
```
<!-- /xr-source -->

**Classes: `Class`**: `Class` is a built-in predicate, exactly the class types; users cannot implement it. Interfaces, structs, enums, nullable types and all other types do not satisfy it. It entails `Copyable`, because a copy is a copy of the reference, and it does not entail `Sendable`. Like any other object, a value of a `T: Class` needs no `copy` when it is put somewhere else. `Weak<T>` (§16.3.2) asks for it.

<!-- xr-source:example generics-class -->
```xray @run
class Observers<T: Class> {
    items: Array<Weak<T>> = []
    add(item: T) { this.items.push(Weak(item)) }
    each(run: fn(T)) {
        for (weak in this.items) {
            const item = weak.upgrade()
            if (item != null) { run(item!) }
        }
    }
}
class Button {
    label: string
    init(label: string) { this.label = label }
}

const all = Observers<Button>()
const save = Button("save")
all.add(save)
all.add(Button("gone"))
all.each((button) => print(button.label))
```
```output
save
```
<!-- /xr-source -->

**Built-in constraint interfaces**:

| Interface | Meaning |
|---|---|
| `Hashable` | Implies `Equal` and requires `hash() -> i64`. See below for the requirements on `Map` keys and `Set` elements. |
| `Stringable` | callable via `.toString()`; almost every built-in type implements it by default |
| `Iterable<T>` | usable through the iterator protocol in `for-in`; Array, Slice, Map (including `JSON.Object`), Set, string, Range, the `Iterator<T>` a generator returns, and types with a custom `iterator()` satisfy this constraint. `JSON.Value` is not directly iterable. `Receiver<T>` is receivable with `for-in` but drives a dedicated receive loop instead of the iterator protocol, so it does not satisfy it. Unit-only `for (value in E)` and concrete `E.variants` are compile-time finite-domain forms; they do not make an enum satisfy `Iterable<T>` and cannot stand in for a generic `Iterable<T>` constraint |

The sole method of `Hashable` is the synchronous `hash() -> i64`. A user type declaring `implements Hashable` must supply a public, nonsuspending instance method `hash` and a valid `==`. It may write `operator ==` or use `@derive(Eq)`. Both parameters of a written comparison use the declaring type's own name. Using `Self` produces `E0365` because Xray has no such type. This example checks the static contract only.

<!-- xr-source:example generics-hashable-contract -->
```xray @check
class Token implements Hashable {
    value: i64

    init(value: i64) { this.value = value }

    // Both parameters use the declaring type Token.
    operator ==(a: Token, b: Token) -> bool { return a.value == b.value }

    hash() -> i64 { return this.value }
}

var counts: Map<Token, i64> = {}
counts.set(Token(7), 99)
```
<!-- /xr-source -->

A lone `hashCode()`, `hash()` or `==` cannot satisfy this contract. A generic key or element must satisfy `Hashable`, as in `fn f<K: Hashable>(m: Map<K, i64>)`. Inside a function with `T: Hashable`, you can call `value.hash()` or store `value.hash` as a method value. Both derived (§5.9) and handwritten methods can satisfy the constraint. Floating-point fields follow the key relation below. All NaNs of a given type hash alike, as do the two signed zeros. Key operations on user types in `Map` and `Set` remain unimplemented.

#### `where` clauses

Constraints may also be written after the signature. `where` and `<T: C>` use the same constraint mechanism; requirements **intersect** on a shared parameter rather than overriding each other. Additional method requirements belong to the method declaration and do not modify the enclosing nominal type's parameter contract.

<!-- xr-source:grammar 010-9-generics-grammar-02 -->
```ebnf
WhereClause ::= 'where' WhereItem (',' WhereItem)*
WhereItem   ::= Identifier ':' ConstraintList
```
<!-- /xr-source -->

<!-- xr-source:example generics-where-clause -->
```xray @run
// A long constraint list after the signature keeps the parameters on one line
fn maxOf<T>(a: move T, b: move T) -> T where T: Comparable {
    if (a > b) { return a }
    return b
}

// Inline and where intersect on T: it must satisfy Comparable and Stringable
fn describe<T: Comparable>(a: T, b: T) -> string where T: Stringable {
    if (a > b) { return a.toString() }
    return b.toString()
}

class Registry<K, V> where K: Hashable {
    key: K
    value: V
    init(k: move K, v: move V) {
        this.key = move k
        this.value = move v
    }
    matches(k: K) -> bool { return this.key == k }
}
struct Holder<T> where T: Comparable { value: T }
interface Seq<T> where T: Comparable { first() -> T }
enum Wrap<T> where T: Comparable { Empty, Item { value: T } }

print(maxOf(9, 3), describe(2, 7))
print(Registry("id", 42).matches("id"))
```
```output
9 7
true
```
<!-- /xr-source -->

An ordinary instance or static method's `where` clause may constrain its own type parameters and those of its enclosing nominal type, even when the method introduces no `<...>` parameters. Its effective requirements conjoin the enclosing declaration's requirements, its own inline requirements and its `where` requirements. They apply only to that method, without strengthening type construction, storage or other methods. The body, defaults and nested closures are checked in this definition context. Direct calls and method values require proof in the caller's context; concrete instantiation cannot supply a missing generic proof. Names remain unique: a failed condition does not select another overload or grant visibility, receiver authority or effect promises.

A comparison operator's `where` clause may constrain the enclosing type parameters (§5.9). Other declarations' `where` clauses constrain only their own type parameters. Unknown subjects and parameter shadowing are errors. Repeating the same admitted marker is equivalent to one requirement and remains charged to checking budgets; repetition or specialization cannot admit an unknown marker. New XIR supports conjunctions of Sendable/Error markers and named interface applications for ordinary nominal value types' read/static conditional methods. Applications retain their complete ordered arguments, and proof uses the full enclosing and method parameter environment. Ordinary read interface requirements, explicit struct/enum implementations, and constrained generic member calls now use static witnesses. For a requirement without own parameters, the implementation cannot add method parameters and its conditions must follow from nominal premises. For a requirement with Q own parameters, the implementation must have the same own arity, rebased by ordinal; its conditions follow from nominal and original requirement-method premises, while its body checks against its own declaration. Explicit generic interface calls and inline constraints have Windows scope qualification, while full safety remains unqualified. Own where parsing and value-shape inference have Windows scope qualification. Late result completion and explicit interface method values form the next qualification family; full bidirectional inference and contextual function-value inference remain OPEN. Existing ordinary generic methods do not replace interface-method validation. Conditional constructors, accessors, overrides, interface member conditions, and remaining witness declaration families still require separate implementation and reject until admitted; they remain part of the language target.

#### The key relation

Hash containers store and retrieve by a **key equivalence relation**, which is a different relation from the `==` operator:

- Key equivalence must be **reflexive, symmetric, and transitive**. Reflexivity is a container invariant: a stored key must find itself, or insert stops replacing, lookup stops hitting, and delete stops reclaiming.
- `a == b` implies `a` and `b` are key-equivalent (the converse does not hold).
- Key equivalence implies `hash(a) == hash(b)`.

Built-in `f64` compares with IEEE `==`, which is not reflexive on NaN, so its key relation adds: **all NaNs are one key**, and `-0.0` is the same key as `+0.0`. `nan == nan` therefore stays `false`, while `m[nan] = v` followed by `m[nan]` always finds the value.

Key lookup, subscript reads and writes, and deletion in `Map` use key equivalence, as do insertion, lookup and deletion in `Set`. `Array.contains`, `Array.indexOf` and `Map.containsValue` also search for the same value without requiring `Hashable` on that value. For both `f32` and `f64`, all NaNs of the same type count as one value, and the two signed zeros count as one value.

Arrays compare lengths and then corresponding elements. Nullable values compare presence first, with two absent values matching. Tuples and derived types apply this test recursively to members, comparing enum payloads within the same variant. A hand-written `operator ==` serves both comparison and lookup and must be reflexive, symmetric and transitive. Deriving comparisons for types with floating-point fields avoids using IEEE equality directly for lookup.

**Current limitations**:
- **Higher-kinded types** (`F<_>` as a parameter) are not supported — see §9.6.1; this is an explicit non-goal, not a deferral.
- Default type parameters (`<T = i64>`) are not supported.
- `where` accepts exactly the expressiveness of an inline constraint (`T: A & B`); constraints on associated or nested types (`where T.Item: Hashable`) are not supported, because associated types do not exist.
- Duplicate names in one type-parameter list (`<T, T>`) are rejected.
- Interface implementation still requires **explicit `implements`** at the class declaration site (not at the constraint site; see §5.4).

### 9.3 Type Inference and Explicit Instantiation

#### Type inference

<!-- xr-source:example generics-inference -->
```xray @check
fn identity<T>(x: move T) -> T { return x }

class Box<T> {
    value: T
    init(v: move T) { this.value = move v }
}

class Pair<K, V> {
    key: K
    value: V
    init(k: move K, v: move V) { this.key = move k; this.value = move v }
}

var n = identity(42)            // T inferred as i64
var box = Box("hello")          // T inferred as string
var pair = Pair("key", 100)     // K=string, V=i64
```
<!-- /xr-source -->

The inference algorithm is **bidirectional**:
- From arguments (call-site argument types → type parameters).
- From the return type (contextual expected type → type parameters).

Inference collects type evidence from original signatures, actual values, determined earlier-argument context and expected results; constraints or concrete implements cannot invent an argument. Enclosing nominal or original interface arguments are fixed before solving the callee own suffix, and caller symbols retain their authentic declaration identities. Each argument checks and emits once in language evaluation order, without speculative replay. Complete explicit and inferred tuples use the same constraint proof, access, conversion, Checked identity and provenance verification. Value shapes and earlier complete context are admitted. The next increment completes unresolved own result dependencies from a real non-Unit expected result after explicit arguments have been checked. Already determined results retain their bindings and use original result conversions: identity with a typed i8 argument keeps T=i8 under an i64 result expectation, then widens. Defaults run only after the complete tuple and original proof and cannot invent phantom arguments. First lambdas, empty arrays and bare literals depending on unresolved context still require the later type plan; the complete bidirectional objective is unchanged.

#### Explicit instantiation

When inference fails or precision is needed:

<!-- xr-source:example generics-explicit-instantiation -->
```xray @check
fn identity<T>(x: move T) -> T { return x }

var empty = Array<i64>()              // no element to infer from
var m = Map<string, i64>()
var result = identity<f64>(0)            // the type argument supplies a unique context; 0 is directly typed as f64
```
<!-- /xr-source -->

### 9.4 Specialization and Monomorphization

**Implementation strategy**: build-time monomorphization. **The source generic declaration identity and ordered concrete type-argument tuple jointly form the instance identity**, and the same rule applies to generic functions and to generic classes / structs alike; same-named generics in different modules remain distinct even for the same arguments. Every cross-module specialization—whether reached by direct selective import, a selective re-export alias, or a namespace through that re-export—binds to the exact instance owned by the defining module, never by falling back to a local alias, facade spelling, or bare function name. A facade's public export map contains only its declared source names; compiler-only specialization bindings remain private and never publish mangled names through the facade.

- **Instance identity**: `identity<string>` and `identity<MyClass>` are two instances, and so are `Box<string>` and `Box<MyClass>` — even though both use the PTR runtime representation. Generic bodies are checked at definition time against constraints; member identities cannot be rediscovered against a concrete argument. Equal ABI representation does not imply equal declarations, witnesses or ownership semantics.
- **Nominal type-argument identity**: declaration-backed class / struct / interface / enum arguments are identified by their exact declarations, not by source spelling. A caller's `LocalCounter` and a same-named private type in the defining module must produce different specializations; explicit and inferred uses of the same caller type must merge into one specialization.
- **Definition and call contexts**: the generic declaration body is always analyzed in its defining module's lexical context, while concrete type arguments resolved at a call site retain their exact semantic identities from the calling module. The compiler stores that binding outside syntax type references; if the declaration identity is missing or cannot be proven complete, the build is rejected rather than falling back to a bare type name.
- **Code sharing is an AOT decision, not a frontend one**: size-driven merging happens after resolution, in the backend plan (`generic-body-plan` / `generic-code-size-plan` evidence rows decide `share_canonical_body` against a size threshold), and it carries evidence. The frontend keeps identity exact; the backend owns size.
- Name mangling: `identity<i64>` → `identity$i64`, `Pair<string, i64>` → `Pair$str_i64`. The mangled name *is* the instance identity, so it must never drop a type argument.
- Strict compile-time type checking ensures safety; cold-path type-name metadata may retain concrete type-parameter display information when the names/debug profile enables it.

> Ordinary specialization operates on Checked XIR and is reverified; see §17.11.

#### Monomorphization budgets

A specialized body may instantiate further generics (`Router<i64>` building `RouteMatch<i64>` building `Map<string, i64>`), so expansion repeats until no new instance appears. Two limits guard two different risks, and they are not interchangeable:

| Limit | Value | Guards against | On breach |
|---|:---:|---|---|
| Nesting depth | 128 | **Expansion without end**. Every turn of a polymorphic recursion (`fn f<T>() { f<Box<T>>() }`) needs a larger type, and so does a `class N<T>` with a field of type `N<Array<T>>` | `E0389` |
| Number of instances | 16384 | **Compile-time memory**. Each instance clones a whole declaration. The value sits far above any realistic program | `E0388` |

**Exceeding a limit is always a compile error, never a silent downgrade.** Leaving a call generic would reintroduce boxing, a de-optimization that the source does not show.

**Status**: expansion without end is reported as `E0389`. The compiler finds the cycle itself instead of counting to 128, and the diagnostic names the functions or types that form it, for example `first` -> `second` -> `first`. The two values are **unimplemented**: a finite nesting that is deeper and a larger number of instances are accepted at present, until the program has more types than the compiler can keep apart, which is an error as well.

**Performance impact**:
- Monomorphization lets AOT generate unboxed fast paths for I64 / F64 / BOOL value representations.
- Per-type specialization grows code and metadata size roughly with "type combinations x declaration size"; this buys exact layout, faithful debug type names, and per-type specialization. Size is recovered by the AOT sharing plan above, against its threshold.
- Built-in specialized containers (`Array<i64>`, `Array<u8>`) further avoid boxing overhead.
- Cross-module generics are expanded during build-time whole-program / LTO analysis. Libraries that expose generic definitions must ship analyzable IR/AST form rather than only opaque precompiled artifacts.

**Errors of callbacks in higher-order functions**: a generic higher-order function takes the error type of its callback as a type parameter `E: Error` and passes it on with `throws(E)` (§8.1). For a callback that does not throw, `E` is `Never`, so the call does not throw either. A function whose callback must not throw gives the parameter a function type without `throws`, and the compiler refuses a throwing argument at the call.

**Feature status** (using the §0.4.3 status markers):

| Feature | Status | Notes |
|---|---|---|
| `where` clauses | **Stable** | see §9.2 |
| Declaration-site variance (`out T` / `in T`) | **Unimplemented** | has a prerequisite, see §9.6 |
| Default type parameters (`<T = i64>`) | **Unimplemented** | the syntax is currently an error, not silently ignored |
| Higher-kinded types (HKT) | **Explicitly not provided** | conflicts with whole-program monomorphization, see §9.6.1 |

### 9.5 Nominal Types and Explicit Interfaces

Matching fields or methods grant neither type compatibility nor interface conformance. A named interface requires explicit `implements`; generic member capabilities follow declared constraints. Object shapes and `T: { field: Type }` are removed, so anonymous field sets grant no member access.

<!-- xr-source:example generics-nominal-interface -->
```xray @check
interface Named { name() -> string }
struct User implements Named {
    value: string
    name() -> string { return this.value }
}
fn show<T: Named>(value: T) -> string { return value.name() }
var user = User{value: "A"}
var text = show(user)
```
<!-- /xr-source -->

Field-subset checks for struct spread construct an explicitly named target; they establish neither width subtyping nor implicit interface conformance.

### 9.6 Variance

**Status: Unimplemented** (declaration-site variance annotations `out T` / `in T`). The current behavior is a complete and sound baseline, not a placeholder:

- Container types: **invariant** (`Array<Dog>` is not a subtype of `Array<Animal>`).
- Function types: parameters contravariant, return values covariant (the standard rule).

Declaration-site variance remains an independent unimplemented capability. Removing structural objects changes neither container invariance nor existing function-type rules; matching field sets grant no new subtype relation.

### 9.6.1 Higher-Kinded Types (HKT)

**Status: explicitly not provided** — a non-goal, not a deferral. Xray has no type-constructor parameters (the functor abstraction other languages spell `F<_>`).

**Why this is permanent**: HKT is fundamentally at odds with whole-program monomorphization. Abstracting over a type constructor means the instance set is no longer finitely enumerable at compile time, leaving only dictionary passing or type erasure — and both reintroduce exactly the indirection that Xray's AOT line (unboxed representations, exact layout) exists to remove. It is also inconsistent with the lightweight-scripting-language positioning.

Where similar abstraction is wanted, use an interface with concrete type parameters (signatures like `interface Mappable { map(f: fn(T) -> U) -> Self<U> }` are likewise not provided), or instantiate concretely at the call site.

### 9.7 Generics and Type Identity

Because of monomorphization, every concrete instantiation has its own class/function definition. Runtime checks use nominal identity, and debug output goes through `typeName`'s cold-path name table:

<!-- xr-source:example generics-type-identity -->
```xray @run
class Container<T: Copyable> {
    items: Array<T> = []
}
var c = Container<i64>()
print(typeName(c))             // "Container<i64>" when type names are enabled
```
```output
Container<i64>
```
<!-- /xr-source -->

<!-- xr-source:example generics-type-identity-is -->
```xray @pending
class Container<T: Copyable> {
    items: Array<T> = []
}
var c = Container<i64>()
print(c is Container<i64>)     // true
```
<!-- /xr-source -->

Structured field/method metadata is not provided automatically by the default runtime; use explicit derive or compile-time generation for inspect/serialization use cases.

### 9.8 Explicit Generic Function Values

`identity<string>` and `module.identity<string>` form ordinary function values
without calling the target. The opening angle must be adjacent to the name.
After the complete type list, an expression delimiter (comma, semicolon, closing
parenthesis/bracket/brace, colon or end of input), member dot or new line admits a
reference. A following opening parenthesis retains direct generic-call syntax.
`(identity<string>)(value)` constructs a value and invokes it indirectly. Otherwise
parsing restores comparison interpretation, including `a<b>c` and `a < b`.

References require the exact explicit type-argument count and declaration
constraints proved in the enclosing definition, with unchanged visibility and
import permissions. Ordinary variables and type constructors cannot be specialized
as functions. There is no inference or runtime generic dictionary. Reference-only
instances join the same Checked instance closure before Program sealing; references
inside generic bodies can use enclosing parameters without deferring definition
checking until concrete instantiation.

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
```xray @check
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
```xray @check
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
```xray @check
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
```xray @check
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
```xray @check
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @error=E0340
fn producer(out: Sender<i64>) { _ = out.send(1) }

const (tx, rx) = Channel<i64>(1)
go producer(tx)
for (x in rx) { print(x) }    // error: E0340
```
<!-- /xr-source -->

Use a generator (§3.16) for an on-demand stream with one producer and one consumer. Early loop exit or dropping the iterator closes the producer and executes its registered `defer` blocks exactly once. Consumption drives production without another task. For concurrent prefetch, `produce<T>(capacity: i64, source: Iterator<T>) -> Receiver<T>` moves the iterator into an internal pump task. The iterator and `T` must be Sendable, and the iterator’s business error type must be `Never`. Exhaustion closes the stream automatically. After every receiver is released, the pump's send gets `Closed`, and the pump closes the iterator and ends. A panic in a pump terminates the process at the fault, as in any other task (§8.2); it is not delivered to the consumer. The creator receives only the receiver. Use `merge(receivers) -> Receiver<T>` to combine streams. The raw endpoint pair supports many-to-many communication, actor mailboxes and request/reply.

<!-- xr-source:example coro-produce-worker-pool -->
```xray @check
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
```xray @check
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
```xray @fragment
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
```xray @run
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
```xray @check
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
```xray @check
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
```xray @run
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
```xray @fragment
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
```xray @fragment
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
```xray @check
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

---

## 12. Testing

> Implementation reference: `src/frontend/parser/xattribute_registry.def` (public attributes), `src/xir/xxir_source.c` (checks of test declarations), `src/app/cli/xcmd_test.c` (the runner).

### 12.1 Declaring Tests: the `@test` Attribute

Xray marks test functions with the **`@test` attribute**, **not** with a `test("...")` function call.

<!-- xr-source:grammar 013-12-testing-grammar-01 -->
```ebnf
TestDecl ::= '@test' ('(' ('skip' | 'timeout' ':' IntegerLiteral | 'panics' ':' StringLiteral) ')')? FnDecl
```
<!-- /xr-source -->

<!-- xr-source:example testing-basic -->
```xray @check
fn compute() -> i64 { return 42 }

@test
fn test_addition() {
    expectEqual(1 + 1, 2)
}

@test
fn test_with_assertions() {
    var result = compute()
    expectEqual(result, 42)
    expect(result > 0)
}
```
<!-- /xr-source -->

**Semantics**:
- Functions annotated with `@test` are auto-discovered and run by `xray test`; ordinary functions are not.
- Test naming convention: `test_xxx` (snake_case), descriptive.
- Tests take no arguments and return no value. Tests and hooks implicitly declare `throws(TestFailure)`. Calls to the `expect` family propagate this error by default. Other `throws(E)` calls follow §8.1.
- Tests and hooks must be non-generic top-level functions with bodies. Members, nested functions and closures are ineligible. A function that only throws is valid. The role preserves export permissions and does not require that the function never suspends; write `@strict(suspend)` next to `@test` when it must not.
- Discovery selects declarations in the current entry module only. Imported tests do not run automatically. Each test file may own module state when used as an entry; this does not relax the state restrictions on imported modules.
- A file may contain **any number** of `@test` functions; they run in declaration order within that file. Each file runs in its own child process. Multiple files may run in parallel with `-j N`.

### 12.2 Test Entry Points

`xray test` enforces no directory or filename convention. A directory argument is scanned recursively for every `.xr` file, sorted by path. The folders and file names of this repository's own tests below `tests/` are only a project convention.

Run:

```bash
xray test tests/                           # at least one file or directory is required
xray test tests/regression/01_literals/    # run a whole group
xray test tests/regression/01_literals/0100_int_basic.xr   # single file
xray test -j 4 tests/                      # file-level parallelism
```

### 12.3 Assertion API

Each test assertion is available in the prelude and declares `throws(TestFailure)`. The `TestFailure` error enum carries a message and source location. The runner records a failed item and proceeds to the next one. Propagating the error runs `defer` as specified in §8.3.

| Function | Condition for success |
|---|---|
| `expect(cond, msg?)` | The boolean `cond` is true |
| `expectEqual(a, b, msg?)` | The two values have the same static type and compare equal using the `Equal` constraint and the relation of `==` (§9.2) |
| `expectThrows(action, msg?)` | Invoking the zero-argument `action` throws a declared business error |

The optional argument `msg` has non-nullable type `string` and defaults to `""`. Evaluate arguments once in source order, including the message on success. `expectEqual` checks `Equal` at the definition site and reports both values on mismatch. Arrays compare element by element. Shared storage does not change NaN equality. `expectThrows` observes only the invocation. Errors evaluating arguments propagate normally. A normal return destroys the result exactly once before reporting the missing error. Cancellation, panic and resource failure cannot satisfy an expectation. An `assert` failure remains fatal even in tests (§13.5).

### 12.4 Async Tests

A `@test` function body may use `go`, `await`, and aggregate waits such as `Task.all` / `Task.first` (§10.3):

<!-- xr-source:example testing-async -->
```xray @check
struct Response { status: i64 }
fn fetch_data(url: string) -> Response { return Response{status: 200} }

@test
fn test_async_fetch() {
    var task = go fetch_data("http://...")
    var result = await task
    expectEqual(result.status, 200)
}
```
<!-- /xr-source -->

### 12.5 Attribute Overview

This section names all public attributes; any other name is a compile error. The test runner recognizes:

| Attribute | Description |
|---|---|
| `@test` / `@test(skip)` / `@test(timeout: N)` / `@test(panics: "E0430")` | Test, skip, timeout in milliseconds or expected fatal diagnostic |
| `@before_all` / `@after_all` | run once before/after the file's suite |
| `@before_each` / `@after_each` | run before/after every non-skipped test |

`N` is an integer literal in `0..2147483647`; zero leaves the file deadline unchanged. Empty parentheses, unknown parameters, and repeated or conflicting roles are invalid. `@test(skip)` prevents automatic test-entry execution, but its body is still fully type checked and otherwise valid ordinary calls remain legal. Test roles grant no additional ordinary function-call permission. A test or hook may be a `main fn` or a `pinned fn`, and the runner runs it on such a thread (§5.2.11).

`@entry(main)` is not an attribute of a declaration. It stands on a line of its own before the first import or declaration of the entry file and makes the top-level statements run on the main thread (§5.2.11).

`@test(panics: "E0430")` runs the item in a child process. The item passes only if the child exits with code 1 and stderr contains the specified diagnostic code. A normal return, a different exit code or a mismatched diagnostic fails the item. Static checking rejects the attribute on platforms without child processes.

The runner records the test name on entry to each item. A panic in an ordinary test or hook ends only that file's test process. The line before its diagnostic names the current test. See §8.2 for exit rules. The runner records the current item as failed, counts the tests of that file that never started, runs the remaining files and prints the summary. The current item is an error when the process ends early in any other way. Only `--fail-fast` stops scheduling further files.

Hooks and tests within a file share one Instance in each process. The first selected call runs normal module initialization once; later calls retain that Instance's state. Failed initialization remains sticky and cannot be retried or bypassed by starting the next item. The Source-owned directory records actual specialized function identities. The directory grants no authority: restricted starts still validate the sealed Program's role and root-module identity.

The other public attributes are `@strict(suspend)` (§5.2.11), `@derive` (see §5.9 for `Eq` and `Ord`. `JSON` concerns another capability. `Inspect`, `Clone`, and `Hash`, which requires deriving `Eq`, are not implemented yet), `@deprecated("...")`, plus the stable, low-level AOT code-shape directives `@inline` / `@noinline`. The public surface is eight ordinary/test/metadata attributes plus two code-shape directives; the count is not a compatibility goal, while category and semantic orthogonality are constraints.

**Status of `@deprecated`, `@inline`, and `@noinline`: Unimplemented.** The compiler knows these three names but refuses declarations that carry them, so they cannot be used yet.

The following are the rules of `@inline` / `@noinline`. They apply only to functions or methods, take no arguments, and cannot annotate the same declaration together. They do not change language semantics, effects, or ABI: the VM ignores them, while AOT respectively prefers expansion or preservation of a native call boundary. They are only for low-level hot paths backed by real benchmarks and generated-code shape gates; they neither unlock ordinary optimization nor guarantee that every call edge is eligible.

Effects, native identity, C exports, link symbols, and freestanding entries are inferred facts or typed manifest plans, not source attributes. External C functions use an `unsafe extern "C" { ... }` declaration block (§5.2.9).

<!-- xr-source:example testing-attributes -->
```xray @check
fn resetState() { }

@test                                 // mark as a test
fn test_basic() { return }

@test(skip)                           // skip this test
fn test_wip() { return }

@before_each
fn reset_fixture() { resetState() }
```
<!-- /xr-source -->

<!-- xr-source:example other-public-attributes -->
```xray @pending
@deprecated("use newAPI() instead")
fn oldAPI() { return }

@inline
fn smallHotHelper(value: u64) -> u64 { return value ^ (value >> 33) }

@noinline
fn measuredDispatchBoundary(value: u64) -> u64 { return smallHotHelper(value) }
```
<!-- /xr-source -->

> `@async`, `@override`, and camel-case spellings such as `@beforeEach` are not in the current table and trigger `unknown attribute name`. Use `go` / `await` directly in an async test body.

### 12.6 `xray run` / `xray test`

| Command | Purpose |
|--|--|
| `xray run main.xr` | run a program in the VM |
| `xray test tests/` | run the tests in files or folders |
| `xray check` | check all files below the current folder without running them |
| `xray build main.xr -o main` | compile to a native executable |
| `xray fmt` | format all files below the current folder |
| `xray lsp` | the language server that an editor starts |

`xray --help` lists all commands, and `xray help build` the options of one command. An interactive prompt (REPL) is planned and not available yet.

`xray lsp` speaks LSP 3.17 with an editor over the standard streams. It opens no network port and writes no log file, unless the environment variable `XRAY_LSP_LOG` names a path for one. It provides diagnostics, hover, go to definition, references, highlights, rename, outline, workspace symbols, signatures, call and type hierarchies, semantic tokens, folding, selection ranges, document links, reference counts, formatting, completion, inlay hints and code actions. While a program has a mistake, the parts that it does not touch still answer requests and completion. A mistake with one certain correction comes with a fix for the editor to apply.

---

## 13. Built-in Functions

> Implementation reference: `src/hir/xhir_tree_infer_builtin.inc.c` (signatures), `src/xir/xcore_declarations.xr` (assertions), `stdlib/prelude/` (functions written in Xray), `src/runtime/native/` (runtime operations).

These global functions and built-in constructor/static functions are usable without any `import`. In the tables below, `value` denotes "any runtime value"; it is a documentation placeholder rather than a writable source-language type.

### 13.1 I/O and Debugging

| Function | Signature | Description |
|--|--|--|
| `print` | `(...values) -> ()` | print to stdout, appending exactly one newline; arguments are separated by exactly one space; `print()` writes just the newline. One call is one indivisible group: every argument is evaluated left to right exactly once, then all of them are rendered, then the group is written in a single act |
| `dump` | `(value, indent?) -> ()` | structured debug output |
| `len` | `(value) -> i64` | length of strings, containers, Range, Slice, and other `Lengthable` values; `JSON.Value` is not `Lengthable` |

For structs and classes implementing `Stringable`, `print` uses the same `toString()` as string interpolation. Conversions run in order after argument evaluation and never evaluate an argument twice.

### 13.2 Type Conversion

| Function | Signature | Description |
|--|--|--|
| `x as T` | `numeric -> T` | explicit numeric conversion among the 12 exact scalar types; `T` is `i8` / `i16` / `i32` / `i64` / `u8` / `u16` / `u32` / `u64` / `f32` / `f64` / `isize` / `usize` |
| `i64.parse(s)` | `(string) throws(NumberParseError) -> i64` | strict decimal integer parse; throws `NumberParseError` on failure |
| `i64.tryParse(s)` | `(string) -> i64?` | strict decimal integer parse; returns `null` on failure |
| `f64.parse(s)` | `(string) throws(NumberParseError) -> f64` | strict decimal floating-point parse; throws `NumberParseError` on failure |
| `f64.tryParse(s)` | `(string) -> f64?` | strict decimal floating-point parse; returns `null` on failure |
| `bool.parse(s)` | `(string) throws(NumberParseError) -> bool` | strict boolean text parse; throws `NumberParseError` on failure |
| `bool.tryParse(s)` | `(string) -> bool?` | strict boolean text parse; returns `null` on failure |
| `string(x)` | `(value) -> string` | convert to string; `rune` converts to a one-scalar string |
| `rune(n)` | `(i64) -> rune` | construct a Unicode scalar from i64; negative, surrogate and out-of-range values trigger range panic E0422 |
| `copy x` | `(position) -> logical copy` | Explicit logical copy leaving the source position unchanged; ordinary values use COW by default, identity values copy references, and noncopyable values reject. Borrowed views require an independent owner `Array<T>` under §2.4, without copying borrow authority |

`i64.parse` / `i64.tryParse` / `f64.parse` / `f64.tryParse` consume the whole string. Surrounding whitespace and a leading sign are accepted; `f64` additionally accepts a fractional part and exponent, with at least one digit across the integer and fractional parts (`.5` and `1.` are valid). Trailing residue, hexadecimal input, `inf` / `nan`, and out-of-range integers fail. `parse` throws `NumberParseError`: `InvalidSyntax` when the text does not match the grammar, and `OutOfRange` when integer text matches it but does not fit `i64`; `f64.parse` throws only `InvalidSyntax`. `tryParse` returns `null` in both cases. Numeric conversions use explicit `as`; text parsing is not a numeric cast.

`bool.parse` / `bool.tryParse` also consume the whole string: leading and trailing spaces, tabs, line breaks and carriage returns are accepted, the word is case-sensitive, and only `true` and `false` are admitted; every other text (including `TRUE`, `1` and the empty string) fails. Boolean text has no numeric range, so `OutOfRange` never arises. The language has no `bool(x)` truthiness conversion: test truth with an explicit comparison (`n != 0`, `len(s) != 0`, `x != null`, `flag ?? false`), and turn text into a bool only through these two parsers.

`f64` text parsing uses the same exact integer conversion kernel as decimal literals, rounding once to binary64 with nearest / ties-to-even. Gradual underflow preserves negative zero; a syntactically valid decimal magnitude that overflows produces signed infinity. The grammar still rejects `inf` / `nan` spellings, independently of libc, locale, or the host floating-point rounding environment. Surrounding ASCII whitespace and the runtime text grammar without underscores are checked separately; literal digit separators do not extend the text grammar.

Current XIR admits `i64.tryParse`, `f64.tryParse` and `bool.tryParse` through their governed static declarations. Ordinary Source, explicit comptime, VM, and generated C11 share the exact conversion and Nullable Value constructor. Invalid syntax constructs owned None; valid syntax constructs owned Some. Both may allocate. Allocation, retain, or finite-work failure keeps its actual failure identity rather than becoming `null`, and publishes no partial output. Lexical shadowing is checked before declaration binding; a method spelling grants no native authority. `i64.parse`, `f64.parse` and `bool.parse` are throwing functions over the matching `tryParse`; a caller handles or declares the error as for any call. This admission does not imply support for other numeric conversions or complete JSON.

### 13.3 Type Checking

| Function / expression | Signature | Description |
|---|---|---|
| `typeOf(x)` | `(value) -> Type` | returns a stable TypeId / `Type.xxx` value |
| `typeName(x)` | `(value) -> string` | returns the debug/logging type-name string |
| `typeName<T>()` | `() -> string` | returns the name of static type `T` |
| `x is T` | expression | runtime type check; the analyzer may narrow types |

The current XIR value-query subset admits `typeName(value)` only when no lexical or module binding shadows the builtin. One ordinary READ argument is evaluated once under normal semantics. Admitted scalars and Atomic use shared type names; Unit is `()`, while bare or grouped null is `null`. Top-level Array/callable values report `Array`/`function`; concrete nominal values report their declaration name and closed type arguments, with Array arguments showing their element type. A present Nullable reports the element's family or nominal name; none reports `null`. Name bytes belong to the receiving owner. The 256-byte name and 32-level recursion limits report budget failure without truncation.

Generic Array<T>/callable<T> family names are available at the definition. Queries of T itself, nominal types with open arguments and T?, concrete dynamic enum names through Error existentials, `typeName<T>()` and full reflection remain unimplemented. This admission boundary preserves those legal language forms. Their later implementation must retain the query in Checked, specialize and recheck it without revisiting AST to invent capabilities. The query grants no visibility, construction or constraint authority.

The global read-only environment values are not functions: `__file__` and `__dir__`. They are initialized for a real file/project entry. Use `os.args()` for program arguments (§16.5).

<!-- xr-source:example builtin-typeOf-is -->
```xray @pending
var x = 42
print(typeOf(x) == Type.i64)    // true
print(typeName(x))              // "i64"
print(x is i64)                 // true
// typeOf(x) == "i64"           // compile error: use Type.i64 or typeName(x)
```
<!-- /xr-source -->

### 13.4 Coroutines

Coroutine launch and single-task waiting are syntax, not global functions: `go`, `await`. Waiting on several tasks uses the library functions `Task.all`, `Task.first`, `Task.firstSuccess` and `Task.timeout`; yielding and cancellation checks use `Task.yieldNow()`, `Task.checkpoint()` and `Task.isCancelled()` (§10.3, §10.4, §10.10). For sleeping, use `time.sleep(ms)`.

### 13.5 Program invariants

| Function | Signature | Behaviour |
|---|---|---|
| `assert(cond, msg?)` | `(cond: bool, msg: string = "") -> ()` | A false condition causes a fatal panic (`E0445`) |

Evaluate the condition and message once in source order, including the message on success. Explicit null, nullable strings and non-string values are invalid. Diagnostics use the evaluated message bytes and length, preserving embedded zero bytes. The diagnostic layer supplies the code, location and prefix. See §12.3 for test expectations.

### 13.6 Container Constructors and Static Functions

| Function | Description |
|--|--|
| `Array()` / `Array(n)` / `Array(n, value)` | create an empty array, an array of the given length whose elements take the default value of their type (§5.1.1), or a value-filled array |
| `Array.from(iterable)` | create an array from a string / Array / Set / Map |
| `Array.range(start, end)` | inclusive integer array `[start, ..., end]` |
| `Array.withCapacity(n)` | array with `length=0` and `capacity=n` |
| `Map()` | empty Map |
| `Map.from(entries)` | Map from `[key, value]` pair array |
| `Map.from(keys, values)` | Map from key array and value array |
| `Set()` / `Set(array)` | empty Set or Set from an array |
| `Set.from(iterable)` | Set from a string / Array / Set |
| `Set.range(start, end)` | inclusive integer Set |

JSON uses `JSON.parse<T>` / `JSON.parseObject` / `JSON.value` / `JSON.stringify`; DateTime uses factory functions in the `datetime` module.

### 13.7 Taking the old value out

| Function | Signature | Description |
|---|---|---|
| `exchange(ref place, next)` | `<T>(place: ref T, next: move T) -> T` | puts `next` in `place` and returns the value that was there |

`place` is anything that a `ref` parameter accepts (§5.2.4): a `var`, a field, an element or a borrowed name. It has a valid value at every moment, and the old value belongs to the caller. `move` takes only a whole variable (`E0397`); use `exchange` for the value of a field or an element. It does not synchronize threads. A declaration of the program with the name `exchange` wins.

<!-- xr-source:example builtin-exchange -->
```xray @run
class Log {
    private lines: Array<string> = []
    add(line: string) { this.lines.push(line) }
    take() -> Array<string> { return exchange(ref this.lines, []) }
}

const log = Log()
log.add("start")
log.add("stop")
print(log.take(), log.take())

var name: string? = "old"
print(exchange(ref name, null), name == null)
```
```output
["start", "stop"] []
old true
```
<!-- /xr-source -->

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
```xray @run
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
```xray @run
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
```xray @run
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
```xray @run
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
```xray @run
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
```xray @run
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
```xray @run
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
```xray @check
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
```xray @run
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
```xray @run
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

TCP waiting operations use the coroutine-friendly netpoll path. `setReadDeadline(conn, deadline)`, `setWriteDeadline(conn, deadline)`, `setDeadline(conn, deadline)`, and `setAcceptDeadline(listener, deadline)` accept `time.monotonic()` millisecond deadlines; after a timeout, operations return their normal `null` or `-1` failure shape, and `lastError(handle)` / `lastErrno(handle)` expose diagnostic causes. A connection runs at most one read and one write at a time, and a TLS connection one operation; any further operation returns the same failure shape at once with `lastError` set to `Invalid`, and the one under way is not affected.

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
```xray @run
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
```xray @check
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

---

## 17. Compilation Pipeline

> Implementation reference: `src/frontend/`, `src/hir/`, `src/xir/`, `src/lir/`, `src/vm/register/`, `src/runtime/native/`, `src/app/toolchain/`, `src/app/cli/xcmd_run.c`, and `src/app/cli/xcmd_build.c`.

### 17.1 Two Execution Paths

```
source (.xr) -> lexer -> parser -> AST
   -> HIR: names and types
   -> XIR: checks and specialization of generics
   -> LIR: values and control flow for execution
        |-> register bytecode in memory -> VM          (xray run, xray test)
        `-> C11 source -> C compiler    -> executable  (xray build)
```

Xray currently has no JIT. `xray run` and `xray test` execute a program in the VM; `xray build` always makes a native executable.

The two paths part only after LIR; every step before it is the same.

### 17.2 Frontend

- Lexer: `src/frontend/lexer/xlex.c` / `xlex.h`, with `xkeywords.def` as the keyword table; input must be valid UTF-8.
- Parser: handwritten recursive-descent and precedence expression parsing in `src/frontend/parser/xparse*.c`, producing an `AstNode` module tree.
- Names and types: `src/hir/` resolves names and infers the types of expressions.
- Checks and specialization: `src/xir/` checks types, ownership, borrowing, suspension, threads, and error signatures, and then specializes generics. This chapter describes that layer from §17.6 on.

### 17.3 Bytecode and VM

`src/vm/register/` translates LIR into typed register bytecode, validates it once before execution, and runs it in the VM. The single opcode list is `XR_RBC_OPS` in `src/vm/register/xrbc.h`.

Bytecode exists only in the memory of the process. It has no file format, and no command writes or runs a bytecode file.

### 17.4 LIR and Optimization

LIR lives in `src/lir/`. Both paths use the same LIR after the same optimizations: joining basic blocks, removing reference counts that nothing needs, holding the storage of an array across successive reads and writes, inlining small functions, and computing a repeated expression in a block once. What applies depends on the program and on legality checks; the existence of an optimization does not guarantee that every program is transformed by it. On the native path the C compiler adds its own optimizations.

### 17.5 Native Executables

`xray build file.xr` generates C11 in `src/lir/xlir_c.c`, invokes a C compiler of this computer (GCC, Clang, or MSVC) with optimization on, and links the Xray runtime. These are the options; `xray build --help` prints the same list:

| Option | Effect |
|---|---|
| `-o`, `--output FILE` | path of the output file |
| `-c`, `--c-only` | only write the generated C source, without compiling it |
| `-C`, `--cc CC` | C compiler for this build |
| `-N`, `--native` | make the native product, which is the default |
| `-v`, `--verbose` | list the functions that can suspend and why, and the C compiler in use |
| `--overflow-checks MODE` | integer overflow checks (§2.3.1) |

`xray build` makes an executable for the current system and processor only; no option selects another target, a processor model, or an optimization level. `xray toolchain` probes the available C compilers and stores the default choice.

The following are planned and not available yet: a freestanding target without an operating system; shared libraries and C headers (§5.2.10); a command that checks the shape of the generated code against written requirements, for example that a function does not allocate or dispatch dynamically.

The native path does not emit machine code directly from SSA and is not a JIT; the C compiler produces the final machine code.

### 17.6 Staged XIR Contract

Current internal protocol revisions are defined only by the implementation constants below.
Language sections describe responsibilities rather than duplicating incrementing numbers.
Every admitted family shares these revisions; sections do not select different protocols.
Older versions reject without compatibility readers or adapters.

| Protocol | Authoritative revision definition |
|---|---|
| Value boundary | `src/xir/xxir_value.h`: `XR_XIR_VALUE_ABI_VERSION` |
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


PRINT/OUTPUT rejection terminates execution. Reentrant cancellation takes precedence over the result. Accepted bytes are not rolled back.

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

`io.writeStdout` and `io.writeStderr` call `writeString` on `File.stdout()` and `File.stderr()`, respectively. Both write the full byte length of the string and throw `io.IoError` on a write error. Standard library submodules such as `"std/path/posix"` follow ordinary import rules. Neither output function names nor source paths select compiler operations.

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
Built/Checked carry LOCAL_NEW/PLACE_READ/PLACE_WRITE; Lowered alone selects scalar/owned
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

This internal contract does not turn var captures into copies or grant Sendable, noescape or no_suspend. Shared mutable cells and the source closure producer require separate implementation and qualification. Internal construction does not certify source closures. The implementation constants listed in §17.6 define the sole current revisions; predecessors are rejected.

### 17.19 XIR shared capture cells

An internal cell type is `0x40000000 | element type`. Elements are non-unit ordinary values or in-scope type parameters, never nested cells. This implementation capability is not a source type or Sendable proof. Public callable signatures and module slots do not expose cells; private capture prefixes may carry them. Checked substitution preserves the wrapper and rechecks the element; Lowered requires closed elements. A local binding is a root of its own type, not a cell: LOCAL_NEW declares the root and takes the initial value, after a COPY when that value has another owner. PLACE_BORROW gets a cell from the root for a capture, a ref argument or a module slot. PLACE_READ produces an owned logical copy, and PLACE_WRITE copies before exchanging and dropping the old content. Failure leaves content unchanged.

Ordinary var captures retain one shared storage identity; every alias observes updates while read results keep value semantics. Cell RC is atomic, but content access only has the current instance's single-host-thread admission, not a cross-worker or atomic-update promise. Function contents and captured cells belong to the same instance value domain, so cells cannot bypass callable instance isolation. Last-reference release queues contents on the existing allocation-free destruction worklist, without recursive environment destruction. Strong cycles are possible, and the program breaks them (§16.3); this introduces no collector.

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

GET and index reads return independently owned elements and preserve the receiver value selected before evaluating the index. SET, index writes and PUSH first bind a supported root, evaluate arguments in order, then resolve that binding's current Array; an RHS that rebinds the root changes the target value. `a.push(a[0])` is valid. Bounds strictly require `0 <= index < len`; failure produces E0430 with the signed index and observed length, including the existing sticky initialization-failure behavior. Set/push return unit, and an index assignment gives no value. Failure does not commit the mutation or undo earlier argument effects. Len borrows the receiver and reads length with bounded constant work, without allocation or element traversal. GET's transitive admission of nested function elements can allocate bounded scratch.

An escaped Array owns the TypeArena and backing lifetime needed for reading, copying and release after the originating call, Instance and Program host handles are gone. Pure arrays do not retain Program code merely for type metadata. Pure arrays may pass by value between Instances of one Program; different arenas reject even matching numeric type IDs. Function elements still require their real live execution gate; wrapping them in Array grants no call authority. New detach/growth storage is charged to the receiving Instance's current physical allocation domain; existing storage remains charged to its original domain. Admission, element relocation and call work obey cumulative budgets. Final release returns physical storage to its actual owner without recursive destruction proportional to nesting depth.

Source query snapshots independently own Array type nodes, member signatures, generic declaration owners, source positions and content identities, and remain valid after compiler-session release. Queries do not resolve, infer or execute. Native declaration provenance does not create an executable initializer. Failed private, alias or unadmitted-member lookups publish no successful binding; resource failure publishes neither Checked nor a snapshot. A core len query records its stable identity and leaves unknown source provenance unknown.

Source call observations additionally own direct-call display signatures after the canonical argument inference and conversion pass: the actual substituted parameter vector, the real receiver prefix and the result type. A remaining type parameter retains its caller declaration owner and exact parameter name; the ordered name vector is independently owned and is never synthesized from an ordinal. Attachment validates the declaration arity, receiver identity and type expressions, deeply copies the vector into the receiving snapshot and rolls back on failure without resetting its resource ledger. Signature queries use these observations together with declaration names and parameter modes; they do not repeat inference. Unknown indirect or unadmitted native observations remain unknown. These display facts neither construct executable calls nor establish Final or effect authority.

Admitted Array calls also retain the actual instantiated owner, checked and converted explicit parameter types, result and governed optional/variadic parameter flags. Native value operations acquire no invented receiver parameter. Parameter names come from governed native declarations. Attachment independently checks native owner/member identities, names, source path, content fingerprint, ranges and arity; a display label or a same-named user type cannot establish identity. The consumer selects the real final variadic parameter and compares declaration provenance across entry snapshots. Native provenance invents neither an editor document version nor a navigation URI.

An open Array<T> native declaration schema belongs only to the owned query type pool. After successful Checked construction, query projection preserves the complete executable type-ID prefix and either reuses an existing canonical open node or appends a separate query node. Declaration schemas never enter the executable pool. Array recipe temporaries retain the declared type bound of the checked receiver element rather than becoming new user inference variables. This boundary grants no execution, construction, Final or effect authority.

Checked observations for assert and test expectations retain the INTRINSIC declaration family rather than impersonating ordinary functions. Before accepting their known signatures, attachment checks governed stable IDs, names, arity, Unit result, generic arity, actual name locations, and the unique builtin source memory-module identity and domain- and length-framed content fingerprint. Origin checks reuse the module identity and fingerprint algorithms. Resource failure leaves attachment unpublished without resetting the receiving ledger. Query facts establish no intrinsic execution binding and invent no file URI for memory provenance.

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

Unit module declarations retain authentic owners, slot ordinals, known types, mutability and publication bits. Unit INIT/STORE have one encoding: zero value operands and both args zero. LOAD still checks publication and authority without payload SSA/frame storage. RHS effects, yield, throw and cleanup execute once, and publication follows success. Const initializer, mutable-root, sticky failure and reverse cleanup rules remain. This family admits inferred const x = Task.yieldNow(), explicit const x:() and default var x:(), while const x:i64 = Task.yieldNow() rejects. A Unit Sendable marker proof does not admit ordinary parameters or generic storage.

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

The compiler checks `Equal` and `Comparable` at the definition, conjoins inline and `where` constraints, and preserves the ordered arguments of each interface application. `==`, `!=` and `expectEqual` use value equality as defined in §3.3.3. Checked specialization substitutes type parameters without repeating generic body type checking. Operators on user types resolve statically to ordinary calls. Neither backend needs a C callback into user code.

The constraint masks are `4` for `Equal` and `2048` for `Comparable`. Revalidate the origin of each constraint at the definition. The built-in `EQUAL` operation has stage mask `7`, takes two `VALUE` operands of the same type and produces `BOOL`. Its immediate must be `0` for equality or `1` for inequality. Unused fields must be zero. Only a successful equality comparison can be negated for `!=`. Reject older packets before allocating the body even when their hashes have been recomputed. The resource and failure rules below apply to this built-in operation. See §9.2 for the language domain and §17.6 for the Checked format and version.

FLOAT retains IEEE NaN inequality and signed-zero equality; STRING compares full length/bytes;
Array compares length then indexed leaves, without pointer/shared-backing shortcuts around NaN.
Use budgeted explicit DFS rather than C recursion or a depth cutoff returning false. VM/native
consume one typed helper: borrowed inputs are neither copied nor dropped, and only OK publishes
bool. BAD_ARGUMENT/OOM/LIMIT preserve output and input owners; all exits refund real scratch/domain
allocations. Charge cumulative STRING bytes, Array elements and growth work. Exhaustion cannot
mean inequality.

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

PRINT failure preserves the exact Call status. Existing cancellation priority remains. Physical resource failure uses the fatal exit.

The current Call ABI is defined only by the implementation constant listed in §17.6. Provider/Sink first check that ABI and reserved=0; an absent callback requires canonical all-zero state. CallConfig/InstanceConfig check the current abi_version and exact struct_size before reading other fields. The sole xr_xir_call_config_init(config,size) and xr_xir_instance_config_init(config,size) return CallStatus and preserve every output byte on failure. The host lends the CallConfig TimeProvider and keeps its context alive until all receiving Calls/Instances retire; Task child Calls inherit the same provider from their authentic parent or root. Actual SDK target probes check layout; one Windows layout does not qualify another target. Old entries reject before callbacks and retired embedding symbols remain link failures; rebuilding old objects does not recover historical binary evidence.

Checked22/57, Value16 and Program26 retain their own actual contracts. Output migration grants no Source/Target/SDK authority and does not qualify complete safety, default stdlib caching or final legacy deletion. Independently expected VM/native behavior, every actual allocation failure, exact status, old-object rejection, producer lifetimes and physical release need separate verification.

### 17.35 Flat Tuple destructuring and module binding initialization

Flat `var` / `const` patterns admit identifier or `_` leaves, exact ordered arity, Unit and `(x,)` singletons. Evaluate the RHS once and finish all field projections before starting any binding; closure capture retains the existing reference/ownership contract. An empty pattern accepts only Unit and an all-discard pattern creates no binding. Actual types, Sendable, visibility, construction/execution authority and definition-time constraints with Checked specialization/revalidation remain mandatory; wrapping does not widen ordinary Unit or resource permissions. Nested/rest, array/object patterns, spread, match and leaf annotations reject specifically at the current entry while remaining language obligations.

Module bindings have no group operation. Each name uses one SLOT_PLACE to denote its slot and one PLACE_INIT to give it its first value. The type of SLOT_PLACE is the declared type of the slot and its immediate is the slot ordinal. PLACE_INIT has type Unit, args0 is that place and args1 is the initial value; a Unit binding has no args1. Destructuring starts the names one by one in pattern order, and local names use LOCAL_NEW in the same way. PLACE_INIT occurs only in the actual initializer of the module that owns the slot, and it initializes each slot exactly once. After that, PLACE_WRITE is the only way to assign a mutable binding, and an immutable binding cannot be written. PLACE_INIT takes ownership of the initial value.

Evaluation, checks and field projections of the RHS all finish before the first PLACE_INIT. When an initial value needs an independent copy, the copy immediately precedes the PLACE_INIT of that binding. No user code runs between two of them, so a program cannot observe a partly started destructuring. If one slot fails to initialize, module initialization fails and stays failed, and the slots that already started are released by the cleanup rules of their State.

§17.6 implementation constants still solely define the current Checked version. When the operation set changes, packets of an older version reject at the header with zero allocation. Qualification retains forged Checked shapes, independent VM/native/mixed outcomes, every actual OOM/three-axis boundary, retain saturation, cancellation, producer/Program/Instance first-drop lifetimes and final physical zero. The flat subset does not replace full default/product safety.

### 17.36 Ordinary generic imports from Checked Libraries

This freezes the next import family; implementation and qualification remain pending. Extend the sole Catalog, reader and Source remapper from sections17.30–17.32 with ordinary free generic functions and their private function closure. The Library itself has one dependency-free module, TYPE binders and existing builtin marker constraints without interface witnesses. Parameters/results use admitted i64/string/bool, Unit results or that function's binders; operations remain the Catalog's admitted set. Ordinary definition checking proves unconstrained parameters, explicit/inferred/forwarded arguments and every unused definition. Sendable grants no arithmetic, member or construction authority. Valid new caller-defined types instantiate through the receiving Checked type pool; absence of Library-owned nominal tables must not restrict callers to scalar arguments. RESULT binders, Library-owned constructed/nominal tables, slots, implementations, provenance and dependencies await authentic mapping, without opening unconnected tables or new operations.

Reserve destination IDs for the authentic initializer and ordinary/private functions before relocating CALL, CALL_DEFAULT and literals through the same SourceLibraryMap. Deeply own each Generic's constraints, arguments, parameter_kinds and counts on the receiving ledger. Binder BASE+p remains declaration-local and instruction type_arguments ranges belong to the receiving function; blocks/SSA stay function-local. SourceContext.has_generics, SourceFunction.generic_owner and query generic counts/constraints/kinds represent the receiving declaration; free functions have no generic_parent and queries grant neither verification exemptions nor access. After all producers die, use the original owned Checked for specialization/revalidation, Lowering and Program sealing, without missing ASTs or runtime instantiation. Charge actual metadata/work, refund scratch on every exit and publish only a complete import. Do not mechanically bump versions if wire, Checked structural semantics and runtime ABI are unchanged; freeze any actual discovered change first and add independent rejection evidence.

Qualification includes a private generic helper, two Libraries both using binder0/function0, reversed input order and shifted destination ordinals, explicit/inferred/forwarded calls, new caller types, unused invalid definitions and denied external private calls. Execute VM, independent packets and actual native output after producers die, with two Instances and owned results. Preserve existing library/string/output gates and every new actual OOM, exact/minus1 axis, cancellation, physical-release and applicable safety responsibility. This finite family does not qualify complete Library state/dependencies, complete Checked library publication, installation or the whole product.

### 17.37 Checked standard library publication and ordinary execution

The standard library supplies one Checked XIR semantic input, including declarations, generic definitions, private implementation closure, module initialization, effects and ownership facts. Library templates are verified input rather than executable Program authority. Catalog admission verifies the complete Checked body, its canonical module identity and dependencies under the caller's cumulative resource ledger. Byte digests never replace semantic verification. Catalog ownership survives input/source destruction and copies physical roots. Missing or malformed advertised input rejects without a source fallback.

The Checked producer performs Source checking and Checked encoding without CGen, native compilation, object inventory or a runtime SDK dependency. Building the producer executable still needs the supported host C toolchain. Embedded immutable Checked bytes and their own component manifest contain no machine-code callbacks. CLI, LSP, VM and AOT obtain library input from this same Catalog independently of native code. VM specializes, reverifies and lowers reachable instances before ordinary immutable Program sealing. VM binding does not look up or replace standard library functions with cached native entries and needs no C compiler at execution time. AOT compiles library and user XIR together through the ordinary C backend.

Standard library native registries, matching factories, cache leases, paired build identities, object/C mirrors and cache-specific sealing APIs are removed. No compatibility flag, empty cache or second execution path remains. Ordinary native functions, bidirectional VM/native mixed execution, shared Value/Call/Program/Instance, resumable ABI, CGen, necessary platform hosts and the independently verified runtime SDK remain. Actual SDK target/profile/ABI and generated native code admission retain their own rejection boundaries.

Core publication installs only the Checked component and its exact module/length/digest manifest. The SDK component verifies its own target, ABI, source and archive manifest independently; SDK-only installation needs no standard library pair. Components and canonical relative paths reject before publication, and failed verification preserves any previously published manifest. Real Core/SDK/full installs, relocation, source-free VM/AOT, user-created generic types and missing/corrupt components require independent tests. Complete library delivery is separate from removal of the cache for the currently supported family.

Check stdout and stderr independently. Cover the seven bytes out\0 followed by U+4E2D, the four bytes err! and empty writes. Separately cover two Instances, four provider outcomes, imported leaves and user wrappers, same-spelling user declarations, producer death, escaped Function/result lifetimes and physical release. Retire only cache match/lease/object-pair assertions. Every actual preparation and bind/seal allocation failure, exact/minus1 resource axis, retry without ledger refill, failure-preserving take and zero-allocation cleanup remains covered on the ordinary paths. W1–W4, portable C11, applicable provider/sanitizer gates and all existing generic/library/output obligations remain.

The clocks and the UTC offset are four private `@native` declarations of the time module. TIMER_AFTER_MS imports as an ordinary verified operation and keeps its timer suspension effect. Module slots relocate as before, without cached native callbacks. Bare `import time` selects the Catalog by exact authority and logical path before source; absent or malformed source cannot change this closure. Private library var remains prohibited until the complete Task322 protection gates pass. Codegen optimizer-barrier identities are not published by this change.

The sole Checked install manifest uses schema2: every components row contains role, path, module_identity, length and sha256. Identities and relative paths are unique. Schema1, an empty inventory, noncanonical identities, duplicates, missing files and wrong digests reject; the manifest is atomically published last. Multi-component construction shares the cumulative resource ledger, frees scratch and admitted artifacts on failure and preserves an occupied output.

### 17.38 Thread requirements and effect summaries

What a function asks of the thread comes from its declaration alone: a `main fn` runs only in the main thread domain, a `pinned fn` needs a thread that stays the same, and every other function runs on any thread. The compiler does not infer this requirement from a body and has no "unknown" level.

The program tree is checked for threads once, and each place looks only at the code around it:

- A call of a function or a function value needs surrounding code whose level is at least the level that the callee declares.
- A function value that is stored in a variable, a field or an element, or that is returned, needs a function type that states the same requirement. A function value lent to an ordinary function for the length of the call is checked at the caller's level.
- The variables of a library file belong to the main thread domain, so a function that reads or writes one must be a `main fn`. The constants of a library file must be Sendable.
- The top-level statements of an entry file marked `@entry(main)` run in the main thread domain. Without the mark they are checked as ordinary code.

Declarations and actual captures decide what `go`, `Thread.spawn`, a generator, a `sendable fn` and a `parallel` callback accept: none of them captures an outer `var`, and each value captured by value must be Sendable. A function value known only by its type does not change this answer.

The flags of a function type share one u32: NO_SUSPEND=1, SENDABLE=2, MAIN=4, PINNED=8, REST=16 and C_ABI=32. MAIN and PINNED exclude each other, SENDABLE excludes both, and C_ABI requires NO_SUSPEND and excludes REST. All flags and nested signatures belong to the identity of the type. A conversion may give up NO_SUSPEND and SENDABLE but cannot create them, while REST and C_ABI must agree. A type conversion does not compare thread requirements; the check of the program tree above does. A join keeps the stricter thread requirement and the promises that both sides make. A written function type means what it says: the compiler never strengthens it from the actual target.

Each function has one effect summary: whether it can suspend, which errors can escape, and whether cleanup code may start a task. After complete verification, the summary follows direct calls, default arguments, generators and registered cleanups through the Checked instructions. A child started by `go` is not a call edge of its parent, but preparing its arguments still counts for the parent. A call through a function value relies on the promises of its type. Making a function reference does not run the body, yet the target must really keep every promise that the reference states. An implementation must likewise keep the promises of the interface method.

The interface fingerprint of a module includes the thread requirement of each exported declaration. How a private function uses module variables does not enter it. Solving and queries share one resource ledger; a failure publishes no partial summary and leaves existing output untouched.

### 17.39 Bounded CTFE scalar local storage and short circuiting

Compiler execution receives completely reverified Lowered input. It admits the entire reachable direct-call closure of bool/integer ordinary functions before execution. LOCAL_NEW, PLACE_READ and PLACE_WRITE use the same scalar step and target frame offsets as the VM. A local write produces Unit and falls through; it is not a control-flow terminator. Actual frame accesses consume work. Existing steps, whole-stack depth/frame bytes, output bytes and cumulative compiler ledger limits remain; a callee does not reset them, failures refund no charges and preserve canonical Unit output.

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

After admitting the entire actual call closure, CTFE allows a frame-private Cell<Unit/bool/integer/Rune> that a binding lends. Ordinary var LOCAL_NEW/PLACE_READ/PLACE_WRITE, delayed LOCAL_UNINIT and the PLACE_BORROW of a reference use authentic existing Value operations. Type metadata is independently copied into a compiler TypeArena; value storage uses the original XrCompileResources-backed Domain. Allocation, copy, traversal and Domain work retain one cumulative ledger and physical FI. Local receiving fuel bounds one scalar check; it neither clones, resets nor refunds the compiler budget. Scalar entries without Cell operations create no such Domain/arena.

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

After complete Lowered and entire actual direct-call closure reverification, CTFE uses authentic ARRAY_NEW/REPEAT/GET/LEN, CAPACITY/WITH_CAPACITY/RESERVE, SET/PUSH and private Array Cell PLACE_READ/WRITE operations. Family admission accepts primitive/String leaves, pure Array chains, Tuple/Nullable elements with statically bounded receiving spans and legal outer Tuple/Nullable wrappers. Internal arguments, child returns, Cells, owned locals and PHI retain the original Value/TypeArena/Domain. No Instance/native or AST fallback runs, and root/effect flags prove no determinism. Only synchronous places from actual current private Cell roots may mutate; module roots, external Cell/ref and unsupported field/index projections reject.

Type shapes report costs and variable admission spans, never Value or execution authority. Metadata, vectors, copy, scans, growth and cleanup prepayment use the original cumulative ledger. Bounded shallow header observation obtains Array length; length times the complete static element shape prepays a conservative receiving bound before calling Value, with overflow checks. Iterative owning observation locates variable Array spans inside Tuple/Nullable wrappers without host recursion. Scratch consumes the remaining original frame quota, including simultaneous export-stack and Value-admission scratch peaks. Unpayable work returns BUDGET first; original budgets, steps, depth and nonrefundable charges remain.

Existing array_get admits the entire Array first. If an element contains another boundary requiring variable Array-content admission, such as Array<Array<Tuple<...>>> or Array<Array<i8?>>, current APIs cannot obtain its internal length through bounded observation before that call. This specific family currently fails closed pending Value-owner observation/receiving that charges before each access. No second Value representation or unpaid preliminary scan is introduced, and this interface gap does not mean the complete Array objective is achieved. Pure Array<Array<i8>> needs no such deep receiving and can execute. Arbitrary Array equality, other Array methods and complete paths are not granted here.

Logical export recursively sums active elements' target scalars, String bytes, Nullable discriminants and Tuple fields. Empty Arrays use zero bytes; capacity, pointers, ownership headers and inactive storage do not count. Actual capacity remains observable ordinary semantics. Independent Source replay preserves it through WITH_CAPACITY, private Cell, element PUSH and PLACE_READ recipes, rather than rebuilding a literal with different capacity. Every failed prefix releases temporary owners. Exported types, elements and ledger remain valid after Source/Artifact/caller death; final drop allocates nothing and refunds only live bytes.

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

Before each formatter call, bounded metadata observation and algorithm work pay the original cumulative ledger and fixed workspace consumes remaining frame. Integer/bool/Rune reserve 256 work and 512 frame bytes; floating zero/nonfinite values reserve 1024 work and 512 frame bytes. For finite nonzero floats, d is the magnitude of the normal unbiased binary exponent or the lowest possible subnormal exponent. A reserve of 131072+(d+2)*2048 work and 16384 frame bytes covers at most 17 digits/9 subtractions per digit, complete multiword integer copies and normalization. Cost selection reads width/exponent only and determines no text semantics. A compile assertion bounds the common decimal workspace sizeof to 1024; growing it requires reproving work and frame limits. Insufficient frame or unpayable work fails before entering formatting. Authentic String copies, allocations and owners remain on the original Domain/ledger.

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

### 17.56 Cleanups expanded in place and authentic compiler Cell loans

After complete Lowered, identity, target and profile reverification, direct CALL and every FUNCTION_REF target form the current admitted closure. A cleanup body is part of its function, so an unexecuted cleanup cannot hide I/O. A cleanup has no function of its own: the compiler copies its body to every exit of its scope, the copies of one exit in LIFO order, each between CLEANUP_ENTER and CLEANUP_EXIT, which mask cancellation meanwhile. The end of the scope, return, error propagation and loop continue/break expand by the same rule; an operation that cancellation can end also names an unwind tree that holds nothing but cleanups. All control-flow edges and parallel PHI still use the common scalar edge kernel, without another expression or Value interpreter.

When RETURN leaves scopes with cleanups, common Value first retains the actual return snapshot, then the cleanups expanded on that exit run. Cleanup mutation of a private Cell cannot retroactively change that captured result. Existing owned slots, COW and Value copy/drop determine lifetimes. Final export retains original target logical sizes; temporary return snapshots must also drop on failure or frame release. Compiler-job abortion by budget or physical OOM publishes no partial result and releases every frame, snapshot, lease and loan through allocation-free terminal paths without refunding spent charges.

Fresh authentic provenance still distinguishes internal Cell parameters: Function captures require OWNED_CAPTURE; ordinary ref calls require SCOPED_REF. A cleanup body reads and writes the bindings of its function directly and has no parameters. Callable ref mode describes storage rather than granting loan authority. Actual Cells must belong to the current compiler Domain, with no module storage. Scoped projections follow 17.57; owned captures still reject projections. External Cell parameters still reject before payload receiving.

Each actual compiler activation supplies private identity, stable frame and a finite per-request epoch to the existing CellAuthority. Loan records reserve space for all Cell parameters before entry and count toward original live frame bytes. Existing Cell loan prepare/commit/abort/release own the sole loan semantics. Only immediate live parent authority can reborrow. All arguments prepare successfully and publication work must be payable before commit. Failure aborts the prepared prefix in reverse order; normal or failed pop releases committed loans in reverse order, restoring the exact parent. Cell access and synchronous Array/field paths use existing authorized Value operations. Type IDs, retained references and root flags cannot bypass authority, and a scoped Cell cannot become an owned capture while borrowed.

Parameter types, element shapes, alias checks and variable receiving prepay original cumulative work. Terminal loan release work is prepaid; scratch retains the original remaining frame limit. All ref calls share original steps/depth/frame and work128M/allocated64MiB/live8MiB/the output ceiling in17.61. Missing declarations still reject explicitly; entry guards cannot dereference an absent table first. Scoped projections follow 17.57. Error cleanup follows17.58 and evaluation faults follow 17.59. Bounded foreign receiving and other unadmitted families still fail closed. Internal ref/cleanup grants no P12, shared/provider or complete safety qualification.

### 17.57 Bounded scoped projections and authentic loans on current roots

After complete Lowered and entire direct/FUNCTION_REF/cleanup closure admission, PLACE_BORROW uses the existing Value factory to construct an authentic descriptor from INDEX_PLACE/FIELD_PLACE chains on private Cells in the current compiler Domain. The descriptor owns evaluated selectors and canonical storage, never an interior address or leaf snapshot. Receiver and all arguments evaluate before authentic loan_prepare_path rechecks the current root, complete path and parent scope. All preparations and publication work must succeed before commit. Existing authorized path read/write/push provide access; an empty suffix denotes the current loan scope itself. Reprojection appends selectors and only authentic parent authority can reborrow. Existing provenance roles, alias refusal, exact parent restoration and static cleanup rules remain; no external Cell, module/object root or owned-capture authority is granted.

Only a closure actually containing PLACE_BORROW scans reachable Cell creation sites for Array/struct element shapes. Metadata operations prepay128 times the maximum shape on the original ledger. Before the first projected loan prepares, parent authority can still legally read the complete canonical root. Its actual bounded receiving prepayment and type shape become costs in that loan record; the temporary root snapshot drops before loan preparation. Descendant reborrows inherit costs only from their current parent's loan. Numeric bounds grant no root access or wider scope; authentic Value loans independently revalidate authority. Currently admitted dynamic roots are Arrays with statically bounded element receiving spans, whose length cannot change through a proper descendant loan. Other admitted roots have static receiving spans. Deeper variable families lacking complete bounded observation remain refused; private headers are never probed without payment.

Each projected access prepays root receiving work times4*(root shape+1), covering common path prefixes, suffixes and complete receiving. Before mutation, authentic Domain live statistics supply an additional live_bytes*root shape*32 reserve for possible ancestor COW and retention on one acyclic path. Array leaf growth separately pays actual capacity and element storage. All products check overflow and unpayable reserves return BUDGET before Value access or mutation. Cumulative charges never refund or reset. Observation snapshots drop before mutation, preserving existing COW copies. An owned mutated result can outlive Source/Artifact/ledger callers and its final drop allocates nothing.

Temporary selectors, common receiving scratch and all simultaneous activations share the original frame limit. After allocating a child, argument receiving and loan preparation receive only the balance after subtracting that child's bytes. Common Value scratch exhaustion may retain its existing LIMIT-to-BUDGET mapping; explicit frame checks return FRAME_LIMIT. Both preserve empty output and release every prepared prefix, without widening limits or reporting success. Original steps/depth/output,128M/64MiB/8MiB and65536 frame remain unchanged. This family changes no public Value/Call/Instance/SourceContext layout or schema/opcode. Error cleanup follows17.58 and evaluation faults follow 17.59. Ordinary Source ref lambdas follow17.65. Foreign/deep-variable receiving, P12 and complete shared/provider/safety qualification remain independent responsibilities.

### 17.58 Internal Error values, explicit continuations and bounded cleanup

After complete Lowered/identity/target/profile reverification on each request, CTFE includes INVOKE targets in the actual closure alongside direct CALL, FUNCTION_REF and cleanup targets. INVOKE_INDIRECT still calls only a target validated through this execution's authentic Function lease. Unexecuted error branches or cleanup cannot hide I/O, suspension or other unadmitted operations. ERROR_ERASE/IS/NARROW use the common Value's authentic enum views, exact declaration identity and existing permissions, without another Error wrapper, Value representation or interpreter. Within admitted families, Error may occur in internal parameters/returns, Cells, owned locals, PHI and Tuple/Nullable/enum holders. External Error arguments and Error-bearing constant exports remain refused; erasure grants no additional type, declaration or execution authority.

Complete shapes of actual reachable enum factories join the Cell root shapes required for projections to determine a128-times shallow metadata prepayment bound. Opaque Error pays this original-ledger cost before public error_borrow reveals its concrete enum view. Complete bounded receiving separately pays actual active fields, String/Array spans, Function captures and Cells. Tuple getters and Nullable unwrapping returning Error also prepay opaque metadata. Internal Error marks variable receiving rather than bypassing other family restrictions. Internal Array<Error> receives actual active values under17.64; internal dynamic structs receive under17.66; deeper variable families lacking bounded observation remain refused. Before private Cell writes, existing observation still follows Function/Cell graphs inside Error and rejects a back-edge to the destination Cell. Acyclic holders and replacement remain legal; Error cannot hide a cycle.

Successful INVOKE follows its actual normal edge to the dedicated INVOKE_RESULT or INVOKE_DISCARD; a Unit continuation fabricates no value slot. A language error first retains its authentic concrete enum snapshot and then runs the cleanups expanded on that exit in LIFO order. Propagation through ordinary CALL ends the child, releases its loans in reverse order and restores authentic parent authority before transferring the retained error to that parent's exit. INVOKE receiving instead takes its dedicated INVOKE_ERROR edge and retains the common Error view. The shared scalar edge still selects actual predecessors and parallel PHI; markers must bind the actual callsite. Local CLEANUP_ENTER_ERROR retains its evaluated error snapshot while leaving the selected scope, then follows the original error continuation. Cleanup mutation of a Cell cannot retroactively change thrown String/Array values.

Cleanup bodies may contain fully handled try/catch and calls, while their definitions still satisfy authentic Source/Checker restrictions on escaping throw and suspension. NO_THROW and root flags do not prove determinism. Compiler budget/OOM failures never enter language catch: they preserve empty output and release all frames, pending errors, return snapshots, leases and loans on allocation-free terminal paths without refunds. An uncaught language error returns compiler-only UNCAUGHT_ERROR after applicable cleanup completes, and Source reports a compile error at the original comptime site. Infinite cleanup remains bounded by original step/work/frame/depth limits and cannot prematurely publish an uncaught error.

Metadata, receiving, retention, continuation and cleanup transitions share original cumulative128M work/64MiB allocated/8MiB live. Steps65536, depth128, frame65536 and the output ceiling in17.61 remain; error slots and simultaneous child/receiving scratch count toward the same frame. Error grants no external snapshots, Error constant exports or host execution. Evaluation faults follow 17.59. Ordinary Source ref lambdas follow17.65. External private materialization/Unit prerequisites, bounded foreign/deep-variable receiving, P12 and complete shared/provider/formal safety qualification remain independent responsibilities. This family changes no public Value/Call/Instance/SourceContext layout, schema or opcode.

### 17.59 Faults during compile-time evaluation

Admission covers all reachable functions, cleanup bodies and branches, including unexecuted branches. Division by zero, bounds violations, null unwrap, failed assertions, missing match arms and failed `try!` expressions immediately stop evaluation. The evaluator reports the first fault at the `comptime` expression. A fault runs no pending user `defer` and invokes no process-terminating runtime entry. Normal returns and business errors still follow the cleanup frontier.

The compiler releases all job-owned frames, values, loans and charges on every failure path. It publishes no partial constants or snapshots. Admission must reject native operations that cannot be evaluated safely in process.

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

Results retain authentic TypeArena, Domain and nested field ownership. Complete vectors survive Source/Artifact/ledger caller death and final drop allocates nothing while restoring live bytes. Source independently rebuilds complete ordinary Array/Tuple/String recipes from the same immutable graph, preserving actual capacity, types and byte lengths; no CTFE pointer enters Checker storage. Version2 grants no Class/Function/Error identity exports, foreign cross-arena receiving, private construction permission or new effects. Complete closure, target/profile/Checked digest and existing admission still reverify. Value/Call/Instance ABI, schema and opcodes remain unchanged.

Policy version2 and its hard ceiling belong to compiler artifact and future persistent CTFE cache identity; a public signature or Checked function digest alone is insufficient. Any persistent result key must also bind complete private dependencies/admission/compiler and XIR identities, target profile, authority, every requested limit and original budget policy. Success at a larger budget cannot become a free smaller-budget hit and old policy results cannot override current refusals. The current evaluator and Source path have no persistent result cache: each request fully verifies, executes and pays; internal type-cost caches live only within one execution. This policy identifier claims no implemented cache system. Local Windows evidence establishes neither complete P11, full provider/sanitizer qualification nor production release.

### 17.62 Dynamic loan receiving costs on data-only Class roots

On authentic Class roots, sole Cell projections and original frame authority from17.60, scoped ref may borrow admitted dynamic data leaves, including Arrays of static Tuples/Nullable/enums and whole replacement of Nullable/enums containing such Arrays. Every Class root field must pass the external data-only type family or the actual absence check from17.63. Class/Function/Cell/Error fields and deeper dynamic Arrays/structs lacking bounded receiving gain no admission. COW data copies cannot change this root's variable receiving span outside the narrow loan; other Class identities remain separate authority boundaries.

A loan record holds only root type shape and a conservative receiving-work bound, never a root Value, interior address or new access proof. Initial admission pays on the actual complete root; reborrowing inherits the authentic immediate parent loan's bound and variable flag. Before projected PLACE_WRITE/path writes/Array push call common Value mutation, the original ledger admits the complete input and observes the work actually paid by that input admission. Adding a static composite Array element needs at most shape*32 receiving work while its own admission pays shape*16. Whole replacement pays the complete new variable subtree and original root shape covers enclosing fixed metadata. Four times input admission work therefore bounds either increase; primitive Array receiving has no length-dependent element span. Multiplication/addition overflow rejects BUDGET.

Before writing, a paid scan follows actual activation parents and all live loans, prepaying frame/record/owner comparison and monotonically increasing bounds only for the same authentic canonical owner. Current and all parent loans update together, so reading, writing or reborrowing after child exit cannot restore an old bound. The enlarged root receiving span is then paid before the sole authorized Value write. This number determines later charges only, granting neither access nor additional budget. Failed writes may retain a conservative overestimate; neither charges nor bounds decrease. Original COW ancestor copying, incoming admission and common Domain billing remain independently charged. Resource failures never enter language catch.

Ordinary returns, LIFO cleanup, caught Error/panic and reborrowing retain authentic parent loan restoration from17.56–17.59. Class aliases observe field mutation while previously obtained Array/String data snapshots retain COW/owning semantics. Owned results survive Source/Artifact/ledger caller death and final drop allocates nothing. Complete FI fails every actual physical allocation point and retries on the same original finite job owner. Different fault scenarios may use independent jobs; they do not cumulatively consume a single matrix-wide exhausted ledger or partition individual evaluations.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2 output from17.61 remain. New metadata traversal, authentic input receiving and common scratch still pay original resources. No Value/Call/Instance/SourceContext layout, schema, opcode or alternative evaluator is added. Foreign receiving, paths across a second Class, roots with active descendant identities, unadmitted deeper dynamic data and complete shared/provider/formal safety retain independent original responsibilities.

### 17.63 Class field loans without active descendant authority

An identity-bearing field declaration does not imply a live descendant identity. Only when the external data-only type check returns NOT_SUPPORTED does an initial projection prepay a real Class getter and reuse the sole receiving graph traversal to inspect actual active Tuple, Nullable and enum fields. None or an empty variant proves absence in that branch; nested wrappers inspect actual children. Statically data-only subtrees retain ordinary complete admission, and dynamic data subtrees retain receiving and copy charges. Active Class, Cell, Function, Error and structs without bounded receiving gain no admission. Arrays additionally prove actual absence under17.64. OOM, budget and other failures propagate immediately instead of becoming a type-unsupported fallback.

The borrowed leaf itself must be exportable data, preventing the loan from replacing an absent branch with an identity. The authentic whole-root loan blocks aliases from rebinding sibling fields while a narrow loan is active. Absence proves no access authority and creates no Value sentinel or second loan protocol. Reborrowing, cleanup, dynamic leaf growth and parent bound propagation retain the sole implementation from17.56–17.62. Traversal stacks and simultaneous delegated receiving scratch share the original frame allowance. All allocation and access pay the same original finite owner; other budgets remain unchanged.

### 17.64 Authentic receiving for internal Arrays with dynamic elements

The sole CTFE path internally executes Array<Class>, Array<Function>, Array<Error> and combinations through admitted Tuples, Nullable, enums or nested Arrays. A type shape prepays fixed headers and inline representation only, never a variable graph. The original explicit owning stack authenticates the current Array and observes its length, prepays every element's static copying/validation span, then follows each actual dynamic element through existing Class fields, Function captures, Cells and active Error values. Each delegated observation prepays complete shallow receiver and element validation. Outer traversal storage and materialization scratch share the original frame allowance; length, multiplication and stack-growth overflow refuse. Internal dynamic structs receive under17.66.

The common Value operation xr_xir_array_observe synchronously observes one element of an already validated Array on its exact arena/Domain. Its caller must prepay the selected type's complete shallow validation and inline materialization span on the same original work owner. The operation pays fixed header observation before using the original storage_unpack to return an owned snapshot without scanning unrelated descendants. It grants no call, member or loan authority; ordinary complete receiving still checks independently. xr_xir_array_get retains its complete receiver admission. This internal observation uses the original Value representation and provides neither foreign deep receiving, a second representation nor a trusted-origin flag.

Array creation/repeated fill and SET/PUSH/whole replacement admit actual incoming graphs before common factories or authorized writes. Writes to a canonical Cell follow original Cell backedge checks, rejecting a Function or wrapper capturing the destination. Class-root paths retain destination-Class backedge checks. Acyclic sharing remains legal, Array copies retain COW, Class elements retain identity aliases, and owned String returns preserve their original snapshot after cleanup replaces an element. Failure publishes no partial result and preserves prior values without refunding charges. Complete FI must fail every actual physical allocation point and retry on the same finite job owner.

Data loans on Class roots may also prove actual absence through Array wrappers: an empty Array or children without active identities may pass, while active Class/Function/Cell/Error still refuse. The leaf must remain externally exportable data and an authentic whole-root loan prevents sibling rebinding during a narrow loan. This permits neither identity leaves nor paths across a second Class. External Array parameters and constant exports containing Class/Function/Error remain refused.

Proper descendant projections on data Cell roots still require the root type to pass external data-only admission. Executing identity elements inside an Array does not prove that descendant identities cannot grow through another alias during a narrow loan. Their cached root receiving bound remains incomplete, so initial loan preparation rejects before acquiring a whole-root snapshot. Whole-root ref on a direct canonical Array Cell does not use that descendant-projection cache and remains executable. Complete identity-root projections retain separate unfinished budget and authority obligations.

Original128M work,64MiB cumulative allocation,8MiB live,65536 steps/frame,128 depth and policy2/8MiB logical output remain. Type/actual graph traversal, materialization and independent Source replay pay the original owner. Public Value/Call/Instance/SourceContext layouts, schema and opcodes remain unchanged, with no alternative evaluator. Scoped positives and FI on a fixed commit establish neither complete P11, every type combination nor provider/formal safety qualification.

### 17.65 Ordinary ref closures and authentic capture prefixes

Ordinary function expressions, arrow closures and local nested functions may declare ref parameters. A complete callable context may supply ref or move mode when the parameter omits its mode. Annotated modes, types and arity must match that context. Other parameter modes, defaults, patterns and rest parameters gain no admission. Calls still require a real mutable place and an explicit ref argument; ordinary values and immutable bindings cannot impersonate a loan.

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

Closed CTFE data may contain recursive type descriptions through finite storage handles such as Array, including Node containing Array<Node>; this grants no cyclic object graph. The original-ledger iterative DFS charges every gray-backedge frame and refuses inline cycles without finite storage and pure Array cycles without a terminal admission query. An admitted metadata backedge does not skip remaining fields: Class, Function, Cell, Error cannot become external constant fields through recursion. Type shapes describe shallow work and mark dynamic subgraphs; they bound neither recursive path depth nor complete actual-value receiving. Private materializer type reception uses the same finite-storage boundary, while its actual materializer call graph must remain acyclic.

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

The leaf/calls CTFE entries may receive closed pure-data arguments already owning authentic Values and immutable TypeArenas: scalars, String, Tuple, Nullable, Array and struct/enum. Top-level Unit remains no argument. Admission covers the entire declared family; an inactive branch cannot smuggle Class, Function, Cell, Error, Task, Atomic or other identities/resources. Every reachable function, target, Checked identity and permission still undergoes complete verification. This section replaces earlier blanket external-composite refusals without admitting unsupported families.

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

The diagnostics of the language server (`xray lsp`, §12.6) come from the same compilation as `xray check` with the same resource limits; there is no second checker:

- One check reads all open documents, and an open document replaces its file. The same texts yield one complete list of diagnostics for each file.
- Positions are zero-based lines and UTF-16 units, as LSP has them. CRLF is one line break, and a CR of its own also ends a line.
- The list of an open document carries the version that was checked. An edit during a check makes that check void, and results of the old version are not published.
- Mistakes in a file that is imported and not open are published for the URI of that file, without a version. When the mistakes are gone or the documents are closed, an empty list takes the former one back.
- A check that could not finish, because of a resource limit or a file that cannot be read, does not mean that there are no mistakes. The former list stays.

### 17.50 Receiving published Source definitions

A persistent Source owner supplies a candidate with only that owner's published, actual Checked Program and registered bindings. History uses an internal module representation distinct from Catalog Libraries. Receiving neither reparses nor concatenates prior Source, changes Program linkage, nor constructs function, generic or nominal identities from query names. It copies and relocates the complete Checked declaration closure through the single Built → Checked → specialization recheck → Lowered pipeline.

Lexical scope is separate from module birth identity. A zero `lexical_scope` owns an independent scope; a nonzero value is one plus its canonical module ordinal. References must remain in bounds and cannot refer to themselves or another reference. Current and accurately received historical session roots share a lexical scope; ordinary imports remain separate. This relation replaces only module-private visibility across inputs. It grants no missing dependency, private-member, initializer-call or runtime-storage permission. Functions, nominal types, slots and initialization keep their exact owning modules.

Owned declarations, Checked packets, specialization provenance matching, effect snapshots and Program proofs preserve and check the relation. All receiving families share the current authoritative protocol revisions and reject old layouts directly. Ordinary historical function, generic and nominal positive cases pass checking and return42 in the VM. These stateless cases do not prove old slot/cell reuse, initialization exactly once or paired REPL publication; runtime correspondence and complete fault and safety gates remain separate requirements.

Runtime receiving first binds a prepared Source record to an actual sealed Program. The ordinary compiler derives its exact specialized/Lowered proof again and compares the verified Program's retained proof digest and target. The record owns the actual receiving module, function, slot and type maps; Checked function ordinals are not assumed to be specialized function ordinals. The Source owner then retains its first actual runtime Domain and accepts subsequent Instance transactions only in that Domain. Sharing a Program does not authorize another Domain.

The receiving transaction owns budgeted module and slot routes to actual birth generations and flattens routes across generations. It inherits readiness only from an actually initialized birth module and skips that completed initializer; it neither copies old values nor substitutes empty initializers. Reads still require current static module permission, actual birth-slot publication and ordinary value admission. Received slots cannot be published again.

The actual Source receiving map and sealed Program proofs establish exact stored-type roots. Only those roots and their component types receive existing type identities. Type-graph checks validate this real correspondence; equal names, shapes or numeric identifiers never establish identity. A receiving type arena retains its birth arena in an acyclic ownership chain. Shared or already used targets cannot be changed, and failure publishes no partial binding. Values and compact-storage recovery retain the object's actual birth type and arena rather than relabeling old handles. Type identity grants no Domain, module-publication, borrow, construction or call permission.

Array length, capacity, indexed reads, reserve, indexed writes and push use the actual data owner arena for element types and layouts after receiving-identity validation. Read-only ROOT_SLOT paths still refer to actual birth slots and check their original publication state. Paths retain the arena of each data edge and match static and actual container types by exact identity. Compact-leaf packing, unpacking, graph scans and destruction recover actual object headers. Existing erased Error views keep their Error tag and actual enum owner rather than becoming concrete enum handles. An Array allocated in the receiving arena can occupy a birth-arena compact element; writes to shared subtrees still copy before mutation and preserve independent copies. These type-coordinate changes never alter object headers or replace Domain or loan authority.

Deep function admission uses the actual function object's birth type arena during its callback, checking the real retained gate, Program, entry, complete declared bounds and capture roles. The receiver context and original work ledger remain in scope; nested admission and failed returns restore the receiver arena. Explicit weakening first validates exact receiving identity and complete signature bounds. When canonical identity is unchanged, a newly constructed carrier without a producer stamp remains in the actual birth arena and retains the real birth gate, entry and captures. A changed bound can construct a receiving carrier only from a receiving body proved by the ordinary compiler; matching shapes or copying producer permission cannot establish this correspondence.

A call of a function value from an earlier input selects its birth Program's entries, arena, admission context and Cell roles from the actual function gate. Each frame retains its own metadata coordinates. The same Call keeps the original executor, frame stack, depth, resumes, cancellation, cleanup and cumulative ledger; failed argument preparation and child exit restore parent metadata without copying or resetting work. VM call arguments, indirect callees, RETURN and generated C RETURN/THROW retain actual object headers rather than reconstructing old values from receiving numeric type identifiers. A worker call across Programs still needs independent sealed producer and invocation correspondence and rejects without it; Sendable cannot replace that proof.

A host call to an old function selects its birth generation only for that execution. Subsequent Source storage receiving starts at the exact published generation, never treating the most recently executed old Program as published Source identity. Pending candidates, foreign Instances and stopped owners still reject. Escaped functions retain the actual birth Program and owned captures after Source, Instance and caller Program references die; final drop releases those leases. These semantics do not establish complete closure families, extra function/generic type roots, full G2/G3, paired REPL coordination or complete resource and safety qualification.

Cell reads and writes use actual birth storage. Cross-arena write lookup charges a bounded walk on the original work ledger; the storage operation still checks its actual Domain and loan authority. Ordinary old-Cell side effects survive a later candidate failure; only new candidate bindings and owned storage are revoked. I64/String and Cell<i64> history, nested Cell/Array identities and writeback have been verified. Real Source Cell reads and writes cover VM, native and both mixed directions. Complete Class/Array operations, complete closure/call families, other historical type roots, full G2/G3, P14 coordination and all resource and safety gates remain unfinished.

A public Source REPL owner owns the real Compiler, its Catalog and one cumulative Instance. A complete MEMORY input must match the namespace supplied at construction. Its once-parsed, authentic AST enters the same paired Source transaction. Only normal return publishes; compile or runtime failure publishes no new declarations and preserves ordinary prior-state writes and spent resources. Poll/wait/resume/cancel use the real runtime driver, and mutation during an output callback returns BUSY. Results, read values and diagnostics own their actual data and survive destruction of the entire REPL and Compiler. If actual candidate retirement still reports LIMIT/OOM, the observed event reports CLEANUP_FAILED and stops the owner while preserving the original terminal result; no fresh allowance is granted.

The public owner applies the existing REPL parser rules before the common Source checker. A real inferred non-Unit tail creates an ordinary immutable declaration, actual slot and typed reader, whose origin remains the caller's unchanged AST node. The default Program entry still returns i64; the coordinator starts the authentic reader through ordinary specialization and lowering correspondence, and initialization evaluates the tail once. The shared formatter prepares complete display from the actual owned return value within the same cumulative output allowance before paired publication. Host display failure aborts the candidate and stops the owner while preserving ordinary old-state effects. In later inputs, it selects the exact published declaration and birth generation. Unit and failed candidates do not replace it; None suppresses display while publishing its actual optional value. Top-level it declarations are reserved, locals may shadow it, and historical functions retain their definition-time result binding. Functions use the existing canonical `<fn>` display. Ordinary and interactive histories cannot be mixed. File byte loading, CLI interaction, the original38 cases, extra generation cases, existing profile/TLS/scheduler behavior, complete fault/safety and SDK/provider gates remain separate completion requirements.

Rooted public REPL text requires a real absolute path and a NULL namespace. The original Compiler's Catalog, manifest limits and cumulative ledger discover the nearest project or SCRIPT authority, lockfile and ordinary relative imports; invalid nearer configuration never falls back to SCRIPT. Caller paths and bytes are borrowed only until begin returns. The original AST owner's descriptor stays exact; the authority-relative locator enters the common Source kernel separately, and the graph owns admitted authority and path copies. Fresh interactive module declarations use a length-delimited identity containing the authentic session namespace, input serial and original canonical identity. Resolver identities and physical I/O roots retain their actual values, while historical Checked names retain their birth values. Repeated input at one file and same-spelling, same-shape types still have distinct declaration births. Names and display ranges grant no historical storage permission. The real FILE entry resolves relative paths, admits the nearest authority and reads a regular-file snapshot on the original Compiler ledger. The same AST transaction owns its bytes after begin returns, even when the path or file changes; missing and nonregular files never fall back to MEMORY. Input completeness runs the real lexer on that same ledger. Open delimiters and unterminated literals require continuation, while other syntax errors remain for the parser; pending input, reentry and resource failure preserve the observation output. No command uses this owner at present (§12.6). Clock, UTC-offset and timer instructions in checked history Programs retain their actual host semantics and effects without widening ordinary library imports. Yield and timer readiness resume only the real epoch/wake; a Task subject observation grants no execution authority. The original 38 cases and every other complete exit gate still require migration and verification.

Struct field reads first resolve the birth arena and ordinal through the existing exact receiving table to obtain the current arena's local type, then apply ordinary value admission. Cross-arena lookup spends the current work allowance. It does not authorize by shape, relabel carriers or interpret a birth ordinal directly in a receiving pool. An unrelated lookalike arena, exhausted work and out-of-range field still reject while preserving empty output.

Visible REPL names and type-display facts are prepared from authentic Source declarations before candidate execution. Only paired publication replaces the public observations. Internal result and function-value slots are excluded from user declarations; the current it has an explicit marker. Root initialization constructs each ordinary function value once in an immutable private slot. Reading uses that slot's real birth reader and does not call the user's function body. Observed birth Source serials, names and type text grant no checking, construction or invocation authority. A type without an admitted display spelling has an absent observation; no replacement name is invented and a valid input is not rejected for that reason.

.type admits one once-parsed expression, evaluates it through the common Source checker and actual typeName logic, and returns an owned String. This temporary candidate can only be aborted; Source publication itself also refuses it. Ordinary old-state effects and cumulative charges remain, while visible metadata and it stay fixed. Assignment and Unit expressions follow actual typeName semantics without source concatenation or rendering. The CLI callers now use the real public owner. The original38 cases and complete profile, lifecycle, resource and safety qualification remain required; public observation/query tests do not discharge those gates.


Cross-input mutable Array push changes the actual Cell through an ordinary checked operation function in its birth Program. The receiver supplies only the exact element value evaluated once. That function performs ARRAY_PUSH through SLOT_PLACE within its birth module; it returns no reference to that binding, loads no foreign slot and creates no second mutable store. Ordinary readonly Array access calls the authentic birth reader, and const mutation still rejects. Operation ordinals and complete signatures come from the original Compiler-owned semantic record and actual Checked receiving table; they are deeply owned, metered and destroyed with that record. Display names grant no permission. This wiring does not complete all Array/struct paths, refs or additional callable families. Original REPL fixtures adopt current syntax: class fields omit var and constructors use init. An anonymous function with an exact Optional return context produces the absent result, preserving no display, an it binding and zero user bindings. Context-free null and the old field modifier still reject.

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

NUL validation carries a distinct SOURCE_INPUT origin. Root text, rooted overlays, actual files and AST/REPL scans retain their original cumulative ledgers. Diagnostic or path receiving retains actual OOM/BUDGET failures; an unrepresentable location returns BUDGET. Failure publishes no Program, declaration or authority, performs no SCRIPT fallback, and allocates nothing during cleanup. Run, check and check --syntax-only report the actual failing location; syntax-only checking still examines only the selected file.

### 17.54 Owned Program receiving for public Source

Public Source and REPL Program construction use the common owning receiver for the actual Lowered Input and Final. Internal transport moves physical ownership without saving semantic verification or granting execution permission. An external packet borrows only its synchronous input; the reader decodes the same kind of owned Input. Before preparation and again after its callbacks, the receiver independently verifies current semantics, complete declarations, body, layouts and actual descriptors. Only success transfers Input, entries and parameter tables together; refusal preserves caller ownership and an empty output. Program retains the received Input's canonical declarations directly. Destruction and failure cleanup request no fresh resources.

A birth function's Source correspondence follows the authentic specialization map and compares the new Lowered body and layouts against Program's owned Input and Final. Equal wire digests do not replace that receiving proof. Module lexical scope, storage and existing birth identities remain part of complete field comparison. Function, member, ref and Task execution permission still comes from the real Program, Instance and Call.

This receiving layout uses Program ABI33; Value24, Call29 and Checked30/semantic76 are unchanged. Program32 and earlier prefixes are rejected without a borrowed Proof/layout reader or compatibility alias. An independent declaration model and host C11 verify the actual Packet and ProgramSpec SDK layout; complete historical SDK vectors remain rejection inputs. Copies, deep reads, comparisons, failures and lifetimes continue to use the original cumulative ledger and first-failure state.


The combined Checked identity is wire32/semantic90. Lexical scope and module storage, CTFE dense denominators and complete materialization/site/binding facts coexist with Map/Set/View, Generator/Iterator and all eleven Channel operations. Type tags are Map9, Set10, Slice11, MutSlice12, Iterator13 and Channel14. STRING_APPEND is153, Map/Set154–175, View176–183, Generator/Iterator184–189 and Channel190–200. Value30/Call35/Program36 bind real object and loan retirement, YIELDED and Channel wait/time protocols, and owning Input/Generator reception. Scalars remain16 bytes and CallConfig with TimeProvider remains168 bytes. SDK SourceModule measurement IDs4600–4608 and HashRequest4700–4708 form380 independently modeled natural-layout fields. Complete packets from all five inputs are rejected before receiving allocation with empty and occupied outputs preserved. Complete historical bytes and independent field models remain; production writer output cannot replace goldens. Final alone owns role and capture facts. Nominal authority requires the actual canonical pool instance, never a declaration ordinal in place of generic arguments or pool identity. C11 policy and SDK identities bind32/90. Combining source does not transfer qualification from any parent.

### 17.83 Canonical Iterator and Generator body development slice

Iterator has one element descriptor, kind11, in the sole Type pool. Descriptor ordinals9/10 belong to the fixed Map/Set input and cannot name Iterator; this isolated input rejects them until their governed implementations are consumed. Operations153–175 remain reserved for that same fixed input and have no admitted stage while their implementation is absent; GENERATOR_YIELD is176. Parameters, result, flags and nominal fields are empty; parameter_span equals the actual element span. Unit and admitted ordinary elements are allowed; internal Cell, unknown types and self/forward edges reject. Equal element descriptors cannot be duplicated. Checked uses the existing kind/span/element fields. Independent decode, cloning, definition contexts, ordinary substitution/inference, access and Lowered verification still inspect the actual element. Protocol revisions are defined only by §17.6; this slice adds no public Value/Call/Program fields or layouts.

Source Iterator<T> binds the complete stdlib/types/iterator.xr declaration and its unique prelude registration. The shared generator owns real locations and source fingerprints; same-name user declarations and receiving contexts grant no native authority. The element gains no additional Sendable requirement. A hidden frame may retain a nonSendable environment, so a Sendable element never proves Iterator Sendable; Task<Iterator<T>> still rejects.

An Iterator<T> function with real yields acquires the Generator role from its own lexical body. The old analyzer is_generator flag grants no role, and nested function yields do not belong to an outer body. The role uses an independent GENERATOR bit in the existing FunctionIdentity. NoSuspend obligations inspect only their own bit. A synthetic defer helper never inherits its enclosing Generator role. Canonical GENERATOR_YIELD has Unit instruction type and an optional operand matching the actual Iterator element; Unit elements have no SSA payload. The declared result remains Iterator while normal body RETURN completes with Unit, so production differs from end of sequence. The qualified body subset covers real Source, independent Checked decode, specialization/Lowered, VM and execution of actual generated native C, including separate Task.yieldNow() scheduling and yield () production.

Authenticated owned Cell parameters, nth consumption and lexical loop close enter through an atomic Checked89/Call34 cutover. The fixed combination uses Wire30/Value27/Call34/Program31; the independent current metadata and common Call/Instance layout rules remain mandatory. The Iterator demand action, its four internal wait kinds and private single-consumer storage remain on the sole protocol. Complete retired Value24/26 Domain prefixes reject before accessing new fields. Complete semantic73, semantic74, semantic84, semantic85, semantic86, semantic87 and semantic88 packets reject at the header without allocation. Independent named-field models derive complete new Generator packets and precise role, element, Unit-payload, ref-parameter and reserved-bit refusals without using product writer output as expectations. A generator entry requires a closed Iterator result and transfers each produced owner through the common Call YIELDED state; normal completion returns Unit. Taking production readies the same frame without allocating a wake. Only actual scheduling suspension owns a wake; ordinary outcome take, Task completion and resume cannot consume a produced value. Cancellation releases any untaken owner.

A direct Source call to a real generator declaration becomes GENERATOR_NEW177; ordinary CALL/FUNCTION_REF/GO operations still cannot execute its body. Creation uses the authenticated current view and the sealed Program caller/instruction site to select the complete callee, result and argument count. The same latent certificate and independent provenance receiving preserve specialization identity; creation executes no body and inherits neither its immediate suspension nor its language errors. Each Iterator owns an independent nonmoving Call frame on the original Instance executor and budget. A parked producer does not block an ordinary root return. Releasing the last external owner only publishes a close signal; the common FIFO executor drains cancellation and cleanup iteratively. Instance close drains active producers before retiring code. Terminal Iterators retain only type Arena and Domain storage. An unstarted producer has not registered its defer, so close must not invent cleanup execution. No common Call/Instance fields are added.

Real yields in named nested and anonymous Source functions likewise belong to independent producer bodies. The closure value refers to an ordinary factory, which only creates the producer through the same sealed GENERATOR_NEW site. Calling the closure does not execute the producer body; a named closure rebuilds its self-reference against the factory. Owned constant String values and logical Array snapshots can remain in hidden producer parameters across suspension. Ordinary generic specialization preserves the same type and capture correspondence; mutation of the creator's Array does not change the captured snapshot. Lexical inventory reserves a separate factory for each closure that actually yields, without granting a role from the legacy analyzer flag. External ref captures still reject exactly. Internal views remain unimplemented.

Mutable captures retain their established shared Cell identity rather than becoming value snapshots. GENERATOR_NEW propagates real operand ownership origins to producer parameters. Only a Cell with the complete OWNED origin and OWNED_CAPTURE role can enter the hidden frame. SCOPED, MODULE, UNKNOWN and mixed origins reject; an unbound Cell parameter grants no ownership role. Direct Source ref parameters and external ref captures still reject. Program receiving derives roles again, the authentic Instance factory obtains its resolver from immutable permissions, and frame preparation rechecks that the Cell is unborrowed and not module storage. A public low-level constructor without that resolver cannot invent this authority. Owned parameters create no loan across suspension. Cleanup helpers retain the existing LEXICAL_CLEANUP protocol against their parent frame. Drain precedes code retirement; an escaped yield retains its own owner.

Source hasNext()/next() bind native identity8 from the complete governed declaration; identities6/7 remain reserved for the fixed Map/Set input. They produce ITERATOR_HAS_NEXT178 and ITERATOR_NEXT179: Unit control instructions with one actual Iterator operand and dedicated normal/error successors. INVOKE_RESULT receives bool or the element; Unit has no SSA payload. These two operations and nth take their suspension effect from the producers that reach the receiver: the built-in string.runes() cursor scans immutable UTF-8 in place and does not suspend; a generator and an Iterator of unknown origin are MAY_SUSPEND. An Iterator value keeps its origin through local variables, aliases and joins. Its origin is unknown when it comes from a parameter, a storage position, or a variable that is captured or lent by ref. Factory values carry latent producer Error facts, which consumption reads without making creation immediately throw. One Iterator admits only one bound consumer at a time; self, reentry and second drivers reject without changing the original wait.

The consumer retains an owned lease in its existing Call wait slot. The wake authenticates executor, activation, generation and ticket. hasNext preserves a cached yield; repeated probes do not advance production. next transfers its cached owner exactly once. Demand without a cache only queues the independent producer on the common FIFO executor; a callback never recursively drives a backend. Task.yieldNow schedules without producing an element or EOS. Terminal delivery follows all producer cleanup. Normal exhaustion or close makes hasNext false and next report the established E0432 panic. Actual producer Error/panic remains observable on later consumption. Consumer cancellation unlinks and requests producer close; final external drop and Instance close use the same drain.

A selected host wake belongs to the current root operation even when an independent producer or Task owns the actual external request. Successful root cancellation immediately revokes that host ticket. A still independent Task wait is selected again by a later poll with a new ticket; an old ticket cannot be accepted before producer cancellation drains. Fully authenticated self-demand is an execution failure and uses the original frame for structured registered cleanup. Wrong Domain/generation/identity remains a protocol rejection. Focused real Source time.sleep, two-level producer Timer waits, normal/cancel/stop/free/drop, forged tickets, self-demand and cyclic second-consumer cases have VM/native and both mixed-direction coverage. This never substitutes for complete external-event, concurrency, FI or safety matrices.

Source nth(index:i64) binds the same governed declaration and produces ITERATOR_NTH180: a Unit control instruction with Iterator and exact i64 operands and dedicated normal/error successors. It discards index produced values from the current position and transfers the next owner. Zero behaves as next; negative indices report E0430 before advancing the producer, and exhaustion during skipping reports E0432. Every discarded owner releases immediately; Unit still counts as one produced value. The same consumer remains bound while the existing FIFO executor advances each production without C recursion. Actual Timers retain their original wait requests. The existing WaitRequest.after_ms word holds a remaining discard count only for internal NTH waits; decrementing it invalidates the old token and never becomes a host Timer duration. Cancellation unlinks before producer cleanup. Errors and panics follow the existing successors, and terminal errors remain repeatably observable.

Source for-in over a built-in Iterator<T> evaluates its receiver once and obtains each owned value through the same canonical hasNext/next operations. Unit bindings have no SSA payload. Loop bindings stay readonly, and a closure captures the value from its own iteration. A real lexical cleanup helper registers before loop entry. Continue retains that registration; break, return, throw, panic and cancellation close through the existing cleanup frontier. Array snapshots and ranges retain their original path without an Iterator helper. Iterator<Unit> loops do not widen ordinary generic T argument domains.

A for-in over a custom value calls iterator() exactly once through ordinary method rules, then uses the same lexical loop on its canonical Iterator result. Nominal READ methods and generic witnesses from declared interfaces retain visibility, complete arguments and defaults, generic proofs, invocation effects and real Source references. A method spelling grants no authority. A ref receiver borrows its original writable path with each selector evaluated once; the ordinary factory return ends that loan, and no value copy recovers write authority. A method that actually yields still cannot retain external ref parameters. A yield in the method's own body installs the same Generator role. Every READ or static generator method exposes one ordinary creation factory while its original body becomes a private Generator entry. Direct calls, bound method values, static method values and declared-interface witnesses select that same public factory. Defaults belong to the factory; the lexical receiver and body locals retain their original method declaration. The factory only creates a parked producer through GENERATOR_NEW; ordinary CALL never executes production. Creation never suspends; `@strict(suspend)` constrains the producer body, where `yield` itself is not a suspension; parameter obligations retain their actual declared types. Verified custom entries cover ordinary and generator methods, escaping bound values, generic method values, explicit calls, declared-interface witnesses and witness values, static defaults, actual factory waits/Errors and ref factories. Prelude Iterable governance, complete remaining receiver/callable capture and worker contexts, labelled/tuple loop heads and remaining legal protocols are not yet complete. An ordinary user interface is not qualified as built-in Iterable.

Internal ITERATOR_CLOSE181 has one Iterator operand, a Unit result and dedicated normal/error successors. It adds no Source close() method. Close skips ordinary producer execution and uses the common FIFO executor to finish only already registered cleanup admitted to neither throw a language Error nor suspend in the language, then resumes the consumer. Internal WAIT_ITERATOR_CLOSE7 authenticates the complete identity in the existing Call wait slot. Cancellation preserves this join without duplicate enqueue or premature unlink. The operation has no language Error or suspension effect. User defer calls to hasNext/next, time.sleep or Task.yieldNow, and escaping Errors, retain the E0387/E0392 obligations. Closing an already terminal producer returns Unit without replaying its sticky body Error. Execution failures and panics retain the common exit protocol.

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
| `E0382` | `XR_ERR_ANALYZE_BORROW_CONFLICT` | borrow conflict, including owner invalidation, overlapping `ref` paths in one call, a change of the place of an argument that is only read before the call returns, a callee, or a cleanup of a generator that it ends, reaching a lent variable or field, a function passed to a callee that may reach a field that the callee lends, a borrow of a shared place that stays live across suspension, and container access through another path during reference iteration, with qualification of reference iteration in §17 |
| `E0383` | `XR_ERR_ANALYZE_BORROW_ESCAPE` | a borrow escapes its owner's scope, or a borrowed container is kept or handed over without `copy`, or a borrowed value that cannot be copied is given away (new name, return, field, container, `move` parameter, escaping closure capture, execution boundary) |
| `E0384` | `XR_ERR_ANALYZE_BORROW_SOURCE` | the borrow source is not a stable, uniquely inferable owner (temporary owner, multi-source return, borrowed from a local) |
| `E0385` | `XR_ERR_ANALYZE_MUST_NOT_SUSPEND` | A function that may suspend stands where one must never suspend: a place whose type is a plain `fn`, a callback parameter that has to be synchronous, a method for an interface or parent method without `suspend fn`, or a `@strict(suspend)` function. The diagnostic lists the calls down to the cause |
| `E0387` | `XR_ERR_ANALYZE_DEFER_MAY_THROW` | an error can escape a `defer` cleanup block (see §8.3.1) |
| `E0388` | `XR_ERR_ANALYZE_MONO_BUDGET` | the program exceeds the monomorphization instance budget (breadth); each instance clones a whole declaration. Unimplemented; see §9.4 |
| `E0389` | `XR_ERR_ANALYZE_MONO_DEPTH` | monomorphization nested past the depth budget; polymorphic recursion (`f<T>` requesting `f<Box<T>>`) has no finite specialization and always reaches it; see §9.4 |
| `E0392` | `XR_ERR_ANALYZE_DEFER_SUSPEND` | a defer body of a generator may suspend or create a task; a defer body of any other function may do both; see §4.9 / §8.3 |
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
| `E0708` | `XR_ERR_CORO_THREAD_REFUSED` | the system keeps refusing a thread that the program cannot go on without |

### 18.5 Syntax Guidance

| Code | C name | Rejected form / meaning |
|--|--|--|
| `E0801` | `XR_ERR_SYN_RETURN_MULTI_REMOVED` | `return a, b` is invalid; return a tuple with `return (a, b)` |
| `E0802` | `XR_ERR_SYN_BINDING_CAPABILITY_REMOVED` | `owned` / `shared` binding syntax is invalid; use `var` or `const` — ownership and sharing are inferred from value capability and explicit copy/move boundaries |
| `E0804` | `XR_ERR_SYN_VOID_REMOVED` | `-> void` is invalid; use `-> ()` or omit the return type |

A runtime panic terminates the process at the fault. `throw <enum>` propagates a declared business error. See §8 and §16.

---

## Appendix A. EBNF Grammar

> Normative source: `spec/source/grammar/language.ebnf`. Chapters and this appendix share productions. Parser conformance requires tests; a target rule does not establish current implementation support.

### A.1 Lexical Layer

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-01 -->
```ebnf
SourceFile ::= Statement*
Comment ::= '//' [^\n]*
         |  '/*' .* '*/'
Identifier ::= IdStart IdContinue*
IdStart    ::= 'a'..'z' | 'A'..'Z' | '_' | NonAsciiUtf8Byte
IdContinue ::= IdStart | '0'..'9'
// The source is first validated as UTF-8. The lexer accepts every non-ASCII UTF-8 byte in identifiers; it does not currently apply XID/NFC normalization.
IntLiteral   ::= DecimalInt | HexInt | BinInt | OctInt
DecimalInt   ::= DecimalDigit ('_'? DecimalDigit)*
HexInt       ::= '0x' HexDigit ('_'? HexDigit)*
BinInt       ::= '0b' ('0' | '1') ('_'? ('0' | '1'))*
OctInt       ::= '0o' ('0'..'7') ('_'? ('0'..'7'))*
FloatLiteral ::= DecimalInt '.' DecimalInt? Exponent?
              |  DecimalInt Exponent
              |  '.' DecimalInt Exponent?
Exponent     ::= ('e' | 'E') ('+' | '-')? DecimalDigit+
DurationLiteral ::= DecimalInt ('.' DecimalInt)? DurationUnit
DurationUnit    ::= 'ns' | 'us' | 'ms' | 's' | 'min' | 'h'
QuotedLiteral ::= StringLiteral | FixedByteLiteral
StringLiteral ::= StringPrefix (InlineQuoted | BlockQuoted)
FixedByteLiteral ::= FixedBytePrefix (InlineQuoted | BlockQuoted)
StringPrefix ::= '' | 'r'
FixedBytePrefix ::= 'b' | 'br' | 'c' | 'cr'
InlineQuoted ::= '"' InlinePayload* '"' | '""'
BlockQuoted ::= QuoteRun ImmediateLineEnding BlockBody BlockClose
QuoteRun ::= '"'{Q}                         // Q >= 3
BlockClose ::= LineStart Indent SameQuoteRun (LineEnding | EOF)
CharLiteral ::= "'" CharBody "'"
CharBody ::= UnicodeScalar | EscapeSeq | '\u{' HexDigit{1,6} '}'
RegexLiteral ::= 're' (InlineQuoted | BlockQuoted)
BoolLiteral ::= 'true' | 'false'
NullLiteral ::= 'null'
```
<!-- /xr-source -->

### A.2 Types

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-02 -->
```ebnf
Type ::= UnionType
UnionType ::= IntersectionType ('|' IntersectionType)*
IntersectionType ::= NullableType
NullableType ::= PrimaryType '?'?
PrimaryType ::= FFIPointerType | CFunctionType | NamedType | FunctionType | TupleType
FFIPointerType ::= ('Ptr' | 'MutPtr') '<' Type '>'
CFunctionType ::= 'CFn' '<' FunctionType '>'
NamedType   ::= QualifiedIdent TypeArgs?
FunctionType ::= 'suspend'? ('sendable' | ThreadModifier)? 'fn' '(' FunctionTypeParams? ')' ThrowsClause? ReturnType?
FunctionTypeParams ::= ParamType (',' ParamType)* ','?
                     | (ParamType ',')* '...' Type ','?
TupleType   ::= '(' Type (',' Type)+ ')'
QualifiedIdent ::= Identifier ('.' Identifier)*
TypeArgs    ::= '<' Type (',' Type)* '>'
TypeList    ::= Type (',' Type)*
```
<!-- /xr-source -->

### A.3 Expressions

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-03 -->
```ebnf
Expression ::= TernaryExpr
TernaryExpr ::= NullCoalesceExpr ('?' Expression ':' Expression)?
NullCoalesceExpr ::= LogicOrExpr ('??' LogicOrExpr)*
LogicOrExpr ::= LogicAndExpr ('||' LogicAndExpr)*
LogicAndExpr ::= BitOrExpr ('&&' BitOrExpr)*
BitOrExpr   ::= BitXorExpr ('|' BitXorExpr)*
BitXorExpr  ::= BitAndExpr ('^' BitAndExpr)*
BitAndExpr  ::= EqualityExpr ('&' EqualityExpr)*
EqualityExpr ::= RelationalExpr (('==' | '!=') RelationalExpr)*
RelationalExpr ::= RangeExpr ((('<' | '<=' | '>' | '>=') RangeExpr) | (('as' | 'is') Type))*
RangeExpr   ::= ShiftExpr (('..' | '..=') ShiftExpr)?
ShiftExpr   ::= AdditiveExpr (('<<' | '>>') AdditiveExpr)*
AdditiveExpr ::= MultiplicativeExpr (('+' | '-') MultiplicativeExpr)*
MultiplicativeExpr ::= UnaryExpr (('*' | '/' | '%') UnaryExpr)*
// range binds looser than every arithmetic operator, tighter than comparison, and is non-associative (a..b..c is a syntax error). A safe cast is `x as T?`, where T? is nullable.
UnaryExpr ::= ('-' | '+' | '!' | '~') UnaryExpr
           |  TryExpr
           |  'copy' UnaryExpr
           |  'move' UnaryExpr
           |  'await' UnaryExpr
           |  GoExpr
           |  'unsafe' Block
           |  PostfixExpr
TryExpr   ::= 'try' ('?' | '!') TernaryExpr
GoExpr    ::= 'go' GoOptions? CallExpr
GoOptions ::= '(' GoOption (',' GoOption)* ')'
GoOption ::= 'name' ':' StringLiteral | 'main' | 'background' | 'pinned'
CallExpr  ::= Primary PostfixOp* '(' ArgList? ')'
PostfixExpr ::= Primary PostfixOp*
PostfixOp   ::= '(' ArgList? ')'              // call
             |  '.' Identifier                 // member
             |  '?.' Identifier                 // optional chain property
             |  '?.' Identifier '(' ArgList? ')'  // optional chain method
             |  '?[' Expression ']'            // optional chain index
             |  '[' Expression ']'             // index
             |  '[' Expression? ':' Expression? ']'  // slice
             |  '!'                            // force unwrap
Primary ::= IntLiteral | FloatLiteral | DurationLiteral
         |  QuotedLiteral | CharLiteral | RegexLiteral
         |  BoolLiteral | NullLiteral
         |  Identifier
         |  ArrayLit | MapLit | StructLit
         |  ArrowLambda
         |  FnExpression
         |  ComptimeExpr
         |  MatchExpr
         |  '(' Expression ')'
         |  '(' Expression (',' Expression)+ ')'  // tuple
ArrayLit ::= '[' (ArrayElem (',' ArrayElem)* ','?)? ']'
ArrayElem ::= '...' Expression | Expression
MapLit   ::= '{' (MapEntry (',' MapEntry)* ','?)? '}'
MapEntry ::= '...' Expression | Expression ':' Expression
StructLit ::= NamedType '{' (StructEntry (',' StructEntry)* ','?)? '}'
StructEntry ::= '...' Expression | Identifier ':' Expression
ArrowLambda ::= Identifier '=>' (Expression | Block)
              | '(' ArrowParams? ')' '=>' (Expression | Block)
ArrowParams ::= ArrowParam (',' ArrowParam)* ','?
ArrowParam  ::= Identifier (':' ParamType)?
FnExpression ::= 'fn' TypeParams? '(' ArrowParams? ')' ThrowsClause? ReturnType? Block
// Note: arrow lambdas cannot declare an explicit return type;
// use `fn(p: T) -> R { ... }` or annotate the binding (`var f: fn(T) -> R = ...`) instead.
ComptimeExpr ::= 'comptime' (Expression | Block)
MatchExpr ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
MatchArm  ::= Pattern ('if' '(' Expression ')')? '=>' (Expression | Block | Assignment)
// An Assignment is an arm only of a match whose value is not used.
ArgList ::= CallArg (',' CallArg)* ','?
CallArg ::= NamedCallArg | PositionalCallArg | '...' Expression | '_'
NamedCallArg ::= Identifier ':' ArgumentValue
PositionalCallArg ::= ArgumentValue
ArgumentValue ::= ('ref' | 'move')? Expression
```
<!-- /xr-source -->


A Unit-returning function type omits `ReturnType`, as in `fn()` or `fn() throws(E)`; explicit `-> ()` is not allowed in type position (§2.8). `extern "C"` declarations and `CFn` callbacks must be non-throwing and cannot carry throwing signatures (§5.2.9).

### A.4 Patterns

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-04 -->
```ebnf
Pattern ::= LiteralPattern
         |  RangePattern
         |  EnumPattern
         |  TypePattern
         |  WildcardPattern
         |  BindingPattern
         |  MultiPattern
         |  TuplePattern
         |  ArrayPattern
LiteralPattern  ::= IntLiteral | FloatLiteral | StringLiteral | CharLiteral | BoolLiteral | NullLiteral
RangePattern    ::= Expression ('..' | '..=') Expression
EnumPattern     ::= EnumVariantPath
                  | EnumVariantPath '{' EnumFieldPatternList? '}'
EnumVariantPath ::= QualifiedIdent
                  | QualifiedIdent TypeArgs '.' Identifier
EnumFieldPatternList ::= EnumFieldPattern (',' EnumFieldPattern)* ','?
EnumFieldPattern ::= Identifier | Identifier ':' Pattern
TypePattern     ::= 'is' Type Identifier?
WildcardPattern ::= '_'
BindingPattern  ::= Identifier
MultiPattern    ::= Pattern (',' Pattern)+
TuplePattern ::= '(' ')' | '(' Pattern ',' (Pattern (',' Pattern)* ','?)? ')'
ArrayPattern ::= '[' (ArrayPatternItem (',' ArrayPatternItem)* ','?)? ']'
ArrayPatternItem ::= Identifier | '_' | '..' Identifier?
```
<!-- /xr-source -->

### A.5 Statements

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-05 -->
```ebnf
Statement ::= ExprStmt
           |  AssignStmt
           |  DiscardStmt
           |  IncDecStmt
           |  VarDecl
           |  ConstDecl
           |  FnDecl
           |  ExternBlock
           |  ClassDecl
           |  StructDecl
           |  InterfaceDecl
           |  EnumDecl
           |  TypeAliasDecl
           |  ImportDecl
           |  ExportDecl
           |  IfStmt
           |  WhileStmt
           |  ForStmt
           |  ForInStmt
           |  ForRefStmt
           |  ForInTupleStmt
           |  ForInPairStmt
           |  MatchStmt
           |  ScopeStmt
           |  SelectStmt
           |  ProvideStmt
           |  ReturnStmt
           |  BreakStmt
           |  ContinueStmt
           |  ThrowStmt
           |  TryStmt
           |  DeferStmt
           |  YieldStmt
           |  Block
           // Note: print/dump are calls inside ExprStmt; go is an expression (GoExpr)

// LineBreak is not a token: it is the outcome of deciding that a line ending
// terminates the statement here. That decision (previous token can end an
// expression + the new line's first token can begin one + not inside '(' / '[')
// is normative; see §1.2.1 for the full definition.
ExprStmt ::= Expression (';' | LineBreak)
AssignStmt ::= Assignment (';' | LineBreak)
DiscardStmt ::= '_' '=' Expression (';' | LineBreak)
IncDecStmt ::= Identifier ('++' | '--') (';' | LineBreak)
Block    ::= '{' Statement* '}'
IfStmt    ::= 'if' '(' Expression ')' Block ('else' 'if' '(' Expression ')' Block)* ('else' Block)?
LoopLabel ::= Identifier ':'
WhileStmt ::= LoopLabel? 'while' '(' Expression ')' Block
ForStmt ::= LoopLabel? 'for' '(' ForInit? ';' Expression? ';' ForStep? ')' Block
ForInStmt ::= LoopLabel? 'for' '(' Identifier 'in' Expression ')' Block
ForInPairStmt ::= LoopLabel? 'for' '(' Identifier ',' Identifier 'in' Expression ')' Block
ForRefStmt ::= LoopLabel? 'for' '(' 'ref' Identifier 'in' Expression ')' Block
             | LoopLabel? 'for' '(' Identifier ',' 'ref' Identifier 'in' Expression ')' Block
MatchStmt ::= 'match' '(' Expression ')' '{' MatchArm (',' MatchArm)* ','? '}'
ReturnStmt   ::= 'return' (Expression | '(' Expression (',' Expression)+ ')')?
BreakStmt    ::= 'break' Identifier?
ContinueStmt ::= 'continue' Identifier?
ThrowStmt ::= 'throw' Expression
TryStmt   ::= 'try' Block CatchClause+
CatchClause ::= 'catch' '(' CatchHeader ')' Block
CatchHeader ::= Identifier (':' Type)?
             |  EnumPattern (',' EnumPattern)*
DeferStmt ::= 'defer' Block

// print is a normal global function call, syntactically an ExprStmt.

// go is an expression returning Task<T, E>. It is not a separate statement category (it appears wrapped in ExprStmt).
ScopeStmt ::= 'scope' ('(' 'isolated' ')')? Block
SelectStmt ::= 'select' '{' SelectArm+ '}'
SelectArm ::= RecvArm | SendArm | ClosedArm | TimeoutArm | DefaultArm
RecvArm    ::= Identifier 'from' Expression '=>' Block
SendArm    ::= Expression 'to' Expression '=>' Block
ClosedArm  ::= 'closed' Expression '=>' Block
TimeoutArm ::= 'after' Expression '=>' Block
DefaultArm ::= '_' '=>' Block
YieldStmt ::= 'yield' Expression
ProvideStmt ::= 'provide' '(' ProvideEntry (',' ProvideEntry)* ','? ')' Block
             // provide is recognized at the start of a statement when '(' follows
             // and the matching ')' is followed by '{' on the same line.
ProvideEntry ::= KeyPath ':' Expression | '...' Expression
KeyPath ::= Identifier ('.' Identifier)?
```
<!-- /xr-source -->

### A.6 Declarations

<!-- xr-source:grammar 020-appendix-a-ebnf-grammar-06 -->
```ebnf
EntryMark ::= '@' 'entry' '(' 'main' ')'
           // On a line of its own, before the first import or declaration of the entry file.
Visibility ::= 'export'
VarDecl ::= 'var' Binding
ConstDecl ::= AttrList? Visibility? 'const' Binding
Binding ::= DeclarationPattern (':' Type)? ('=' Expression)?
         |  Identifier (':' Type)? '=' 'ref' Expression
DeclarationPattern ::= Identifier
                |  '[' DeclarationPattern (',' DeclarationPattern)* ','? ']'
                |  '(' DeclarationPattern (',' DeclarationPattern)+ ','? ')'
FnDecl ::= AttrList? Visibility? 'unsafe'? ThreadModifier? 'fn' Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
           // The unsafe modifier is allowed on module-level declarations.
ThreadModifier ::= 'main' | 'pinned'
ExternBlock ::= 'extern' '"C"' '{' ExternFnDecl+ '}'
ExternFnDecl ::= Visibility? ThreadModifier? 'fn' Identifier '(' ParamList? ')' ReturnType? ';'?
ParamList ::= Param (',' Param)* ','?
Param     ::= Identifier ':' ParamType ('=' Expression)?
           |  '...' Identifier ':' Type
ParamType ::= 'escaping'? ParamMode? Type
// escaping is valid only for function-typed parameters; see the parameter rules.
ParamMode ::= 'ref' | 'move'
ThrowsClause ::= 'throws' ('(' Type ')')?
ReturnType ::= '->' Type | '->' '(' Type (',' Type)+ ')'
Modifier  ::= 'private' | 'protected' | 'override' | 'ref' | 'static' | 'const'
              // public visibility is the default
TypeParams ::= '<' TypeParam (',' TypeParam)* ','? '>'
TypeParam  ::= Identifier (':' Type ('&' Type)*)?         // constraints use ':', multiple use '&'
AliasTypeParams ::= '<' Identifier (',' Identifier)* ','? '>'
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
OperatorDecl ::= 'operator' ( ('==' | '<') '(' Identifier ':' NamedType ',' Identifier ':' NamedType ')' '->' 'bool'
                             | ('+' | '-' | '*' | '/' | '%') '(' Identifier ':' Type ',' Identifier ':' Type ')' '->' Type
                             | '-' '(' Identifier ':' NamedType ')' '->' Type )
                 WhereClause? Block
InitDecl ::= 'init' '(' ParamList? ')' ThrowsClause? Block
StructDecl ::= AttrList? Visibility? 'move'? 'packed'? 'struct' Identifier TypeParams?
               ('align' '(' IntegerLiteral ')')?
               ('implements' NamedType (',' NamedType)*)?
               '{' StructMember* '}'
StructMember ::= FieldDecl | MethodDecl | UnsafeMethodDecl | ThreadMethodDecl | InitDecl | StaticBlock | OperatorDecl
InterfaceDecl ::= Visibility? 'interface' Identifier TypeParams?
                  ('extends' NamedType (',' NamedType)*)?
                  '{' InterfaceMember* '}'
InterfaceMember ::= ('suspend'? ThreadModifier? 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? WhereClause?
EnumDecl       ::= AttrList? Visibility? 'move'? 'enum' Identifier TypeParams?
                   ('implements' NamedType (',' NamedType)*)?
                   '{' EnumVariant (',' EnumVariant)* ','? (EnumMethod | OperatorDecl)* '}'
EnumVariant    ::= Identifier
                 | Identifier '{' EnumFieldDecl (',' EnumFieldDecl)* ','? '}'
EnumFieldDecl  ::= Identifier ':' Type
EnumMethod     ::= 'ref'? ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
                 | 'static' ('unsafe' 'fn')? Identifier TypeParams? '(' ParamList? ')' ThrowsClause? ReturnType? Block
BackingValue   ::= IntLiteral | FloatLiteral | StringLiteral | BoolLiteral
TypeAliasDecl ::= Visibility? 'type' Identifier AliasTypeParams? '=' Type
ImportDecl ::= 'import' ImportMembers 'from' ImportModule
            |  'import' ImportModule ('as' Identifier)?
ExportDecl ::= 'export' '{' ExportSpec (',' ExportSpec)* ','? '}' 'from' StringLiteral
            |  'export' '*' 'from' StringLiteral
ExportSpec ::= Identifier ('as' Identifier)?
ImportMembers ::= '{' ImportMember (',' ImportMember)* ','? '}'
ImportMember  ::= Identifier ('as' Identifier)?
ImportModule  ::= StringLiteral | Identifier ('/' Identifier)?
AttrList ::= PublicAttribute*
PublicAttribute ::= '@test' ('(' ('skip' | 'timeout' ':' IntegerLiteral | 'panics' ':' StringLiteral) ')')?
                  | '@before_each' | '@after_each' | '@before_all' | '@after_all'
                  | '@deprecated' '(' StringLiteral ')'
                  | '@derive' '(' Identifier (',' Identifier)* ')'
```
<!-- /xr-source -->

> These productions and the prose precedence, associativity and disambiguation constraints define the target syntax. Disagreements require correction, not automatic preference for the parser. Finite tests do not prove whole-grammar equivalence.

---

## Appendix B. Keyword Index

<!-- xr-source:keywords index -->
This table is generated from the current lexical declarations. Reservation does not establish feature support. Contextual words are listed in §1.5.8; `out` is an ordinary identifier.

| Keyword | Section |
|--|--|
| `as` | §3.8 |
| `await` | §10.3 |
| `bool` | §2.3.3 |
| `break` | §4.6 |
| `catch` | §8 |
| `class` | §5.3 |
| `comptime` | §3.2 |
| `const` | §5.1 |
| `continue` | §4.6 |
| `defer` | §4.9 |
| `else` | §4.2 |
| `enum` | §5.6 |
| `export` | §11 |
| `extends` | §5.3 |
| `f32` | §2.3.2 |
| `f64` | §2.3.2 |
| `false` | §1.6.4 |
| `fn` | §5.2 |
| `for` | §4.4 |
| `go` | §10.2 |
| `i16` | §2.3.1 |
| `i32` | §2.3.1 |
| `i64` | §2.3.1 |
| `i8` | §2.3.1 |
| `if` | §4.2 |
| `implements` | §5.5 |
| `import` | §11 |
| `in` | §4.4 |
| `interface` | §5.5 |
| `is` | §3.8 |
| `isize` | §2.3.1 |
| `match` | §3.13 / §4.5 |
| `new` | §3.14 |
| `null` | §1.6.4 |
| `operator` | §5.9 |
| `packed` | §5.2.9 |
| `private` | §5.3 |
| `protected` | §5.3 |
| `return` | §4.7 |
| `rune` | §2.3.5 |
| `scope` | §10.7 |
| `select` | §10.6 |
| `static` | §5.3 |
| `string` | §2.3.4 |
| `struct` | §5.4 |
| `super` | §5.3 |
| `this` | §5.3 |
| `throw` | §8 |
| `true` | §1.6.4 |
| `try` | §8 |
| `type` | §5.7 |
| `u16` | §2.3.1 |
| `u32` | §2.3.1 |
| `u64` | §2.3.1 |
| `u8` | §2.3.1 |
| `union` | §5.2.9 |
| `unsafe` | §3.2 / §5.2 |
| `usize` | §2.3.1 |
| `var` | §5.1 |
| `where` | §9.1 |
| `while` | §4.3 |
| `yield` | §3.16 |
<!-- /xr-source -->

---

## Appendix C. Operator Index

The complete operator listing organized by purpose is in [§1.7](#17-operators-and-tokens); detailed precedence is in [§3.1](#31-precedence-and-associativity).

| Group | Operators |
|--|--|
| Arithmetic | `+` `-` `*` `/` `%` |
| Bitwise | `&` `\|` `^` `~` `<<` `>>` |
| Comparison | `==` `!=` `<` `<=` `>` `>=` |
| Logical | `&&` `\|\|` `!` |
| Assignment | `=` `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` |
| Statements | `++` `--` |
| Value mapping | `=>` |
| Types, ranges, and spread | `?` `??` `?.` `?[` `!` `\|` `->` `...` `..` `..=` `is` `as` |

---

## Appendix D. Standard Library Module Index

The full set of 26 stdlib modules (native, pure Xray, or mixed) is documented in [§15](#15-standard-library-overview).

| Module | Purpose |
|--|--|
| `base64` | Base64 encode/decode |
| `cluster` | distributed cluster |
| `compress` | compression (gzip/zlib/deflate) |
| `crypto` | cryptographic hashes |
| `csv` | CSV parsing/serialization |
| `datetime` | date and time |
| `encoding` | character encoding conversion |
| `http` | HTTP/REST |
| `inbox` | work handed to the main thread |
| `io` | file I/O |
| `log` | structured logging |
| `math` | math functions |
| `mem` | raw memory and managed Buffer |
| `net` | TCP/UDP/TLS |
| `os` | operating system |
| `parallel` | structured CPU parallelism |
| `path` | path manipulation |
| `runtime` | counters of live values, open handles and shared synchronization storage |
| `sync` | coroutine synchronization primitives |
| `sys` | OS-thread and low-level synchronization surface |
| `time` | time / timer / sleep |
| `toml` | TOML parsing |
| `url` | URL parsing/construction |
| `ws` | WebSocket |
| `xml` | XML parsing |
| `yaml` | YAML parsing |

---

## Appendix E. Differences from Other Languages

Xray draws inspiration from many existing languages but has notable differences worth highlighting.

### E.1 vs JavaScript / TypeScript

| Dimension | JS/TS | xray |
|--|--|--|
| Static typing | Optional in TS | **Mandatory**; schema-less data explicitly uses `JSON.Value` / `JSON.Object` |
| Numerics | Single `number` (double) | `i64` and `f64` strictly distinguished |
| Conditions | truthy / falsy | conditions must be `bool`; nullable presence requires `value != null`; i64/string have no truthy conversion |
| Equality | `===` is strict, `==` is weak (string↔number coercion) | Only `==`/`!=`; value equality only promotes numeric i64↔f64, and `===`/`!==` are not operators |
| Closure capture | by reference | by reference (default); `go` closures are strictly restricted |
| Objects | dynamic fields | `{key: value}` is a Map; fixed fields use nominal structs and dynamic JSON uses `JSON.Object` |
| import | ES Modules | xray-specific syntax (stdlib uses unquoted form) |
| Concurrency | async / Promise | coroutines + channels |

### E.2 vs Go

| Dimension | Go | xray |
|--|--|--|
| Type system | simple + implicit interfaces | richer + explicit `implements` |
| Error handling | multiple return values + `err != nil` | value-return error channel (`throw` / `catch`) + `T?` |
| Coroutines | `go func() {}` (statement) | `go expr` (expression returning `Task<T>`) |
| Awaiting | no direct equivalent (channels/WaitGroup) | `await t`, `Task.all([...])`, `Task.first([...])` |
| Channels | built-in `chan T`, `<-` operator | `Sender<T>` and `Receiver<T>` endpoints with `send`/`recv`/`trySend`/`tryRecv` methods |
| `select` arms | `case x := <-ch:` / `case ch <- v:` / `default:` | `x from ch ->` / `v to ch ->` / `after ms ->` / `_ ->` |
| Memory management | concurrent tri-color tracing GC | reference counting, no cycle collector; the program breaks a cycle with a `Weak<T>`, by emptying a field or with a method that closes the group (§16.3). Published const roots and synchronized handles use a verified shared domain |
| Classes / inheritance | none (struct + interface only) | classes with inheritance |
| Generics | since 1.18 | yes; monomorphized by concrete type or backend representation |

### E.3 vs Rust

| Dimension | Rust | xray |
|--|--|--|
| Memory safety | full borrow checker | inferred uniqueness, `move`, and const/synchronized capabilities across execution boundaries; borrowed views such as `Slice` have static lifetime restrictions (see §2.4.2) |
| Errors | `Result<T, E>` | value-return error channel (`throw` / `catch`) |
| Type inference | strong Hindley-Milner | bidirectional inference |
| Traits | full | similar to `interface`, fewer features |
| Performance | near C | bytecode VM, or native AOT through a C toolchain |
| Compile-time | macros / const | restricted `comptime` evaluator plus optimizer constant folding |

### E.4 vs Python

| Dimension | Python | xray |
|--|--|--|
| Typing | dynamic (optional hints) | static |
| GIL | yes | none (M:N coroutines) |
| Strings | unicode str | utf-8 string |
| Indentation | mandatory | free-form (`{}`) |
| Classes | dynamic attributes | static fields |
| Performance | CPython slow | bytecode VM; performance-sensitive programs may be compiled to native executables with `xray build` |

### E.5 vs Swift

| Dimension | Swift | xray |
|--|--|--|
| Optional `?` | yes | yes |
| `!` unwrap | yes | yes |
| Error handling | `try?` yields nil and a failed `try!` terminates the program | Declared errors propagate by signature. On failure `try?` yields null and `try!` triggers a fatal panic. |
| struct vs class | value/reference | value/reference |
| Protocols | strong | `interface`, weaker |
| Concurrency | actors + async/await | coroutines + channels + `go`/`await`/`scope` |

---

## Appendix F. Glossary

| Term | Definition |
|--|--|
| **AOT** | Ahead-of-Time compilation: LIR generates C and the selected C toolchain produces a native binary at build time |
| **AST** | Abstract Syntax Tree: intermediate representation produced by the parser |
| **Arena** | Bulk allocator: every allocation is freed together |
| **Array<u8>** | Byte buffer type (see §2.4.6) |
| **Slice<T>** | Borrowed view over contiguous element storage owned by another value; owns no data and is constrained by borrow lifetimes (see §2.4.2) |
| **borrow** | Access to another value's storage without taking ownership; `Slice<T>`, `ref` parameters, and `Ptr<T>` / `MutPtr<T>` are all borrows and share the `E0382` / `E0383` / `E0384` rules |
| **rune** | Primitive type for one Unicode scalar value; not numeric and not an alias of `u32` (see §2.3.5) |
| **Channel** | Typed inter-coroutine communication pipe (see §10.5) |
| **closure** | Function value that captures outer variables |
| **coroutine** | User-space, suspendable/resumable execution flow |
| **defer** | Static deferred cleanup that runs in LIFO order on every exit edge crossing its owning lexical scope (see §4.9) |
| **enum** | Enumeration type (see §5.6) |
| **GC** | Generic term for garbage collection; Xray has no tracing GC or cycle collector. Object death is driven only by reference counting, which makes its point exact; a cycle is not collected; the program breaks one of its references, for example with a `Weak<T>` (§16.3) |
| **safepoint** | Safe location where the scheduler can observe preemption, cancellation, or suspension state |
| **goroutine** | Equivalent of an xray coroutine; launched by `go CallExpr`, with inline logic written as an immediately invoked lambda |
| **hoisting** | Implicit declaration of a name before its first use |
| **IC** | Inline Cache: optimization of property/method dispatch |
| **interface** | Interface type (see §5.5) |
| **JIT** | Just-In-Time compilation; Xray does not currently implement a JIT |
| **lvalue / rvalue** | Assignable left-hand-side value vs. value-only right-hand-side |
| **monomorphization** | Build-time specialization of generics into concrete type/representation versions; generic functions may share I64 / F64 / PTR / BOOL representation versions, while generic classes / structs are fully specialized by concrete type |
| **move** | Ownership transfer for an inferred-unique root with no live alias/loan (see §7.3) |
| **nullable** | A nullable type `T?` whose value may be `null` |
| **pattern** | A pattern used in `match` and destructuring (see §6) |
| **scope** | Lexical scope |
| **synchronized shared capability** | Internal compiler-granted capability for audited handles such as Channel/Atomic/Mutex; not a public storage modifier |
| **SSA** | Static Single Assignment: IR where each variable is assigned only once |
| **struct** | Value-type class (see §5.4) |
| **TCO** | Tail-Call Optimization |
| **trait** | Rust terminology; xray uses `interface` |
| **condition expression** | Control-flow condition: must be `bool`; nullable values require an explicit comparison; see §2.3.3 |
| **grapheme cluster** | User-perceived character that may contain multiple Unicode scalars; `len(string)` and rune iteration operate on Unicode scalars, not grapheme clusters |
| **union** | Union type `A \| B` |
| **Unicode scalar value** | Legal Unicode code point in `U+0000..U+10FFFF`, excluding the surrogate range `U+D800..U+DFFF` |
| **upvalue** | Outer variable captured by a closure |
| **VM** | Virtual Machine: xray bytecode VM |
| **write barrier** | Hook inserted by the GC on pointer updates |
