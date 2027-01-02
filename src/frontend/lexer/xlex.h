/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlex.h - Lexical analyzer (tokenizer)
 *
 * KEY CONCEPT:
 *   Converts source code text into a stream of tokens for the parser.
 *   Supports trivia (comments) preservation for code formatting.
 */

#ifndef XLEX_H
#define XLEX_H

#include <stdbool.h>
#include "../../base/xdefs.h"
#include "../../base/xcompile_state.h"
#include "../../base/xcompile_request.h"
#include "../../base/xarena.h"

// ============================================================================
// Trivia System - Comment Preservation
// ============================================================================

// Trivia types (non-semantic tokens attached to real tokens)
typedef enum {
    TRIVIA_LINE_COMMENT,   // // comment
    TRIVIA_BLOCK_COMMENT,  // /* comment */
} XrTriviaType;

// Single trivia item (comment)
typedef struct XrTrivia {
    XrTriviaType type;
    const char *start;      // Pointer to start of comment text
    int length;             // Length of comment text (excluding delimiters)
    int line;               // Line number where comment starts
    struct XrTrivia *next;  // Linked list for multiple comments
} XrTrivia;

// Token type definitions
// Contains all lexical tokens for the Xray language
typedef enum {
    // Single character tokens
    TK_LPAREN = '(',     // (
    TK_RPAREN = ')',     // )
    TK_LBRACE = '{',     // {
    TK_RBRACE = '}',     // }
    TK_LBRACKET = '[',   // [
    TK_RBRACKET = ']',   // ]
    TK_COMMA = ',',      // ,
    TK_DOT = '.',        // .
    TK_COLON = ':',      // :
    TK_SEMICOLON = ';',  // ; used for for-loop separators etc.
    TK_PLUS = '+',       // +
    TK_MINUS = '-',      // -
    TK_STAR = '*',       // *
    TK_SLASH = '/',      // /
    TK_PERCENT = '%',    // %
    TK_HASH = '#',       // # (for Set literal)
    TK_AMP = '&',        // & (bitwise and)
    TK_CARET = '^',      // ^ (bitwise xor)
    TK_TILDE = '~',      // ~ (bitwise not)

    // Multi-character tokens (start from 256 to avoid ASCII collision)
    TK_EQ = 256,       // ==
    TK_NE,             // !=
    TK_LT,             // <
    TK_LE,             // <=
    TK_GT,             // >
    TK_GE,             // >=
    TK_LSHIFT,         // <<
    TK_RSHIFT,         // >>
    TK_ASSIGN,         // =
    TK_PLUS_ASSIGN,    // +=
    TK_MINUS_ASSIGN,   // -=
    TK_MUL_ASSIGN,     // *=
    TK_DIV_ASSIGN,     // /=
    TK_MOD_ASSIGN,     // %=
    TK_AND_ASSIGN,     // &=
    TK_OR_ASSIGN,      // |=
    TK_XOR_ASSIGN,     // ^=
    TK_LSHIFT_ASSIGN,  // <<=
    TK_RSHIFT_ASSIGN,  // >>=
    TK_INC,            // ++
    TK_DEC,            // --
    TK_AND,            // &&
    TK_OR,             // ||
    TK_NOT,            // !

    // Keywords (TK_FIRST_KEYWORD must be first, TK_LAST_KEYWORD must be last)
    TK_FIRST_KEYWORD,
    TK_VAR = TK_FIRST_KEYWORD,  // var
    TK_CONST,                   // const
    TK_COMPTIME,                // comptime - force compile-time expression evaluation
    TK_IF,                      // if
    TK_ELSE,                    // else
    TK_WHILE,                   // while
    TK_FOR,                     // for
    TK_IN,                      // in (for for-in loop)
    TK_IS,                      // is (runtime type check)
    TK_BREAK,                   // break
    TK_CONTINUE,                // continue
    TK_RETURN,                  // return
    TK_YIELD,                   // yield (cooperative coroutine yield, statement form)
    TK_NULL,                    // null
    TK_TRUE,                    // true
    TK_FALSE,                   // false
    TK_CLASS,                   // class
    TK_STRUCT,                  // struct
    TK_UNION,                   // union
    TK_PACKED,                  // packed
    TK_EXTENDS,                 // extends
    TK_INTERFACE,               // interface
    TK_IMPLEMENTS,              // implements
    TK_WHERE,                   // where (generic constraint clause)
    TK_FN,                      // fn (unified function keyword)
    TK_NEW,                     // new
    TK_THIS,                    // this
    TK_SUPER,                   // super
    TK_STATIC,                  // static
    TK_PRIVATE,                 // private
    TK_PROTECTED,               // protected
    TK_OPERATOR,                // operator
    TK_ENUM,                    // enum
    TK_MATCH,                   // match
    TK_TYPE_ALIAS,              // type (type alias definition)

    // Exception handling keywords
    TK_TRY,    // try
    TK_CATCH,  // catch
    TK_THROW,  // throw

    // Module system keywords
    TK_IMPORT,  // import
    TK_EXPORT,  // export
    TK_AS,      // as (infix operator: expr as Type)

    // Coroutine keywords
    TK_GO,      // go - spawn coroutine
    TK_AWAIT,   // await - wait for coroutine
    TK_SELECT,  // select - multiplexing
    TK_DEFER,   // defer - deferred execution
    TK_SCOPE,   // scope - structured concurrency
    TK_UNSAFE,  // unsafe - FFI / raw-pointer escape hatch block

    // Type keywords. Exact scalar spellings are generated and audited from
    // shared/xr_exact_scalar_registry.def.
    TK_STRING,  // string
    TK_BOOL,    // bool
    TK_RUNE,    // rune (Unicode scalar value)
    TK_I8,
    TK_I16,
    TK_I32,
    TK_I64,
    TK_U8,
    TK_U16,
    TK_U32,
    TK_U64,
    TK_F32,
    TK_F64,
    TK_ISIZE,
    TK_USIZE,
    // None of the uppercase native type names are lexer keywords any
    // more. Array / Channel / DateTime / Json / Map /
    // Range / Regex / Set all reach the parser as plain
    // TK_NAME tokens and resolve through the prelude symbol table. Channel additionally gets a contextual
    // intercept in xr_parse_variable so that `Channel(...)` still
    // produces a dedicated AST_CHANNEL_NEW node.
    TK_LAST_KEYWORD = TK_USIZE,

    // Contextual keywords (NOT in keyword range — can be used as identifiers)
    // These are recognized by the parser via string comparison, not by the lexer.
    TK_FROM,       // from (import/select context only)
    TK_TO,         // to (select send context only)
    TK_DEFAULT,    // default (reserved for future use)
    TK_CANCELLED,  // cancelled() (coroutine context only)
    TK_REF,        // ref (parameter modifier context only)
    TK_MOVE,       // move (ownership transfer context only)

    // Type operators
    TK_QUESTION,           // ? (optional type)
    TK_QUESTION_DOT,       // ?. (optional chaining: property/method)
    TK_QUESTION_LBRACKET,  // ?[ (optional chaining: index access)
    TK_PIPE,               // | (union type)
    TK_ARROW,              // -> (return type or function type)
    TK_FAT_ARROW,          // => (lambda body or match/select arm)
    TK_DOT_DOT_DOT,        // ... (rest/spread operator)
    TK_RANGE,              // .. (range operator)
    TK_RANGE_INCLUSIVE,    // ..= (inclusive range operator)
    TK_NULLISH_COALESCE,   // ?? (nullish coalescing operator)
    TK_UNDERSCORE,         // _ (wildcard pattern, for match expression)

    // New syntax tokens
    TK_AT,               // @ - attribute marker (@test, @before_each etc.)

    // Literals and identifiers
    TK_LITERAL_INT,          // integer literal
    TK_LITERAL_FLOAT,        // float literal
    TK_LITERAL_DURATION,     // decimal magnitude followed immediately by a unit
    TK_LITERAL_STRING,       // string literal
    TK_LITERAL_BYTE_STRING,  // b"..." fixed [u8; N] literal
    TK_LITERAL_C_STRING,     // c"..." fixed [u8; N+1] literal with trailing NUL
    TK_LITERAL_RUNE,         // rune literal: 'a', '\n', '\u{1F600}'
    TK_LITERAL_REGEX,        // re"..." raw regex literal
    TK_NAME,                 // identifier

    // Template string
    TK_TEMPLATE_STRING,  // template string `hello ${name}`

    // Raw string (r prefix, no escape processing)
    TK_RAW_STRING,           // r"..." - raw string, no escapes
    TK_RAW_TEMPLATE_STRING,  // r`...` - raw template string, no escapes but ${} interpolation

    // Special
    TK_EOF,   // end of file
    TK_ERROR  // error
} XrTokenType;

// Orthogonal facts shared by every double-quoted literal family. Token type
// carries the semantic value lane; these fields carry spelling decisions that
// the parser and formatter must preserve.
typedef enum {
    XR_QUOTED_NONE = 0,
    XR_QUOTED_STRING,
    XR_QUOTED_BYTES,
    XR_QUOTED_C_BYTES,
    XR_QUOTED_REGEX,
} XrQuotedLiteralKind;

typedef enum {
    XR_LITERAL_ESCAPED = 0,
    XR_LITERAL_RAW,
} XrLiteralEscapeMode;

typedef enum {
    XR_LITERAL_INLINE = 0,
    XR_LITERAL_BLOCK,
} XrLiteralSourceForm;

// A duration suffix is at most three ASCII letters. Zero means no unit.
XR_FUNC uint64_t xr_duration_unit_nanos(const char *text, size_t length);

// Token structure
//
// Position contract (L-02):
//   `line` and `column` are the START position of the token, even when the
//   token spans multiple lines (string / raw string / template / block comment).
//
// Error contract (L-03):
//   For type == TK_ERROR, `error_message` carries the diagnostic text and
//   `start` continues to point at the offending character in source. For all
//   other token types `error_message` is NULL. Callers MUST use
//   `token.error_message` to format diagnostics, never `token.start`.
typedef struct Token {
    XrTokenType type;
    const char *start;
    int length;
    int line;
    int column;                 // 1-indexed column number
    bool has_leading_space;     // true if whitespace before this token (for generic disambiguation)
    const char *error_message;  // Diagnostic text for TK_ERROR tokens; NULL otherwise.
    XrTrivia *leading_trivia;   // Comments before this token
    XrTrivia *trailing_trivia;  // Inline comment after this token (same line)
    XrQuotedLiteralKind quoted_kind;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
    int prefix_length;
    int quote_count;
} Token;

// Scanner state
// All tokens and trivia borrow this exact arena; copies borrow the same owner.
// A place of a text that holds mistakes: a part to pass over up to `end`, and
// tokens to supply in front of it. So many `}` come first, and then what
// `supplied` lists, if it is given: brackets, `A` for `=>` and `0` for `null`.
typedef struct XrSourceGap {
    const char *start, *end;
    int braces;
    const char *supplied;
} XrSourceGap;
typedef struct XrSourceGaps {
    XrSourceGap *rows;
    int first, count;  // The rows before `first` lie behind the scanner.
} XrSourceGaps;
// A part of a text that was passed over, as its tree tells it.
typedef struct XrUnreadText {
    int line, column, end_line, end_column;
} XrUnreadText;

typedef struct Scanner {
    XrCompileState *state;
    XrCompileRequestControl *request; /* Borrowed only while this scanner is live. */
    size_t poll_bytes;
    XrArena *arena;
    const char *source;            // source code string
    const char *start;             // current token start position
    const char *current;           // current scan position
    const char *end;               // end of source (past last char)
    int line;                      // current line number (current scan position)
    const char *line_start;        // start of current line (current scan position)
    int start_line;                // line number where the current token starts (L-02)
    const char *start_line_start;  // line_start at the moment the token began (L-02)
    int first_line_columns;        // columns before a fragment on its first line
    int later_line_columns;        // columns removed from every later line of a fragment
    bool had_leading_space;        // tracks if whitespace was skipped before current token
    bool collect_trivia;           // whether to collect comments as trivia
    XrTrivia *pending_trivia;      // collected trivia for next token
    XrTrivia *trivia_tail;         // tail pointer for O(1) append
    const char *pending_error;     // source/comment error to emit as the next TK_ERROR
    // Only for a text that may hold mistakes; NULL in every ordinary compilation.
    // A block comment without an end then covers one line.
    const XrSourceGaps *gaps;
    const char *supplied_at;       // where the last missing token was supplied,
    int supplied;                  // and how many were there
} Scanner;

// Scanner functions
// Scans a fragment that begins inside a larger text (an interpolation, an
// editor prefix, an expression). A leading U+FEFF is an ordinary character.
XR_FUNC XrCompileResourceStatus xr_compile_scanner_open(Scanner *scanner, XrCompileState *state, XrArena *arena, const char *source, XrCompileRequestControl *request);
// Scans a complete source text. A leading UTF-8 byte-order mark (EF BB BF) is
// skipped: tokens, lines and columns start after it, while token pointers stay
// in the caller's buffer, so byte offsets remain file-relative.
XR_FUNC XrCompileResourceStatus xr_compile_scanner_open_source(Scanner *scanner, XrCompileState *state, XrArena *arena, const char *source, bool collect_trivia, XrCompileRequestControl *request);
XR_FUNC Token xr_scanner_scan(Scanner *scanner);

// Trivia belongs to the scanner arena and is never individually freed.

#endif  // XLEX_H
