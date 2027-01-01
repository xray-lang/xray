/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_nodes_common.h - AST common base types
 *
 * KEY CONCEPT (P-03):
 *   Forward decls + the small "leaf" structs that every other AST topic
 *   header (expr / stmt / decl) reuses. Splitting xast_nodes.h was
 *   forced by the 800-line hard limit.
 *
 *   IMPORTANT: this header MUST NOT define struct AstNode itself; the
 *   union over all node payloads lives in xast_nodes.h, after all four
 *   topic headers have been pulled in.
 */

#ifndef XAST_NODES_COMMON_H
#define XAST_NODES_COMMON_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "xast_types.h"
#include "xerror_syntax.h"
#include "../lexer/xlex.h"
#include "../../shared/xr_derive_flags.h"
#include "../../shared/xr_source_words.h"

typedef struct AstNode AstNode;
typedef struct XrTypeRef XrTypeRef;
struct XrArena;

/* ========== Leaf / shared primitives ========== */

typedef struct XrExpressionSpan { XrNameSpan start,end; } XrExpressionSpan;

/* Labels are syntax owned by the AST arena, in written argument order.
 * A missing name denotes a positional argument. */
typedef struct XrCallArgLabel {
    char *name;
    XrNameSpan span;
} XrCallArgLabel;

typedef struct BinaryNode {
    AstNode *left;
    AstNode *right;
} BinaryNode;

typedef struct UnaryNode {
    AstNode *operand;
} UnaryNode;

// Literal node
typedef struct LiteralNode {
    LiteralKind kind;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
    /* Exact decoded byte count; the storage terminator is not payload. */
    size_t string_length;
    /* Integer literals keep their original 64-bit bit pattern so uint64
     * contexts can distinguish 0xffff_ffff_ffff_ffff from a parse-time
     * signed overflow. raw_value.int_val remains the signed view used by
     * older call sites. */
    uint64_t int_bits;
    bool int_overflows_i64;
    /* Exact owned decimal spelling permits rounding at the contextual width. */
    const char *decimal_text;
    size_t decimal_length;
    /* String literals only: true when this node is a literal chunk of a
     * template string rather than a value in its own right. `"a${"b"}"` holds
     * two string literals — the chunk `a` and the interpolated `"b"` — and
     * nothing else tells them apart, so the formatter would print the second
     * one unquoted and silently turn the template into `"ab"`. */
    bool is_template_chunk;
    union {
        int64_t int_val;
        double float_val;
        const char *string_val;
        uint32_t rune_val;
        bool bool_val;
        const char *regex_pattern;
    } raw_value;
} LiteralNode;

typedef struct FixedBytesLiteralNode {
    const uint8_t *payload;
    size_t payload_length;
    bool append_nul;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
} FixedBytesLiteralNode;

/* Words that the grammar takes in any order, as the source wrote them. Each
 * word is a flag of one owner, kept as the number of its bit plus one in four
 * bits. The first word has the lowest four bits, and zero ends the list. */
typedef uint32_t XrWordOrder;

static inline void xr_word_order_add(XrWordOrder *order, uint32_t flag) {
    unsigned code = 1, shift = 0;
    for (; flag > 1; flag >>= 1) ++code;
    while (shift < 28 && *order >> shift) shift += 4;
    *order |= (uint32_t) code << shift;
}
/* Takes the first word from `order` and returns its flag, or zero at the end. */
static inline uint32_t xr_word_order_take(XrWordOrder *order) {
    unsigned code = *order & 15u;
    *order >>= 4;
    return code ? 1u << (code - 1) : 0;
}

// What @strict promises about a function and all that it calls.
typedef enum XrStrictFlags {
    XR_STRICT_SUSPEND = 1u, // It never waits.
    XR_STRICT_ALLOC = 2u,   // It never allocates memory.
} XrStrictFlags;

// Public attribute node.
typedef struct XrAttribute {
    AttributeKind kind;
    int timeout;
    // Optional @deprecated message, the C function of @native, or the function
    // that @by_type implements. Arena-allocated, NUL-terminated; NULL when absent.
    const char *str_arg;
    // The words in the parentheses: XR_DERIVE_* of @derive, XrNativeEntryFlags
    // of @native and XrStrictFlags of @strict; 0 for any other attribute.
    uint32_t flags;
    // Numeric part of the expected fatal diagnostic, or zero for other attributes.
    uint32_t panic_code;
    // The same words as the source wrote them.
    XrWordOrder order;
    // The type arguments that @by_type implements a function for.
    XrTypeRef **types;
    int type_count, type_capacity;
} XrAttribute;

// Destructuring pattern structure (flat only, no nesting)
typedef struct XrDestructurePattern {
    PatternType type;
    bool is_hole;    /* PATTERN_SKIP: nothing was written, as in `[a, , b]` */

    union {
        struct {
            struct XrDestructurePattern **elements;
            int element_count;
        } array;

        struct {
            char *name;
            XrTypeRef *type;
            uint32_t symbol_id;
        } identifier;
    } as;
    /* Parser-owned exact binding token span; never grants type permissions. */
    int line, column, end_line, end_column;
} XrDestructurePattern;

/* ========== Program / Block ==========
 *
 * Program node arena rules:
 *   arena owns all AST memory for this program (set by xr_parse_*).
 *   When owns_arena is true, xr_program_destroy destroys it.
 *   When false (e.g. xr_parse_recoverable with caller-provided arena),
 *   xr_program_destroy is a no-op.
 */
typedef struct ProgramNode {
    AstNode **statements;
    int count;
    int capacity;
    struct XrArena *arena;
    bool owns_arena;
    /* The text that was parsed, kept in the arena for tools that write source
     * again; the tree itself has no comments. NULL in an ordinary compilation. */
    const char *source;
    XrNameSpan entry_main; /* '@entry(main)'; line zero when it is not written */
    /* What an editor's parse left out because of a mistake, in order. */
    const XrUnreadText *unread;
    int unread_count;
} ProgramNode;

// Block node
typedef struct BlockNode {
    AstNode **statements;
    int count;
    int capacity;
    /* Canonicalizer value block: `{ var __t = recv; <expr using __t> }`,
     * produced when a place expression must be evaluated exactly once
     * (spec §3.0 E5/E6).  It is an expression, not a user scope: its last
     * statement produces the block's value and it declares no defer scope.
     * A user-written block never carries this, so an unflagged AST_BLOCK in
     * expression position stays a compiler bug. */
    bool is_canon_value_block;
} BlockNode;

#endif  // XAST_NODES_COMMON_H
