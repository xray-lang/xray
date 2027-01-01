/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_decl.c - Function and container declaration parsing
 *
 * KEY CONCEPT:
 *   Parsing for function declarations, class declarations,
 *   array/map/set literals, destructuring patterns, and
 *   enum/type declarations.
 */

#include "xparse_internal.h"
#include "xtype_ref.h"
#include "xattribute_registry.h"
#include "../../base/xchecks.h"
#include "../../base/xarena.h"
#include "../../base/xutf8.h"
#include "../../shared/xerror_codes.h"
#include "../../shared/xnative_registry.h"
#include "xtype_scope.h"
#include "../xdiag_fmt.h"
#include "../lexer/xquoted_literal.h"

static bool current_can_start_top_level_after_recovery(Parser *parser) {
    if (!xr_parser_healthy(parser)) return false;
    return xr_parser_check(parser, TK_AT) || xr_parser_check(parser, TK_CLASS) ||
           xr_parser_check(parser, TK_STRUCT) || xr_parser_check(parser, TK_UNION) ||
           xr_parser_check(parser, TK_PACKED) || xr_parser_check(parser, TK_INTERFACE) ||
           xr_parser_check(parser, TK_ENUM) || xr_parser_check(parser, TK_FN) ||
           xr_parser_check(parser, TK_VAR) || xr_parser_check(parser, TK_CONST) ||
           xr_parser_check(parser, TK_COMPTIME) || xr_parser_check(parser, TK_TYPE_ALIAS) ||
           xr_parser_check(parser, TK_IMPORT) || xr_parser_check(parser, TK_EXPORT) ||
           xr_parser_check_name(parser, "asm") || xr_parser_check_name(parser, "extern") ||
           xr_parser_check_move_type(parser) || (!parser->scope_depth && xr_parser_check_modified_fn(parser));
}

/* Takes the `move` of a type whose values cannot be copied. False is an error. */
static bool take_move_type(Parser *parser, bool *moves) {
    *moves = xr_parser_check_move_type(parser);
    if (!*moves) return xr_parser_healthy(parser);
    xr_parser_advance(parser);
    if (!xr_parser_healthy(parser)) return false;
    if (xr_parser_check(parser, TK_STRUCT) || xr_parser_check(parser, TK_PACKED) || xr_parser_check(parser, TK_ENUM)) return true;
    xr_parser_error_at_current(parser, "only a struct or an enum can be declared 'move'; "
        "a class is never copied, only the reference to its object");
    return false;
}

static bool current_starts_removed_binding_declaration(Parser *parser, const char *spelling) {
    if (!xr_parser_healthy(parser)) return false;
    Scanner scanner;
    Token next;
    if (!xr_parser_check_name(parser, spelling))
        return false;
    if (xr_compile_state_copy(parser->state, &scanner, &parser->scanner, sizeof(scanner)) != XR_COMPILE_RESOURCE_OK) return false;
    do {
        next = xr_scanner_scan(&scanner);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    return next.type == TK_NAME;
}

static bool current_starts_unsafe_extern(Parser *parser) {
    if (!xr_parser_check(parser, TK_UNSAFE)) return false;
    XrParserStreamState saved = xr_parser_stream_save(parser);
    xr_parser_advance(parser);
    bool found = xr_parser_healthy(parser) && xr_parser_check_name(parser, "extern");
    xr_parser_stream_restore(parser, &saved);
    return found;
}

/* ========== Function Parsing ========== */

static bool parse_function_prefix(Parser *parser, XrFunctionModifiers *modifiers) {
    /* A local function can ask for a thread. No caller outside sees whether it is unsafe. */
    if ((!parser->scope_depth || !xr_parser_check(parser, TK_UNSAFE)) && xr_parser_check_modified_fn(parser))
        return xr_parser_take_modified_fn(parser, modifiers, false);
    return xr_parser_match(parser, TK_FN);
}

// Extract the content of the just-consumed string-literal token (quotes
// stripped) into an arena-allocated, NUL-terminated string. Used for
// string arguments carried by internal attributes synthesized from extern blocks.
static const char *xr_attr_string_arg(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XrParsedQuoted payload = {0};
    const char *error = NULL;
    bool decode_escapes = parser->previous.escape_mode == XR_LITERAL_ESCAPED;
    if (xr_parser_decode_quoted(parser, &parser->previous, decode_escapes, &payload, &error) != XR_QUOTED_OK) {
        do {
            xr_parser_error_at_previous(parser, error ? error : "invalid attribute string literal");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }
    if (xr_parser_find_byte(parser, payload.bytes, '\0', payload.length) != NULL ||
        !xr_parser_utf8_validate(parser, (const char *) payload.bytes, payload.length)) {

        do {
            xr_parser_error_at_previous(parser,
                                    "attribute string must be valid UTF-8 without NUL bytes");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }
    char *s = (char *) ast_alloc(parser->compiler_session, payload.length + 1);
    if (!xr_parser_healthy(parser)) return NULL;
    do { if (!ast_copy(parser->compiler_session, s, payload.bytes, payload.length)) return NULL; } while (0);
    do { s[payload.length] = '\0'; } while (0);

    return s;
}

static bool xr_is_global_asm_start(Parser *parser) {
    if (!xr_parser_healthy(parser)) return false;
    if (!xr_parser_check_name(parser, "asm"))
        return false;
    Scanner saved;
    if (xr_compile_state_copy(parser->state, &saved, &parser->scanner, sizeof(saved)) != XR_COMPILE_RESOURCE_OK) return false;
    Token next = xr_scanner_scan(&saved);
    if (!xr_parser_healthy(parser)) return false;
    return next.type == TK_LBRACE;
}

typedef struct XrParsedGlobalAsmFragment {
    char *text;
    size_t len;
} XrParsedGlobalAsmFragment;

static XrParsedGlobalAsmFragment xr_decode_previous_string_literal(Parser *parser) {
    if (!xr_parser_healthy(parser)) return (XrParsedGlobalAsmFragment){0};
    XrParsedQuoted payload = {0};
    const char *error = NULL;
    bool decode_escapes = parser->previous.escape_mode == XR_LITERAL_ESCAPED;
    if (xr_parser_decode_quoted(parser, &parser->previous, decode_escapes, &payload, &error) != XR_QUOTED_OK) {
        do {
            xr_parser_error_at_previous(parser, error ? error : "invalid global asm literal");
            if (!xr_parser_healthy(parser)) return (XrParsedGlobalAsmFragment){0};
        } while (0);
        return (XrParsedGlobalAsmFragment) {0};
    }
    char *text = (char *) ast_alloc(parser->compiler_session, payload.length + 1);
    if (!xr_parser_healthy(parser)) return (XrParsedGlobalAsmFragment){0};
    do { if (!ast_copy(parser->compiler_session, text, payload.bytes, payload.length)) return (XrParsedGlobalAsmFragment){0}; } while (0);
    do { text[payload.length] = '\0'; } while (0);
    size_t len = payload.length;

    return (XrParsedGlobalAsmFragment) {.text = text, .len = len};
}

static AstNode *xr_parse_global_asm_declaration(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    int line = parser->previous.line;
    int column = parser->previous.column;
    if (parser->scope_depth > 0) {
        do {
            xr_parser_error(parser, "global asm must appear at module top level");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    do {
        xr_parser_consume(parser, TK_LBRACE, "expected '{' after asm");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    XrParsedGlobalAsmFragment *fragments = NULL;
    int fragment_count = 0;
    int fragment_capacity = 0;
    while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RBRACE) && !xr_parser_check(parser, TK_EOF)) {
        if (!xr_parser_check(parser, TK_LITERAL_STRING)) {
            do {
                xr_parser_error_at_current(parser, "global asm expects string literal fragments");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        XrParsedGlobalAsmFragment fragment = xr_decode_previous_string_literal(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!fragment.text)
            return NULL;
        do {
            XR_PARSE_PUSH(parser, fragments, fragment_count, fragment_capacity, fragment);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    if (fragment_count == 0) {
        do {
            xr_parser_error(parser, "global asm block requires at least one string literal");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    do {
        xr_parser_consume(parser, TK_RBRACE, "expected '}' after global asm block");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    Token close = parser->previous;

    size_t total = 0;
    for (int i = 0; xr_parser_healthy(parser) && (i < fragment_count); i++) {

        if (fragments[i].len >= SIZE_MAX - total) {
            xr_compile_state_fail(parser->state, XR_COMPILE_RESOURCE_OVERFLOW);
            return NULL;
        }
        total += fragments[i].len;
        if (i + 1 < fragment_count &&
            (fragments[i].len == 0 || xr_parser_read_byte(parser, fragments[i].text + fragments[i].len - 1) != '\n')) {
            if (!xr_parser_healthy(parser)) return NULL;
            if (total == SIZE_MAX - 1) {
                xr_compile_state_fail(parser->state, XR_COMPILE_RESOURCE_OVERFLOW);
                return NULL;
            }
            total++;
        }
    }

    char *text = (char *) ast_alloc(parser->compiler_session, total + 1);
    if (!xr_parser_healthy(parser)) return NULL;
    size_t pos = 0;
    for (int i = 0; xr_parser_healthy(parser) && (i < fragment_count); i++) {
        if (fragments[i].len > 0) {
            do { if (!ast_copy(parser->compiler_session, text + pos, fragments[i].text, fragments[i].len)) return NULL; } while (0);
            pos += fragments[i].len;
        }
        if (i + 1 < fragment_count &&
            (fragments[i].len == 0 || xr_parser_read_byte(parser, fragments[i].text + fragments[i].len - 1) != '\n')) {

            text[pos++] = '\n';
        }
    }
    do { text[pos] = '\0'; } while (0);

    AstNode *node = xr_ast_global_asm(parser->compiler_session, text, line);
    if (!xr_parser_healthy(parser)) return NULL;
    node->as.global_asm.fragment_count = fragment_count;
    node->column = column;
    node->end_line = close.line;
    node->end_column = close.column + 1;
    return node;
}

static bool xr_derive_target_bit(Parser *parser, Token token, uint32_t *bit_out) {
    if (token.length == 7 && xr_parser_compare_bytes(parser, token.start, "Inspect", 7) == 0) {
        *bit_out = XR_DERIVE_INSPECT;
        return true;
    }
    if (token.length == 4 && xr_parser_compare_bytes(parser, token.start, "JSON", 4) == 0) {
        *bit_out = XR_DERIVE_JSON;
        return true;
    }
    if (token.length == 2 && xr_parser_compare_bytes(parser, token.start, "Eq", 2) == 0) {
        *bit_out = XR_DERIVE_EQ;
        return true;
    }
    if (token.length == 3 && xr_parser_compare_bytes(parser, token.start, "Ord", 3) == 0) {
        *bit_out = XR_DERIVE_ORD;
        return true;
    }
    if (token.length == 4 && xr_parser_compare_bytes(parser, token.start, "Hash", 4) == 0) {
        *bit_out = XR_DERIVE_HASH;
        return true;
    }
    if (token.length == 5 && xr_parser_compare_bytes(parser, token.start, "Clone", 5) == 0) {
        *bit_out = XR_DERIVE_CLONE;
        return true;
    }
    return false;
}

/* Decode a complete diagnostic token. Zero denotes an ordinary test in Checked. */
static uint32_t test_panic_code(Parser *parser) {
    xr_parser_consume(parser, TK_COLON, "expected ':' after panics");
    if (!xr_parser_healthy(parser)) return 0;
    xr_parser_consume(parser, TK_LITERAL_STRING, "expected diagnostic code string after panics");
    if (!xr_parser_healthy(parser)) return 0;
    const char *text = xr_attr_string_arg(parser);
    if (!text || !xr_parser_healthy(parser)) return 0;
    uint32_t code = 0;
    if (xr_parser_string_length(parser, text) == 5 && xr_parser_read_byte(parser, text) == 'E') {
        for (unsigned i = 1; i < 5; ++i) {
            char digit = xr_parser_read_byte(parser, text + i);
            if (digit < '0' || digit > '9') {
                code = 0;
                break;
            }
            code = 10 * code + (uint32_t)(digit - '0');
        }
    }
    if (!code && xr_parser_healthy(parser))
        xr_parser_error_at_previous(parser, "expected nonzero diagnostic code in the form E0430");
    return code;
}

/* The arguments of @native("c_symbol", option...). */
static bool native_attribute_arguments(Parser *parser, XrAttribute *attr) {
    xr_parser_consume(parser, TK_LPAREN, "expected '(' after @native");
    if (!xr_parser_healthy(parser)) return false;
    xr_parser_consume(parser, TK_LITERAL_STRING, "@native requires the name of its C function");
    if (!xr_parser_healthy(parser)) return false;
    attr->str_arg = xr_attr_string_arg(parser);
    while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA)) {
        uint32_t flag = xr_parser_check_name(parser, "ctfe") ? XR_NATIVE_ENTRY_CTFE :
            xr_parser_check_name(parser, "counts_values") ? XR_NATIVE_ENTRY_COUNTS_VALUES :
            xr_parser_check_name(parser, "suspends") ? XR_NATIVE_ENTRY_SUSPENDS :
            xr_parser_check_name(parser, "target") ? XR_NATIVE_ENTRY_TARGET :
            xr_parser_check_name(parser, "main") ? XR_NATIVE_ENTRY_MAIN :
            xr_parser_check_name(parser, "unimplemented") ? XR_NATIVE_ENTRY_UNIMPLEMENTED :
            xr_parser_check_name(parser, "builtin") ? XR_NATIVE_ENTRY_BUILTIN :
            xr_parser_check_name(parser, "never_allocates") ? XR_NATIVE_ENTRY_NEVER_ALLOCATES : 0;
        if (!flag || (attr->flags & flag))
            xr_parser_error_at_current(parser,
                "@native options are ctfe, counts_values, suspends, target, main, unimplemented, builtin and "
                "never_allocates, each at most once");
        else {
            xr_word_order_add(&attr->order, flag);
            xr_parser_advance(parser);
        }
        attr->flags |= flag;
    }
    if (xr_parser_healthy(parser)) xr_parser_consume(parser, TK_RPAREN, "expected ')' to close @native");
    return xr_parser_healthy(parser);
}

/* The guarantees of @strict(guarantee...). */
static bool strict_attribute_arguments(Parser *parser, XrAttribute *attr) {
    xr_parser_consume(parser, TK_LPAREN, "expected '(' after @strict");
    do {
        const uint32_t flag = xr_parser_check_name(parser, "suspend") ? XR_STRICT_SUSPEND :
            xr_parser_check_name(parser, "alloc") ? XR_STRICT_ALLOC : 0;
        if (!xr_parser_healthy(parser)) return false;
        if (!flag || (attr->flags & flag)) {
            xr_parser_error_at_current(parser, "@strict takes the guarantees suspend and alloc, each at most once");
            return false;
        }
        attr->flags |= flag;
        xr_word_order_add(&attr->order, flag);
        xr_parser_advance(parser);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));
    if (xr_parser_healthy(parser)) xr_parser_consume(parser, TK_RPAREN, "expected ')' to close @strict");
    return xr_parser_healthy(parser);
}

/* The arguments of @by_type or @by_type(function, type...). */
static bool by_type_attribute_arguments(Parser *parser, XrAttribute *attr) {
    if (!xr_parser_match(parser, TK_LPAREN)) return xr_parser_healthy(parser);
    xr_parser_consume(parser, TK_NAME, "@by_type names the function that it implements");
    if (!xr_parser_healthy(parser)) return false;
    attr->str_arg = xr_parser_token_string(parser, &parser->previous);
    while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA)) {
        XrTypeRef *type = xr_parse_type_annotation(parser);
        if (!type || !xr_parser_healthy(parser)) return false;
        XR_PARSE_PUSH(parser, attr->types, attr->type_count, attr->type_capacity, type);
    }
    if (xr_parser_healthy(parser)) xr_parser_consume(parser, TK_RPAREN, "expected ')' to close @by_type");
    return xr_parser_healthy(parser);
}

static const char *attribute_spelling(AttributeKind kind) {
    const XrPublicAttributeInfo *info = xr_public_attribute_by_kind(kind);
    return info ? info->spelling : kind == ATTR_NATIVE ? "native" : kind == ATTR_BY_TYPE ? "by_type" : "unknown";
}

// Parse a single declaration attribute.
XrAttribute *xr_parse_single_attribute(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_single_attribute: NULL parser");
    do {
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);  // Consume @

    do {
        xr_parser_consume(parser, TK_NAME, "expected attribute name");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    Token name_token = parser->previous;

    XrAttribute *attr = (XrAttribute *) ast_alloc(parser->compiler_session, sizeof(XrAttribute));
    if (!xr_parser_healthy(parser)) return NULL;
    attr->kind = ATTR_NONE;
    attr->timeout = 0;
    attr->panic_code = 0;
    attr->str_arg = NULL;
    attr->flags = 0;
    attr->types = NULL;
    attr->type_count = attr->type_capacity = 0;
    if (name_token.length == 7 && xr_parser_compare_bytes(parser, name_token.start, "by_type", 7) == 0) {
        attr->kind = ATTR_BY_TYPE;
        return by_type_attribute_arguments(parser, attr) ? attr : NULL;
    }
    if (name_token.length == 6 && xr_parser_compare_bytes(parser, name_token.start, "native", 6) == 0) {
        attr->kind = ATTR_NATIVE;
        return native_attribute_arguments(parser, attr) ? attr : NULL;
    }
    if (name_token.length == 5 && xr_parser_compare_bytes(parser, name_token.start, "entry", 5) == 0) {
        xr_parser_error(parser, "write '@entry(main)' once, before the first import or declaration of the file");
        return NULL;
    }
    const XrPublicAttributeInfo *info =
        xr_public_attribute_by_name(name_token.start, (size_t) name_token.length);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!info) {
        do {
            xr_parser_error(parser, "unknown attribute name");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }
    attr->kind = info->kind;

    if (attr->kind == ATTR_TEST) {
        // A test has at most one option.
        if (xr_parser_match(parser, TK_LPAREN)) {
            if (xr_parser_check(parser, TK_NAME)) {
                Token param = parser->current;
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);

                if (param.length == 4 && xr_parser_compare_bytes(parser, param.start, "skip", 4) == 0) {
                    attr->kind = ATTR_TEST_SKIP;
                } else if (param.length == 6 && xr_parser_compare_bytes(parser, param.start, "panics", 6) == 0) {
                    attr->kind = ATTR_TEST_PANICS;
                    attr->panic_code = test_panic_code(parser);
                    if (!attr->panic_code || !xr_parser_healthy(parser)) return NULL;
                } else if (param.length == 7 && xr_parser_compare_bytes(parser, param.start, "timeout", 7) == 0) {
                    attr->kind = ATTR_TEST_TIMEOUT;
                    do {
                        xr_parser_consume(parser, TK_COLON, "expected ':' after timeout");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    do {
                        xr_parser_consume(parser, TK_LITERAL_INT, "expected timeout seconds");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    Token timeout_token = parser->previous;
                    ParsedIntLiteral timeout = xr_parser_integer_literal(parser, timeout_token.start, timeout_token.length);
                    if (!xr_parser_healthy(parser)) return NULL;
                    if (timeout.overflows_u64 || timeout.bits > INT_MAX) {
                        xr_parser_error(parser, "timeout value is too large");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } else attr->timeout = (int) timeout.bits;
                } else {
                    xr_parser_error(parser, "unknown test attribute parameter");
                    return NULL;
                }
            } else {
                xr_parser_error(parser, "expected skip, timeout or panics in test attribute");
                return NULL;
            }
            do {
                xr_parser_consume(parser, TK_RPAREN, "expected ')' to close attribute params");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
    } else if (attr->kind == ATTR_STRICT) {
        if (!strict_attribute_arguments(parser, attr)) return NULL;
    } else if (attr->kind == ATTR_DEPRECATED) {
        // Optional message: @deprecated("use X instead")
        if (xr_parser_match(parser, TK_LPAREN)) {
            if (xr_parser_check(parser, TK_LITERAL_STRING)) {
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                do {
                    attr->str_arg = xr_attr_string_arg(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            } else {
                do {
                    xr_parser_error(parser, "@deprecated requires a message string when parenthesized");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            }
            do {
                xr_parser_consume(parser, TK_RPAREN, "expected ')' to close @deprecated");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
    } else if (attr->kind == ATTR_DERIVE) {
        do {
            xr_parser_consume(parser, TK_LPAREN, "expected '(' after @derive");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        if (xr_parser_check(parser, TK_RPAREN)) {
            do {
                xr_parser_error(
                parser, "@derive requires at least one target: Inspect, JSON, Eq, Ord, Hash, or Clone");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        } else {
            uint32_t seen_flags = 0;
            do {
                do {
                    xr_parser_consume(parser, TK_NAME, "expected derive target name");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                Token target = parser->previous;
                uint32_t bit = 0;
                char name_buf[64];
                int n = target.length < (int) sizeof(name_buf) - 1 ? target.length
                                                                   : (int) sizeof(name_buf) - 1;
                if (!xr_parser_healthy(parser)) return NULL;
                do { if (!ast_copy(parser->compiler_session, name_buf, target.start, (size_t) n)) return NULL; } while (0);
                do { name_buf[n] = '\0'; } while (0);
                if (!xr_derive_target_bit(parser, target, &bit)) {
                    char msg[160];
                    xr_parser_format(parser, msg, sizeof(msg),
                             "unknown derive target '%s'; expected Inspect, JSON, "
                             "Eq, Ord, Hash, or Clone",
                             name_buf);
                    do {
                        xr_parser_error_at(parser, &target, msg);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                } else if ((seen_flags & bit) != 0) {
                    char msg[160];
                    xr_parser_format(parser, msg, sizeof(msg), "duplicate derive target '%s'", name_buf);
                    do {
                        xr_parser_error_at(parser, &target, msg);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                } else {
                    seen_flags |= bit;
                    attr->flags |= bit;
                    xr_word_order_add(&attr->order, bit);
                }
            } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA) && !xr_parser_check(parser, TK_RPAREN));
        }
        do {
            xr_parser_consume(parser, TK_RPAREN, "expected ')' to close @derive");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    return attr;
}

static uint32_t attrs_derive_flags(Parser *parser, XrAttribute **attrs, int count) {
    uint32_t flags = 0;
    for (int i = 0; xr_parser_healthy(parser) && i < count; i++) {
        if (attrs[i] && attrs[i]->kind == ATTR_DERIVE)
            flags |= attrs[i]->flags;
    }
    return flags;
}

typedef enum XrAttributeTarget {
    XR_ATTR_TARGET_FUNCTION,
    XR_ATTR_TARGET_CLASS,
    XR_ATTR_TARGET_STRUCT,
    XR_ATTR_TARGET_ENUM,
    XR_ATTR_TARGET_UNION,
} XrAttributeTarget;

static bool validate_attribute_target(Parser *parser, XrAttribute **attrs, int count,
                                      XrAttributeTarget target) {
    if (!xr_parser_healthy(parser)) return false;
    for (int i = 0; xr_parser_healthy(parser) && (i < count); i++) {
        XrAttribute *attr = attrs[i];
        if (!attr)
            continue;
        bool allowed = attr->kind == ATTR_DEPRECATED;
        if (attr->kind == ATTR_DERIVE)
            allowed = target == XR_ATTR_TARGET_CLASS || target == XR_ATTR_TARGET_STRUCT ||
                      target == XR_ATTR_TARGET_ENUM;
        else if (attr->kind != ATTR_DEPRECATED)
            allowed = target == XR_ATTR_TARGET_FUNCTION;
        if (allowed)
            continue;
        const XrPublicAttributeInfo *info = xr_public_attribute_by_kind(attr->kind);
        if (!xr_parser_healthy(parser)) return false;
        char message[160];
        xr_parser_format(parser, message, sizeof(message), "@%s cannot annotate this declaration; targets: %s",
                 attribute_spelling(attr->kind), info ? info->targets : "function");
        do {
            xr_parser_error(parser, message);
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
        return false;
    }
    return true;
}

static void validate_decl_derive_contract(Parser *parser, uint32_t derive_flags) {
    if (!xr_parser_healthy(parser)) return;
    if ((derive_flags & XR_DERIVE_HASH) != 0 && (derive_flags & XR_DERIVE_EQ) == 0)
        do {
            xr_parser_error_at_previous(parser, "@derive(Hash) requires Eq in the same @derive(...)");
            if (!xr_parser_healthy(parser)) return;
        } while (0);
}

static AstNode *mark_direct_visibility(AstNode *declaration, bool is_exported) {
    if (declaration)
        declaration->is_exported = is_exported;
    return declaration;
}

/* Kept as a parser-internal ABI name for the OOP parser. It now rejects any
 * repeated public attribute; removed assertion attributes never reach AST. */
bool xr_parser_reject_duplicate_assertion_attrs(Parser *parser, XrAttribute **attrs, int count) {
    if (!xr_parser_healthy(parser)) return false;
    bool has_inline = false;
    bool has_noinline = false;
    for (int i = 0; xr_parser_healthy(parser) && (i < count); i++) {
        if (!attrs[i])
            continue;
        has_inline = has_inline || attrs[i]->kind == ATTR_INLINE;
        has_noinline = has_noinline || attrs[i]->kind == ATTR_NOINLINE;
        for (int j = 0; xr_parser_healthy(parser) && (j < i); j++) {
            if (attrs[j] && attrs[j]->kind == attrs[i]->kind) {
                /* One library body can implement two distinct selectors.
                 * Public attributes and duplicate selectors stay unique. */
                if (attrs[i]->kind == ATTR_BY_TYPE && attrs[i]->str_arg && attrs[j]->str_arg &&
                    xr_parser_compare_string(parser, attrs[i]->str_arg, attrs[j]->str_arg) != 0)
                    continue;
                char msg[96];
                xr_parser_format(parser, msg, sizeof(msg), "duplicate @%s attribute",
                         attribute_spelling(attrs[i]->kind));
                do {
                    xr_parser_error(parser, msg);
                    if (!xr_parser_healthy(parser)) return false;
                } while (0);
                return false;
            }
        }
    }
    if (has_inline && has_noinline) {
        do {
            xr_parser_error(parser, "@inline and @noinline cannot annotate the same declaration");
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
        return false;
    }
    return true;
}

/* Declaration-site validation for the final public registry. */
bool xr_parser_reject_invalid_assertion_attrs(Parser *parser, XrAttribute **attrs, int count,
                                              bool target_is_fn) {
    if (!xr_parser_healthy(parser)) return false;
    for (int i = 0; xr_parser_healthy(parser) && (i < count); i++) {
        if (!attrs[i])
            continue;
        if (!target_is_fn || attrs[i]->kind == ATTR_DERIVE) {
            char msg[96];
            xr_parser_format(parser, msg, sizeof(msg), "@%s cannot annotate this declaration",
                     attribute_spelling(attrs[i]->kind));
            do {
                xr_parser_error(parser, msg);
                if (!xr_parser_healthy(parser)) return false;
            } while (0);
            return false;
        }
    }
    return xr_parser_reject_duplicate_assertion_attrs(parser, attrs, count);
}

/* Member-position validation shared by class/struct methods and fields. */
bool xr_parser_validate_member_attr(Parser *parser, XrAttribute *attr) {
    if (!xr_parser_healthy(parser)) return false;
    if (!attr)
        return true;
    if (attr->kind != ATTR_DERIVE && attr->kind != ATTR_NATIVE && attr->kind != ATTR_BY_TYPE)
        return true;
    do {
        xr_parser_error(parser, attr->kind == ATTR_DERIVE ? "@derive cannot annotate a method" :
            attr->kind == ATTR_NATIVE ? "@native cannot annotate a method" : "@by_type cannot annotate a method");
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    return false;
}

/* Enum methods accept the same function metadata as class methods. */
bool xr_parser_validate_enum_method_attr(Parser *parser, XrAttribute *attr) {
    if (!xr_parser_healthy(parser)) return false;
    return xr_parser_validate_member_attr(parser, attr);
}

/* Only a class header gives these names special meaning. Calls, assignments
 * and declarations with either name remain ordinary uses. */
XR_FUNC bool xr_parser_check_class_modifier(Parser *parser) {
    if (!xr_parser_check_name(parser, "open") && !xr_parser_check_name(parser, "final")) return false;
    Scanner lookahead;
    if (xr_compile_state_copy(parser->state, &lookahead, &parser->scanner,
                               sizeof(lookahead)) != XR_COMPILE_RESOURCE_OK) return false;
    lookahead.collect_trivia = false;
    Token next = xr_scanner_scan(&lookahead);
    return xr_parser_healthy(parser) && (next.type == TK_CLASS || next.type == TK_EXPORT);
}

static AstNode *parse_class_header(Parser *parser, bool exported) {
    bool is_open = false;
    if (!xr_parser_check(parser, TK_CLASS)) {
        Token modifier = parser->current;
        is_open = xr_parser_check_name(parser, "open");
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        const char *message = !is_open ?
            "remove 'final'. Classes already restrict inheritance to their declaring file by default" :
            xr_parser_check(parser, TK_EXPORT) ? "write 'export open class' in that order" :
            !exported ? "classes can already be extended in this file. Use 'export open class' "
                        "to allow inheritance in other files" : NULL;
        if (message) {
            xr_parser_error_coded_note(parser, &modifier, XR_ERR_SYN_CLASS_MODIFIER, message, NULL);
            if (!xr_parser_healthy(parser)) return NULL;
            xr_parser_skip_invalid_construct(parser, modifier.line, current_can_start_top_level_after_recovery, false);
            return NULL;
        }
    }
    xr_parser_advance(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    AstNode *cls = xr_parse_class_declaration(parser);
    if (cls) cls->as.class_decl.is_open = is_open;
    return cls;
}

// Parse a declaration carrying one of the seven public attribute spellings.
static AstNode *xr_parse_attributed_declaration(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XrAttribute **attributes = NULL;
    int attr_count = 0;
    int attr_capacity = 0;

    while (xr_parser_healthy(parser) && xr_parser_check(parser, TK_AT)) {
        XrAttribute *attr = xr_parse_single_attribute(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!attr)
            return NULL;
        do {
            XR_PARSE_PUSH(parser, attributes, attr_count, attr_capacity, attr);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    bool is_exported = xr_parser_match(parser, TK_EXPORT);
    if (!xr_parser_healthy(parser)) return NULL;
    if (is_exported && parser->scope_depth > 0) {
        do {
            xr_parser_error(parser, "'export' must appear at module top level");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    uint32_t derive_flags = attrs_derive_flags(parser, attributes, attr_count);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!xr_parser_reject_duplicate_assertion_attrs(parser, attributes, attr_count))
        return NULL;

    // Type metadata: @derive and @deprecated.
    if (xr_parser_check(parser, TK_CLASS) || xr_parser_check_class_modifier(parser)) {
        if (!validate_attribute_target(parser, attributes, attr_count, XR_ATTR_TARGET_CLASS))
            return NULL;
        AstNode *cls = parse_class_header(parser, is_exported);
        if (!xr_parser_healthy(parser) || !cls) return NULL;
        cls->as.class_decl.attributes = attributes;
        cls->as.class_decl.attr_count = attr_count;
        validate_decl_derive_contract(parser, derive_flags);
        return mark_direct_visibility(cls, is_exported);
    }

    // Struct metadata: @derive and @deprecated.
    bool moves = false;
    if (!take_move_type(parser, &moves)) return NULL;
    bool is_packed_struct = false;
    if (xr_parser_match(parser, TK_PACKED)) {
        is_packed_struct = true;
        do {
            xr_parser_consume(parser, TK_STRUCT, "expected 'struct' after 'packed'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }
    if (is_packed_struct || xr_parser_match(parser, TK_STRUCT)) {
        if (!validate_attribute_target(parser, attributes, attr_count, XR_ATTR_TARGET_STRUCT))
            return NULL;
        AstNode *st = xr_parse_struct_declaration(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!st)
            return NULL;
        st->as.struct_decl.is_packed = is_packed_struct;
        st->as.struct_decl.is_move_only = moves;
        st->as.class_decl.attributes = attributes;
        st->as.class_decl.attr_count = attr_count;
        validate_decl_derive_contract(parser, derive_flags);
        return mark_direct_visibility(st, is_exported);
    }

    if (xr_parser_match(parser, TK_UNION)) {
        if (!validate_attribute_target(parser, attributes, attr_count, XR_ATTR_TARGET_UNION))
            return NULL;
        if (derive_flags != 0) {
            do {
                xr_parser_error(parser, "@derive can only annotate class, struct, or enum");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        AstNode *un = xr_parse_union_declaration(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!un)
            return NULL;
        un->as.union_decl.attributes = attributes;
        un->as.union_decl.attr_count = attr_count;
        return mark_direct_visibility(un, is_exported);
    }

    if (xr_parser_match(parser, TK_ENUM)) {
        if (!validate_attribute_target(parser, attributes, attr_count, XR_ATTR_TARGET_ENUM))
            return NULL;
        AstNode *en = xr_parse_enum_declaration(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!en)
            return NULL;
        en->as.enum_decl.attributes = attributes;
        en->as.enum_decl.attr_count = attr_count;
        en->as.enum_decl.is_move_only = moves;
        validate_decl_derive_contract(parser, derive_flags);
        return mark_direct_visibility(en, is_exported);
    }

    // Function/test metadata.
    XrFunctionModifiers modifiers = {0};
    if (parse_function_prefix(parser, &modifiers)) {
        if (!validate_attribute_target(parser, attributes, attr_count, XR_ATTR_TARGET_FUNCTION))
            return NULL;
        if (derive_flags != 0) {
            do {
                xr_parser_error(parser, "@derive can only annotate class, struct, or enum");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        const XrAttribute *native = NULL;
        for (int i = 0; i < attr_count; i++)
            if (attributes[i]->kind == ATTR_NATIVE) native = attributes[i];
        parser->parsing_extern_fn = native != NULL;
        AstNode *func = xr_parse_function_declaration(parser);
        parser->parsing_extern_fn = false;
        if (!xr_parser_healthy(parser)) return NULL;
        if (!func)
            return NULL;
        if (native && xr_parser_check(parser, TK_LBRACE) && parser->current.line == parser->previous.line) {
            xr_parser_error_at_current(parser, "a @native function has no body");
            return NULL;
        }
        func->as.function_decl.is_extern = native != NULL;
        func->as.function_decl.native = native;
        func->as.function_decl.attributes = attributes;
        func->as.function_decl.attr_count = attr_count;
        func->as.function_decl.modifiers = xr_parser_keep_modifiers(parser, &modifiers);
        return mark_direct_visibility(func, is_exported);
    }

    do {
        xr_parser_error_at_current(
        parser,
        "attributes can only annotate declaration items; use 'fn name(...)' for function item "
        "attributes");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    return NULL;
}

static bool take_extern_qualifiers(Parser *parser, bool prefix, uint32_t *flags, XrWordOrder *order) {
    while (xr_parser_healthy(parser)) {
        uint32_t bit = 0;
        if (prefix) {
            if (xr_parser_check_name(parser, "safe")) bit = XR_EXTERN_SAFE;
            else if (xr_parser_check_name(parser, "main")) bit = XR_EXTERN_MAIN;
            else if (xr_parser_check_name(parser, "pinned")) bit = XR_EXTERN_PINNED;
        } else if (parser->current.line == parser->previous.line && parser->previous.type != TK_SEMICOLON) {
            if (xr_parser_check_name(parser, "blocks")) bit = XR_EXTERN_BLOCKS;
            else if (xr_parser_check_name(parser, "reenters")) bit = XR_EXTERN_REENTERS;
        }
        if (!bit) return true;
        if (*flags & bit) {
            xr_parser_error_at_current(parser, "a foreign function qualifier may be written only once");
            return false;
        }
        /* The main thread is one pinned thread, so main already says pinned. */
        if ((bit | *flags) & XR_EXTERN_MAIN && (bit | *flags) & XR_EXTERN_PINNED) {
            xr_parser_error_at_current(parser, "a foreign function is main or pinned, not both");
            return false;
        }
        *flags |= bit;
        xr_word_order_add(order, bit);
        xr_parser_advance(parser);
    }
    return false;
}

/* Function contracts are syntax. The package supplies build and symbol identity. */
static AstNode *xr_parse_extern_block_declaration(Parser *parser, bool unsafe_block) {
    if (!xr_parser_healthy(parser)) return NULL;
    int line = parser->previous.line;
    if (parser->scope_depth > 0) {
        do {
            xr_parser_error(parser, "extern blocks must appear at module top level");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    do {
        xr_parser_consume(parser, TK_LITERAL_STRING,
                      "expected ABI string after extern, e.g. extern \"C\"");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    const char *abi = xr_attr_string_arg(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!abi || xr_parser_compare_string(parser, abi, "C") != 0)
        do {
            xr_parser_error(parser, "only extern \"C\" is supported");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

    if (xr_parser_check_name(parser, "dylib") || xr_parser_check_name(parser, "link")) {
        do {
            xr_parser_error_at_current(
            parser,
            "extern dylib/link clauses were removed; declare the library and symbol mapping in "
            "the native package manifest");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    do {
        xr_parser_consume(parser, TK_LBRACE, "expected '{' to open extern block");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    AstNode *group = xr_ast_program(parser->compiler_session);
    if (!xr_parser_healthy(parser)) return NULL;

    while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RBRACE) && !xr_parser_check(parser, TK_EOF)) {
        bool saved_extern_context = parser->parsing_extern_fn;
        parser->parsing_extern_fn = true;

        AstNode *decl = NULL;
        bool is_exported = xr_parser_match(parser, TK_EXPORT);
        if (!xr_parser_healthy(parser)) return NULL;
        uint32_t flags = unsafe_block ? XR_EXTERN_UNSAFE_BLOCK : 0;
        XrWordOrder order = 0;
        if (unsafe_block && !take_extern_qualifiers(parser, true, &flags, &order)) return NULL;
        if (is_exported && xr_parser_check(parser, TK_AT)) {
            do {
                xr_parser_error_at_current(parser,
                                       "attributes must appear before 'export' in a declaration");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (xr_parser_check(parser, TK_AT)) {
            do {
                xr_parser_error_at_current(
                parser,
                "foreign declarations use signature qualifiers instead of attributes");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        } else if (xr_parser_match(parser, TK_FN)) {
            do {
                decl = xr_parse_function_declaration(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        } else {
            do {
                xr_parser_error_at_current(
                parser, "extern blocks contain only bodyless fn declarations; use ordinary Xray "
                        "aggregates plus native manifest layout assertions");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
        parser->parsing_extern_fn = saved_extern_context;

        if (!decl)
            return NULL;
        if (is_exported)
            decl->is_exported = true;
        if (decl->type == AST_FUNCTION_DECL) {
            if (unsafe_block && !take_extern_qualifiers(parser, false, &flags, &order)) return NULL;
            if (xr_parser_check(parser, TK_LBRACE)) {
                do {
                    xr_parser_error_at_current(
                    parser, "extern function declarations cannot have a function body");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
            decl->as.function_decl.is_extern = true;
            decl->as.function_decl.extern_abi = abi;
            decl->as.function_decl.extern_flags = flags;
            decl->as.function_decl.extern_order = order;
            decl->as.function_decl.shares_extern_block = group->as.program.count > 0;
        } else {
            do {
                xr_parser_error_at_current(parser,
                                       "extern blocks contain only bodyless fn declarations");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        xr_ast_program_add(parser->compiler_session, group, decl);
        do {
            xr_parser_match(parser, TK_SEMICOLON);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    do {
        xr_parser_consume(parser, TK_RBRACE, "expected '}' to close extern block");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    if (group->as.program.count == 0)
        do {
            xr_parser_error(parser, "extern block requires at least one declaration");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    group->line = line;
    group->end_line = parser->previous.line;
    group->end_column = parser->previous.column + 1;
    return group;
}

// Parse function declaration: fn add(a, b) { return a + b }
AstNode *xr_parse_function_declaration(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_function_declaration: NULL parser");

    do {
        xr_parser_consume(parser, TK_NAME, "expected function name");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    Token name_token = parser->previous;
    int line = name_token.line;
    int name_column = name_token.column;

    char *func_name = (char *) ast_alloc(parser->compiler_session, (size_t) name_token.length + 1);
    if (!xr_parser_healthy(parser)) return NULL;
    do { if (!ast_copy(parser->compiler_session, func_name, name_token.start, name_token.length)) return NULL; } while (0);
    do { func_name[name_token.length] = '\0'; } while (0);

    /* Parse generic type params <T: Constraint, U = int>. The helper installs a
     * scope holding them so `T` resolves in the signature and body below. */
    XrTypeScope *saved_scope = parser->type_scope;
    int type_param_count = 0;
    XrGenericParam **type_params = xr_parse_generic_params(parser, &type_param_count);
    if (!xr_parser_healthy(parser)) return NULL;
    XrTypeScope *generic_scope = type_param_count > 0 ? parser->type_scope : NULL;

    do {
        xr_parser_consume(parser, TK_LPAREN, "expected '(' after function name");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    XrParamNode **params = NULL;
    int param_count = 0;
    int param_capacity = 0;
    int required_count = 0;
    bool seen_default = false;

    if (!xr_parser_check(parser, TK_RPAREN)) {
        do {
            if (param_count >= param_capacity) {
                int _old_cap_param_capacity = (int) param_capacity;
                do {
                    param_capacity = xr_parser_grow_capacity(parser, _old_cap_param_capacity);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                XrParamNode **_new_params = (XrParamNode **) ast_alloc_array(
                    parser->compiler_session, sizeof(XrParamNode *), (size_t) param_capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                if (_old_cap_param_capacity > 0 && params)
                    do { if (!ast_copy(parser->compiler_session, _new_params, params,
                           sizeof(XrParamNode *) * (size_t) _old_cap_param_capacity)) return NULL; } while (0);
                params = _new_params;
            }

            XrParamNode *param = xr_parse_parameter_at(parser,
                                                       XR_PARSE_PARAMETER_ALLOW_MODE |
                                                           XR_PARSE_PARAMETER_ALLOW_REST |
                                                           XR_PARSE_PARAMETER_ALLOW_DESTRUCTURE,
                                                       param_count);
            if (!xr_parser_healthy(parser)) return NULL;
            if (!param)
                goto fail;

            if (param->is_rest) {
                params[param_count++] = param;
                if (xr_parser_check(parser, TK_COMMA)) {
                    do {
                        xr_parser_error(parser, "rest parameter must be last");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    goto fail;
                }
                break;
            }

            if (param->pattern) {
                params[param_count++] = param;
                required_count++;
            } else {
                // Parse optional default value
                if (xr_parser_match(parser, TK_ASSIGN)) {
                    do {
                        xr_parse_reject_ref_out_default_param(parser, param);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    do {
                        param->default_value = xr_parse_expression(parser);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    seen_default = true;

                    // Infer type from default value if no explicit type annotation
                    if (param->type == NULL && param->default_value != NULL) {
                        AstNode *dv = param->default_value;
                        switch (dv->type) {
                            case AST_LITERAL_INT:
                                do {
                                    param->type = xr_tref_i64(parser->compiler_session);
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            case AST_LITERAL_FLOAT:
                                do {
                                    param->type = xr_tref_f64(parser->compiler_session);
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            case AST_LITERAL_STRING:
                            case AST_TEMPLATE_STRING:
                                do {
                                    param->type = xr_tref_string(parser->compiler_session);
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            case AST_LITERAL_TRUE:
                            case AST_LITERAL_FALSE:
                                do {
                                    param->type = xr_tref_bool(parser->compiler_session);
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            case AST_ARRAY_LITERAL:
                                do {
                                    param->type = xr_tref_named(parser->compiler_session, "Array");
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            case AST_MAP_LITERAL:
                                do {
                                    param->type = xr_tref_named(parser->compiler_session, "Map");
                                    if (!xr_parser_healthy(parser)) return NULL;
                                } while (0);
                                break;
                            default:
                                break;
                        }
                        param->type_from_default = param->type != NULL;
                    }
                } else if (seen_default) {
                    do {
                        xr_parser_error(parser, "required parameter cannot follow optional parameter");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    params[param_count++] = param;
                    goto fail;
                } else {
                    required_count++;
                }

                params[param_count++] = param;
            }

        } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA) && !xr_parser_check(parser, TK_RPAREN));
    }

    do {
        xr_parser_consume(parser, TK_RPAREN, "expected ')' after parameter list");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    XrThrowsClause throws_clause = {0};
    if (!xr_parse_throws_clause(parser, &throws_clause)) return NULL;

    // Parse optional return type annotation: `fn foo(...) -> T { ... }`.
    // The type arrow `->` is the only legal separator.
    XrTypeRef *return_type = NULL;
    XrBorrowOriginSyntaxState borrow_origin_syntax = XR_BORROW_ORIGIN_OMITTED;
    AstBorrowOriginRef *borrow_origins = NULL;
    int borrow_origin_count = 0;
    if (xr_parser_match_arrow(parser, false)) {
        do {
            return_type = xr_parse_type_annotation(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parse_borrow_origin_set(parser, &borrow_origin_syntax, &borrow_origins,
                                   &borrow_origin_count);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    } else if (xr_parser_check(parser, TK_COLON)) {
        // Legacy syntax `fn foo(): T` is no longer accepted. Emit a clear
        // migration hint and recover by parsing the type so the rest of
        // the function still parses.
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // consume ':'
        do {
            xr_parser_error(parser, "use '->' instead of ':' for function return type, "
                                "e.g. fn foo() -> i64");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        parser->panic_mode = 0;
        do {
            return_type = xr_parse_type_annotation(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    /* `fn f<T>(x: T) -> T where T: Comparable { ... }` — after the signature so
     * long constraint lists do not push the parameters off the line. */
    XrWhereClause where = xr_parse_where_clause(parser, type_params, type_param_count);
    if (!xr_parser_healthy(parser)) return NULL;

    // Parse function body. Functions declared in an extern block are bodyless: the implementation
    // lives in a foreign C library, so the signature stands alone (optionally
    // followed by a `;`). All other functions require a `{ }` block.
    AstNode *body = NULL;
    if (parser->parsing_extern_fn) {
        do {
            xr_parser_match(parser, TK_SEMICOLON);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // optional trailing ';'
    } else {
        do {
            xr_parser_consume(parser, TK_LBRACE, "function body must use braces { }");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        parser->scope_depth++;
        do {
            body = xr_parse_block(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        parser->scope_depth--;
    }

    // If has destructure params, insert destructure code at function body start
    for (int i = 0; xr_parser_healthy(parser) && (body && i < param_count); i++) {
        if (params[i] && params[i]->pattern != NULL) {
            AstNode *param_var = xr_ast_variable(parser->compiler_session, params[i]->name, line);
            if (!xr_parser_healthy(parser)) return NULL;

            // Create destructure decl: var [x, y] = __param0
            AstNode *destructure_decl = xr_ast_destructure_decl(
                parser->compiler_session, params[i]->pattern, param_var, false, line);
            if (!xr_parser_healthy(parser)) return NULL;
            param_var->line = destructure_decl->line = params[i]->line;
            param_var->column = destructure_decl->column = params[i]->column;
            // Don't free pattern here, it's now owned by destructure_decl
            params[i]->written_pattern = params[i]->pattern;
            params[i]->pattern = NULL;

            BlockNode *block = &body->as.block;
            if (block->count >= block->capacity) {
                int _old_cap_block__capacity = (int) block->capacity;
                do {
                    block->capacity = xr_parser_grow_capacity(parser, _old_cap_block__capacity);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                AstNode **_new_block_statements = (AstNode **) ast_alloc_array(
                    parser->compiler_session, sizeof(AstNode *), (size_t) block->capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                if (_old_cap_block__capacity > 0 && block->statements)
                    do { if (!ast_copy(parser->compiler_session, _new_block_statements, block->statements,
                           sizeof(AstNode *) * (size_t) _old_cap_block__capacity)) return NULL; } while (0);
                block->statements = _new_block_statements;
            }

            // Shift existing statements back
            for (int j = block->count; xr_parser_healthy(parser) && (j > 0); j--) {
                block->statements[j] = block->statements[j - 1];
            }

            block->statements[0] = destructure_decl;
            block->count++;
        }
    }

    AstNode *func_decl =
        xr_ast_function_decl(parser->compiler_session, func_name, params, param_count, body, line);
    if (!xr_parser_healthy(parser)) return NULL;
    func_decl->column = name_column;
    if (body) {
        func_decl->end_line = body->end_line;
        func_decl->end_column = body->end_column;
    } else {
        func_decl->end_line = parser->previous.line;
        func_decl->end_column = parser->previous.column;
    }

    func_decl->as.function_decl.return_type = return_type;
    func_decl->as.function_decl.borrow_origin_syntax = borrow_origin_syntax;
    func_decl->as.function_decl.borrow_origins = borrow_origins;
    func_decl->as.function_decl.borrow_origin_count = borrow_origin_count;
    func_decl->as.function_decl.required_count = required_count;
    func_decl->as.function_decl.throws_clause = throws_clause;
    func_decl->as.function_decl.type_params = type_params;
    func_decl->as.function_decl.type_param_count = type_param_count;
    func_decl->as.function_decl.where = where;

    // Restore original type_scope after parsing generic function
    if (type_param_count > 0) {
        parser->type_scope = saved_scope;
        do {
            xr_parser_type_scope_free(parser, generic_scope);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    return func_decl;

fail:
    // Local parser allocations are arena-owned and released at parse end.
    if (type_param_count > 0) {
        parser->type_scope = saved_scope;
        do {
            xr_parser_type_scope_free(parser, generic_scope);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }
    return NULL;
}

// `ref` lends the place written behind it. A name in front of anything else is
// an ordinary name, and so is one that ends its line where a STATEMENT can end.
bool xr_parse_ref_starts(Parser *parser, bool statement) {
    if (!xr_parser_healthy(parser)) return false;
    if (!parser)
        return false;
    if (!xr_parser_check(parser, TK_REF) && !xr_parser_check_name(parser, "ref"))
        return false;

    const int line = parser->current.line;
    XrParserStreamState saved = xr_parser_stream_save(parser);
    if (!xr_parser_healthy(parser)) return false;
    do {
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    bool marker = (xr_parser_check(parser, TK_NAME) || xr_parser_check(parser, TK_THIS)) &&
                  (!statement || parser->current.line == line);
    if (!xr_parser_healthy(parser)) return false;
    do {
        xr_parser_stream_restore(parser, &saved);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    return marker;
}

// Report MESSAGE for a `ref` in front of a value that no name can stand for.
bool xr_parse_ref_rejected(Parser *parser, const char *message) {
    if (!xr_parse_ref_starts(parser, true)) return false;
    xr_parser_error_coded_note(parser, &parser->current, XR_ERR_SYN_INVALID_ASSIGN, message, NULL);
    return true;
}

// Parse `ref place`. The root of the place keeps where `ref` is written.
static AstNode *parse_ref_place(Parser *parser) {
    XrNameSpan marker_span = {parser->current.line, parser->current.column};
    xr_parser_advance(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    AstNode *place = xr_parse_expression(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    AstNode *root = place;
    while (root && (root->type == AST_MEMBER_ACCESS || root->type == AST_INDEX_GET ||
        root->type == AST_FORCE_UNWRAP || root->type == AST_CALL_EXPR))
        root = root->type == AST_MEMBER_ACCESS ? root->as.member_access.object :
            root->type == AST_INDEX_GET ? root->as.index_get.array :
            root->type == AST_CALL_EXPR ? root->as.call_expr.callee : root->as.unary.operand;
    if (root && root->type == AST_VARIABLE)
        root->as.variable.access_marker_span = marker_span;
    else if (root && root->type == AST_THIS_EXPR)
        root->as.this_expr.access_marker_span = marker_span;
    return place;
}

// Parse what `=` gives a new name: a value, or `ref place`, which the name
// then stands for.
AstNode *xr_parse_initializer(Parser *parser, bool *out_borrows) {
    *out_borrows = xr_parse_ref_starts(parser, true);
    if (!xr_parser_healthy(parser)) return NULL;
    return *out_borrows ? parse_ref_place(parser) : xr_parse_expression(parser);
}

// Parse one call argument, optionally a spread `...expr`. The spread
// source must be a tuple value; the analyzer expands its static arity
// into individual positional arguments.
//
// A bare `_` argument is accepted as a wildcard placeholder so that
// ADT pattern parsing (`R.Err(_)`) can later detect it; in normal call
// position the analyzer rejects it.

AstNode *xr_parse_call_argument_with_access(Parser *parser, XrCallArgAccess *out_access) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (out_access)
        *out_access = XR_CALL_ARG_PLAIN;
    int line = parser->current.line, column = parser->current.column;
    if (xr_parse_ref_starts(parser, false)) {
        if (out_access)
            *out_access = XR_CALL_ARG_REF;
        return parse_ref_place(parser);
    }
    if (!xr_parser_healthy(parser)) return NULL;
    if (xr_parser_match(parser, TK_DOT_DOT_DOT)) {
        AstNode *inner = xr_parse_expression(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!inner)
            return NULL;
        return xr_ast_spread_expr(parser->compiler_session, inner, line, column);
    }
    if (xr_parser_match(parser, TK_UNDERSCORE)) {
        return xr_ast_variable(parser->compiler_session, "_", line);
    }
    AstNode *argument = xr_parse_expression(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    if (argument && argument->type == AST_MOVE_EXPR && out_access)
        *out_access = XR_CALL_ARG_MOVE;
    return argument;
}

AstNode *xr_parse_labeled_call_argument(Parser *parser, XrCallArgAccess *access,
                                       XrParsedCallLabels *state, int index) {
    if (!xr_parser_healthy(parser)) return NULL;
    XrCallArgLabel label = {0};
    label.span = (XrNameSpan){parser->current.line, parser->current.column};
    if (xr_parser_check(parser, TK_NAME)) {
        Scanner lookahead;
        if (xr_compile_state_copy(parser->state, &lookahead, &parser->scanner,
                                  sizeof(lookahead)) != XR_COMPILE_RESOURCE_OK) return NULL;
        Token next = xr_scanner_scan(&lookahead);
        if (!xr_parser_healthy(parser)) return NULL;
        if (next.type == TK_COLON) {
            label.name = xr_parser_token_string(parser, &parser->current);
            if (!xr_parser_healthy(parser)) return NULL;
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
            xr_parser_consume(parser, TK_COLON, "expected ':' after argument label");
            if (!xr_parser_healthy(parser)) return NULL;
        }
    }
    if (!state->labels) {
        if (index < 8) state->inline_spans[index] = label.span;
        else {
            if (index >= state->span_capacity) {
                int next = xr_parser_grow_capacity(parser, state->span_capacity ? state->span_capacity : 8);
                if (!xr_parser_healthy(parser)) return NULL;
                const XrNameSpan *old = state->overflow_spans ? state->overflow_spans : state->inline_spans;
                XrNameSpan *grown = ast_array_grow(parser->compiler_session, old, sizeof(*grown),
                    (size_t)index, (size_t)next);
                if (!xr_parser_healthy(parser) || !grown) return NULL;
                state->overflow_spans = grown;
                state->span_capacity = next;
            }
            state->overflow_spans[index] = label.span;
        }
    }
    /* Positional-only calls allocate no label storage. A later first label
     * backfills the preceding positional slots before publishing the array. */
    if (label.name || state->labels) {
        if (index >= state->capacity) {
            int next = xr_parser_grow_capacity(parser, state->capacity);
            if (!xr_parser_healthy(parser)) return NULL;
            while (index >= next) {
                next = xr_parser_grow_capacity(parser, next);
                if (!xr_parser_healthy(parser)) return NULL;
            }
            XrCallArgLabel *grown = ast_array_grow(parser->compiler_session, state->labels,
                sizeof(*grown), state->labels ? (size_t)index : 0, (size_t)next);
            if (!xr_parser_healthy(parser) || !grown) return NULL;
            if (!state->labels) {
                const XrNameSpan *spans = state->overflow_spans ? state->overflow_spans : state->inline_spans;
                for (int i = 0; i < index; ++i) grown[i] = (XrCallArgLabel){NULL, spans[i]};
            }
            state->labels = grown;
            state->capacity = next;
        }
        (state->labels)[index] = label;
    }
    return xr_parse_call_argument_with_access(parser, access);
}

AstNode *xr_parse_call_argument(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    return xr_parse_call_argument_with_access(parser, NULL);
}

// Parse function call: add(1, 2) or add(...t, 3)
// Built-in heap types are constructed with `T(args)` (no `new`). These names
// have no callable function binding, so a call on them is a construction.
// User classes/structs already construct through the normal call path; only
// these built-ins need to be re-targeted to the new-expr construction node.
bool xr_is_construct_only_type_name(Parser *parser, const char *name) {
    if (!name)
        return false;
    static const char *const names[] = {"Map", "Array", "Set", "Channel", NULL};
    for (const char *const *p = names; xr_parser_healthy(parser) && (xr_parser_healthy(parser) && *p); p++) {
        if (xr_parser_compare_string(parser, name, *p) == 0)
            return true;
    }
    return false;
}

/* Whether the parser read everything since then without meeting an error. An
 * error that is not reported leaves the tree just as wrong. */
typedef struct ParseMark {
    int panics;
    bool clean;
} ParseMark;
static bool reads_cleanly(const Parser *parser, ParseMark since) {
    return since.clean && !parser->panic_mode && parser->panic_count == since.panics;
}

static bool xr_parse_argument_token_end(Parser *parser,const Token *token,XrNameSpan *out) {
    if(!token->start||token->length<=0||token->line<=0||token->column<=0) {
        xr_compile_state_fail(parser->state,XR_COMPILE_RESOURCE_BAD_ARGUMENT);return false;
    }
    XrNameSpan end={token->line,token->column};
    for(int i=0;i<token->length;++i) {
        char byte=xr_parser_read_byte(parser,token->start+i);if(!xr_parser_healthy(parser))return false;
        if(byte=='\n') {
            if(end.line==INT_MAX){xr_compile_state_fail(parser->state,XR_COMPILE_RESOURCE_OVERFLOW);return false;}
            ++end.line;end.column=1;
        } else {
            if(end.column==INT_MAX){xr_compile_state_fail(parser->state,XR_COMPILE_RESOURCE_OVERFLOW);return false;}
            ++end.column;
        }
    }
    *out=end;return true;
}
XR_FUNC AstNode *xr_parse_call_with_types(Parser *parser, AstNode *callee,
                                         XrTypeRef **type_args, int type_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    Token opening = parser->previous;
    const ParseMark begin = {parser->panic_count, !parser->panic_mode};
    int line = callee && callee->line > 0 ? callee->line : opening.line;
    int column = callee && callee->column > 0 ? callee->column : opening.column;
    AstNode **arguments = NULL;
    XrCallArgAccess *arg_accesses = NULL;
    XrParsedCallLabels labels = {0};
    XrNameSpan *boundaries = NULL;
    XrParseArgumentSyntax *argument_syntax = NULL;
    int arg_count = 0, arg_capacity = 0, access_count = 0, access_capacity = 0;
    int boundary_count = 0, boundary_capacity = 0;
    int syntax_count = 0, syntax_capacity = 0;
    if (parser->call_syntax_callback) {
        XrNameSpan boundary = {opening.line, opening.column + opening.length};
        XR_PARSE_PUSH(parser, boundaries, boundary_count, boundary_capacity, boundary);
        if (!xr_parser_healthy(parser)) return NULL;
    }
    if (!xr_parser_check(parser, TK_RPAREN)) {
        do {
            Token first = parser->current;
            XrCallArgAccess access = XR_CALL_ARG_PLAIN;
            AstNode *arg = xr_parse_labeled_call_argument(parser, &access, &labels, arg_count);
            if (!xr_parser_healthy(parser)) return NULL;
            if (parser->call_syntax_callback && arg && reads_cleanly(parser, begin)) {
                Token last = parser->previous;
                XrNameSpan end={0};if(!xr_parse_argument_token_end(parser,&last,&end))return NULL;
                XrParseArgumentSyntax fact = {arg, {first.line, first.column},end};
                XR_PARSE_PUSH(parser, argument_syntax, syntax_count, syntax_capacity, fact);
                if (!xr_parser_healthy(parser)) return NULL;
            }
            XR_PARSE_PUSH(parser, arguments, arg_count, arg_capacity, arg);
            if (!xr_parser_healthy(parser)) return NULL;
            XR_PARSE_PUSH(parser, arg_accesses, access_count, access_capacity, access);
            if (!xr_parser_healthy(parser)) return NULL;
            if (!xr_parser_match(parser, TK_COMMA)) break;
            if (parser->call_syntax_callback) {
                XrNameSpan boundary = {parser->previous.line,
                                       parser->previous.column + parser->previous.length};
                XR_PARSE_PUSH(parser, boundaries, boundary_count, boundary_capacity, boundary);
                if (!xr_parser_healthy(parser)) return NULL;
            }
        } while (!xr_parser_check(parser, TK_RPAREN));
    }
    xr_parser_consume(parser, TK_RPAREN, "expected ')' after argument list");
    if (!xr_parser_healthy(parser)) return NULL;
    Token closing = parser->previous;
    AstNode *call = NULL;
    if (callee && callee->type == AST_VARIABLE &&
        xr_is_construct_only_type_name(parser, callee->as.variable.name)) {
        call = xr_ast_new_expr(parser->compiler_session, NULL, callee->as.variable.name,
                               arguments, arg_accesses, arg_count, type_args, type_count, line);
    } else if (type_count) {
        call = xr_ast_call_expr_generic(parser->compiler_session, callee, arguments, arg_accesses,
                                        arg_count, type_args, type_count, line);
    } else {
        call = xr_ast_call_expr(parser->compiler_session, callee, arguments, arg_accesses,
                                arg_count, line);
    }
    if (!xr_parser_healthy(parser) || !call) return NULL;
    if (call->type == AST_NEW_EXPR) call->as.new_expr.arg_labels = labels.labels;
    else call->as.call_expr.arg_labels = labels.labels;
    call->column = column;
    call->end_line = closing.line;
    call->end_column = closing.column + closing.length;
    if (parser->call_syntax_callback && opening.type == TK_LPAREN && closing.type == TK_RPAREN &&
        reads_cleanly(parser, begin)) {
        XrParseCallSyntax syntax = {.node=call,.callee=callee,.opening={opening.line, opening.column},
            .closing={closing.line, closing.column},.boundaries=boundaries,.boundary_count=(size_t)boundary_count,
            .arguments=argument_syntax,.argument_count=(size_t)syntax_count};
        XrCompileResourceStatus status = parser->call_syntax_callback(parser->call_syntax_data, &syntax);
        if (status != XR_COMPILE_RESOURCE_OK) {
            (void)xr_compile_state_fail(parser->state, status);
            return NULL;
        }
    }
    return call;
}

/* A call is one more link of a chain, so what follows it is skipped too when
 * the chain ends early. Parentheses end the chain. */
static bool continues_chain(const AstNode *object) {
    while (object && object->type == AST_CALL_EXPR)
        object = object->as.call_expr.callee;
    return object && object->type == AST_OPTIONAL_CHAIN;
}

XR_FUNC AstNode *xr_parse_call_expr(Parser *parser, AstNode *callee) {
    if (!xr_parser_healthy(parser)) return NULL;
    /* Calls on implicit optional member links short-circuit with the chain. */
    if (callee && callee->type == AST_OPTIONAL_CHAIN && callee->as.optional_chain.implicit_link &&
        callee->as.optional_chain.chain_type == 0 && callee->as.optional_chain.name) {
        callee->as.optional_chain.chain_type = 2;
    }
    return xr_parse_call_with_types(parser, callee, NULL, 0);
}

/* ========== Array Parsing ========== */

// Parse one array-literal element: either `...spread` or a plain expression.
// Spread elements splice an array's contents into the surrounding literal at
// runtime (`[...a, x]`), mirroring tuple-literal spread.
static AstNode *parse_array_element(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (xr_parser_check(parser, TK_DOT_DOT_DOT)) {
        const Token mark = parser->current;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // consume '...'
        AstNode *inner = xr_parse_expression(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!inner)
            return NULL;
        return xr_ast_spread_expr(parser->compiler_session, inner, mark.line, mark.column);
    }
    return xr_parse_expression(parser);
}

// Parse an Array literal, repetition or positional spread.
AstNode *xr_parse_array_literal(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    Token opening=parser->previous;
    AstNode **elements=NULL;XrExpressionSpan *spans=NULL;
    int count=0,capacity=0,span_count=0,span_capacity=0;
    while (!xr_parser_check(parser,TK_RBRACKET) && !xr_parser_check(parser,TK_EOF)) {
        Token first=parser->current;
        AstNode *value=parse_array_element(parser);
        if (!xr_parser_healthy(parser) || !value) return NULL;
        Token last=parser->previous;
        if (!count && value->type!=AST_SPREAD_EXPR && xr_parser_match(parser,TK_SEMICOLON)) {
            AstNode *repeat=xr_parse_expression(parser);
            if (!xr_parser_healthy(parser) || !repeat) return NULL;
            xr_parser_consume(parser,TK_RBRACKET,"expected ']' after array repeat count");
            if (!xr_parser_healthy(parser)) return NULL;
            return xr_ast_array_repeat_literal(parser->compiler_session,value,repeat,opening.line);
        }
        if (xr_parser_check(parser,TK_COLON)) {
            xr_parser_error_at_current(parser,"Map literals use braces: {key: value}");return NULL;
        }
        XrExpressionSpan span={{first.line,first.column},{last.line,last.column+last.length}};
        XR_PARSE_PUSH(parser,elements,count,capacity,value);
        XR_PARSE_PUSH(parser,spans,span_count,span_capacity,span);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!xr_parser_match(parser,TK_COMMA)) break;
    }
    xr_parser_consume(parser,TK_RBRACKET,"expected ']' at end of array");
    if (!xr_parser_healthy(parser)) return NULL;
    Token closing=parser->previous;
    AstNode *node=xr_ast_array_literal(parser->compiler_session,elements,count,opening.line);
    if (!xr_parser_healthy(parser) || !node) return NULL;
    node->as.array_literal.element_spans=spans;node->column=opening.column;
    node->end_line=closing.line;node->end_column=closing.column+closing.length;
    return node;
}

/* Braces in expression position construct Maps. Keys are expressions;
 * spread entries preserve their source-order position without a sentinel key. */
AstNode *xr_parse_map_literal(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    Token opening = parser->previous;
    AstNode **keys = NULL, **values = NULL;
    XrMapLiteralEntrySpan *spans = NULL;
    int count = 0, capacity = 0, value_count = 0, value_capacity = 0;
    int span_count = 0, span_capacity = 0;
    while (!xr_parser_check(parser, TK_RBRACE) && !xr_parser_check(parser, TK_EOF)) {
        Token key_token = parser->current, value_token;
        AstNode *key = NULL, *value = NULL;
        if (xr_parser_match(parser, TK_DOT_DOT_DOT)) {
            AstNode *inner = xr_parse_expression(parser);
            if (!xr_parser_healthy(parser) || !inner) return NULL;
            value = xr_ast_spread_expr(parser->compiler_session, inner, key_token.line, key_token.column);
            if (!xr_parser_healthy(parser) || !value) return NULL;
            value_token = key_token;
        } else {
            key = xr_parse_before_colon(parser);
            if (!xr_parser_healthy(parser) || !key) return NULL;
            xr_parser_consume(parser, TK_COLON, "expected ':' after Map key");
            if (!xr_parser_healthy(parser)) return NULL;
            value_token = parser->current;
            value = xr_parse_expression(parser);
            if (!xr_parser_healthy(parser) || !value) return NULL;
        }
        Token value_end = parser->previous;
        XrMapLiteralEntrySpan span = {{key_token.line, key_token.column},
            {value_token.line, value_token.column},{value_end.line,value_end.column+value_end.length}};
        XR_PARSE_PUSH(parser, keys, count, capacity, key);
        XR_PARSE_PUSH(parser, values, value_count, value_capacity, value);
        XR_PARSE_PUSH(parser, spans, span_count, span_capacity, span);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!xr_parser_match(parser, TK_COMMA)) break;
    }
    xr_parser_consume(parser, TK_RBRACE, "expected '}' at end of Map literal");
    if (!xr_parser_healthy(parser)) return NULL;
    Token closing = parser->previous;
    AstNode *node = xr_ast_map_literal(parser->compiler_session, keys, values, count, opening.line);
    if (!xr_parser_healthy(parser) || !node) return NULL;
    node->column = opening.column;
    node->end_line = closing.line;
    node->end_column = closing.column + closing.length;
    node->as.map_literal.entry_spans = spans;
    return node;
}

/*
 * Parse index access or slice expression (infix)
 * Index access: arr[0]
 * Slice syntax: arr[start:end], arr[:end], arr[start:], arr[:]
 */
AstNode *xr_parse_index_access(Parser *parser, AstNode *array) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_index_access: NULL parser");
    int line = parser->previous.line;

    Token index_start = parser->current;

    AstNode *start = NULL;
    AstNode *end = NULL;
    bool is_slice = false;

    // Check if [:...] form (omitted start index)
    if (parser->current.type == TK_COLON) {
        is_slice = true;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // Consume ':'

        // Check if there's an end index
        if (parser->current.type != TK_RBRACKET) {
            do {
                end = xr_parse_expression(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
    } else {
        // Parse start index or regular index
        do {
            start = xr_parse_before_colon(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

        // Check if slice syntax
        if (parser->current.type == TK_COLON) {
            is_slice = true;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);  // Consume ':'

            // Check if there's an end index
            if (parser->current.type != TK_RBRACKET) {
                do {
                    end = xr_parse_expression(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            }
        }
    }

    // Expect ']'
    do {
        xr_parser_consume(parser, TK_RBRACKET, "expected ']' after index or slice");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    if (is_slice) {
        // Create slice expression node
        return xr_ast_slice_expr(parser->compiler_session, array, start, end, line);
    }
    /* `[` continuing an optional chain keeps the chain's short-circuit
     * (spec §3.6), like the `.` case in xr_parse_member_access. */
    if (continues_chain(array)) {
        AstNode *node =
            xr_ast_optional_chain(parser->compiler_session, array, NULL, start, 1, line);
        if (!xr_parser_healthy(parser)) return NULL;
        node->as.optional_chain.implicit_link = true;
        return node;
    }
    if (start && !start->column) start->column = index_start.column;
    // Create index access node
    return xr_ast_index_get(parser->compiler_session, array, start, line);
}

/*
 * Parse member access (infix)
 * arr.length, arr.push
 *
 * Note: Keywords are allowed as member names in member access (e.g. .get, .set, .new)
 */
AstNode *xr_parse_member_access(Parser *parser, AstNode *object) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_member_access: NULL parser");
    int line = parser->previous.line;

    // '.' already consumed

    // In member access, all keywords are allowed as member names (no restrictions)
    // This supports JSON-style key names like j.float, j.int, j.class
    const char *name = NULL;
    int name_len = 0;

    XrTokenType t = parser->current.type;

    if (t == TK_NAME || (t >= TK_FIRST_KEYWORD && t <= TK_LAST_KEYWORD)) {
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        name = parser->previous.start;
        name_len = parser->previous.length;
    } else {
        do {
            xr_parser_error(parser, "expected member name");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    // Copy member name (xr_ast_member_access deep-copies, so release our copy)
    char *member_name = (char *) ast_alloc(parser->compiler_session, (size_t) name_len + 1);
    if (!xr_parser_healthy(parser)) return NULL;
    do {
        xr_parser_copy_string_n(parser, member_name, name, name_len);
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    do { member_name[name_len] = '\0'; } while (0);

    /* A plain `.` that continues an optional chain keeps the chain's
     * short-circuit: `a?.b.c` is null when `a` is null, without evaluating
     * `.c` (spec §3.6). Represent it as another chain link so both backends
     * reuse the existing lowering; `implicit_link` tells the analyzer that
     * this link's own member must be non-null. */
    AstNode *node;
    if (continues_chain(object)) {
        do {
            node = xr_ast_optional_chain(parser->compiler_session, object, member_name, NULL, 0, line);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        node->as.optional_chain.implicit_link = true;
    } else {
        do {
            node = xr_ast_member_access(parser->compiler_session, object, member_name, line);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }
    node->column = parser->previous.column;
    XrNameSpan name_span = {parser->previous.line, parser->previous.column};
    if (node->type == AST_MEMBER_ACCESS) node->as.member_access.name_span = name_span;
    else node->as.optional_chain.name_span = name_span;

    if (!parser->parsing_pattern && xr_parser_match(parser, TK_LBRACE)) {
        char **field_names = NULL;
        XrNameSpan *field_name_spans = NULL;
        AstNode **field_values = NULL;
        int field_count = 0;
        int field_capacity = 0;

        while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RBRACE) && !xr_parser_check(parser, TK_EOF)) {
            do {
                xr_parser_consume(parser, TK_NAME, "expected field name in payload enum constructor");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            Token field_token = parser->previous;
            char *field_name =
                (char *) ast_alloc(parser->compiler_session, (size_t) field_token.length + 1);
            if (!xr_parser_healthy(parser)) return NULL;
            do { if (!ast_copy(parser->compiler_session, field_name, field_token.start, (size_t) field_token.length)) return NULL; } while (0);
            do { field_name[field_token.length] = '\0'; } while (0);
            do {
                xr_parser_consume(parser, TK_COLON,
                              "payload enum constructors require 'field: expression'");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            AstNode *field_value = xr_parse_expression(parser);
            if (!xr_parser_healthy(parser)) return NULL;

            if (field_count >= field_capacity) {
                int old_capacity = field_capacity;
                do {
                    field_capacity = xr_parser_grow_capacity(parser, field_capacity);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                char **new_names = (char **) ast_alloc_array(
                    parser->compiler_session, sizeof(char *), (size_t) field_capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                XrNameSpan *new_name_spans = (XrNameSpan *) ast_alloc_array(
                    parser->compiler_session, sizeof(XrNameSpan), (size_t) field_capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                AstNode **new_values = (AstNode **) ast_alloc_array(
                    parser->compiler_session, sizeof(AstNode *), (size_t) field_capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                if (old_capacity > 0) {
                    do { if (!ast_copy(parser->compiler_session, new_names, field_names, sizeof(char *) * (size_t) old_capacity)) return NULL; } while (0);
                    do { if (!ast_copy(parser->compiler_session, new_name_spans, field_name_spans,
                           sizeof(XrNameSpan) * (size_t) old_capacity)) return NULL; } while (0);
                    do { if (!ast_copy(parser->compiler_session, new_values, field_values, sizeof(AstNode *) * (size_t) old_capacity)) return NULL; } while (0);
                }
                field_names = new_names;
                field_name_spans = new_name_spans;
                field_values = new_values;
            }
            field_names[field_count] = field_name;
            field_name_spans[field_count] =
                (XrNameSpan) {.line = field_token.line, .column = field_token.column};
            field_values[field_count] = field_value;
            field_count++;

            if (!xr_parser_check(parser, TK_RBRACE) && !xr_parser_match(parser, TK_COMMA)) {
                do {
                    xr_parser_error(parser, "expected ',' or '}' in payload enum constructor");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                break;
            }
        }
        do {
            xr_parser_consume(parser, TK_RBRACE, "expected '}' after payload enum constructor");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        AstNode *construct =
            xr_ast_enum_construct(parser->compiler_session, node, field_names, field_name_spans,
                                  field_values, field_count, line);
        if (!xr_parser_healthy(parser)) return NULL;
        construct->column = node->column;
        construct->end_line = parser->previous.line;
        construct->end_column = parser->previous.column + parser->previous.length;
        return construct;
    }
    return node;
}

/*
 * Parse return statement. Multi-value returns are no longer
 * supported: a function returns at most one value, and that value
 * may be a tuple expression (`return (a, b)`) when multiple results
 * are needed.
 */
AstNode *xr_parse_return_statement(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_return_statement: NULL parser");
    int line = parser->current.line;
    do {
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);  // Consume 'return'

    // Bare `return` or `return` followed by block-close: void return.
    if (parser->current.type == TK_RBRACE ||  // Block end
        parser->current.type == TK_EOF) {     // File end
        return xr_ast_return_stmt(parser->compiler_session, NULL, 0, line);
    }

    AstNode *value = xr_parse_expression(parser);
    if (!xr_parser_healthy(parser)) return NULL;

    // Comma after the return expression is the obsolete multi-value
    // form. Redirect users to the tuple equivalent.
    if (xr_parser_check(parser, TK_COMMA)) {
        do {
            xr_parser_error(parser, "[E0801] multi-value return is not supported; "
                                "use a tuple: `return (a, b)`");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    AstNode **values = (AstNode **) ast_alloc_array(parser->compiler_session, sizeof(AstNode *), 1);
    if (!xr_parser_healthy(parser)) return NULL;
    values[0] = value;
    return xr_ast_return_stmt(parser->compiler_session, values, 1, line);
}

static bool parse_alias_parameters(Parser *parser, XrGenericParam ***out, int *out_count) {
    XrGenericParam **type_params = NULL;
    int type_param_count = 0;
    int type_param_capacity = 0;

    if (xr_parser_match(parser, TK_LT)) {
        do {
            do {
                xr_parser_consume(parser, TK_NAME, "expected type parameter name");
                if (!xr_parser_healthy(parser)) return false;
            } while (0);
            Token param_token = parser->previous;

            char *param_name =
                (char *) ast_alloc(parser->compiler_session, (size_t) param_token.length + 1);
            if (!xr_parser_healthy(parser)) return false;
            do { if (!ast_copy(parser->compiler_session, param_name, param_token.start, (size_t) param_token.length)) return false; } while (0);
            do { param_name[param_token.length] = '\0'; } while (0);

            for (int i = 0; xr_parser_healthy(parser) && (i < type_param_count); i++) {
                if (type_params[i] && type_params[i]->name &&
                    xr_parser_compare_string(parser, type_params[i]->name, param_name) == 0) {
                    do {
                        xr_parser_error(parser, "duplicate type parameter name in type alias");
                        if (!xr_parser_healthy(parser)) return false;
                    } while (0);
                }
            }

            XrTypeRef **constraints = NULL;
            int constraint_count = 0;
            if (xr_parser_match(parser, TK_COLON)) {
                do {
                    xr_parser_error(parser, "type alias type parameters do not support constraints");
                    if (!xr_parser_healthy(parser)) return false;
                } while (0);
                do {
                    constraints = xr_parse_constraint_list(parser, &constraint_count);
                    if (!xr_parser_healthy(parser)) return false;
                } while (0);
            }

            XrGenericParam *gp =
                (XrGenericParam *) ast_alloc(parser->compiler_session, sizeof(XrGenericParam));
            if (!xr_parser_healthy(parser)) return false;
            gp->name = param_name;
            gp->constraints = constraints;
            gp->constraint_count = constraint_count;
            do {
                XR_PARSE_PUSH(parser, type_params, type_param_count, type_param_capacity, gp);
                if (!xr_parser_healthy(parser)) return false;
            } while (0);
        } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA) && !xr_parser_check(parser, TK_GT));

        do {
            xr_parser_consume(parser, TK_GT, "expected '>' to close type alias parameters");
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
    }

    *out = type_params;
    *out_count = type_param_count;
    return true;
}

/*
 * Parse type alias declaration
 * type Point = { x: float, y: float }
 * type BinaryOp = (int, int) -> int
 * type Points = Array<Point>
 *
 * Type aliases are registered in parser's type alias table for parse-time resolution.
 * Also generates AST_TYPE_ALIAS node so analyzer/LSP can see the declaration.
 */
AstNode *xr_parse_type_alias_declaration(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;

    // Parse alias name
    do {
        xr_parser_consume(parser, TK_NAME, "expected type name after 'type'");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    Token alias_token = parser->previous;
    char *alias_name = ast_strndup(parser->compiler_session, alias_token.start, alias_token.length);
    if (!xr_parser_healthy(parser)) return NULL;

    XrGenericParam **type_params = NULL;
    int type_param_count = 0;
    if (!parse_alias_parameters(parser, &type_params, &type_param_count)) return NULL;

    // Expect '='
    do {
        xr_parser_consume(parser, TK_ASSIGN, "expected '=' in type alias definition");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    // Pre-register with NULL to block recursive self-reference (type A = A).
    // We retain the entry pointer so we can patch its `type` field below
    // once the RHS is fully parsed.
    XrTypeAlias *alias_entry = xr_parser_type_scope_define(parser, parser->type_scope, alias_name, NULL);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!alias_entry) {
        do {
            xr_parser_error(parser, "duplicate type alias definition");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

        return NULL;
    }
    alias_entry->line = alias_token.line;
    alias_entry->column = alias_token.column;
    if (type_param_count > 0) {
        const char **param_names = (const char **) ast_alloc_array(
            parser->compiler_session, sizeof(const char *), (size_t) type_param_count);
        if (!xr_parser_healthy(parser)) return NULL;
        for (int i = 0; xr_parser_healthy(parser) && (i < type_param_count); i++)
            param_names[i] = type_params[i]->name;
        alias_entry->type_param_names = param_names;
        alias_entry->type_param_count = type_param_count;
    }

    XrTypeScope *saved_scope = parser->type_scope;
    XrTypeScope *generic_scope = NULL;
    if (type_param_count > 0) {
        do {
            generic_scope = xr_parser_type_scope_new(parser, parser->type_scope);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        for (int i = 0; xr_parser_healthy(parser) && (i < type_param_count); i++) {
            XrTypeRef *type_param =
                xr_tref_type_param(parser->compiler_session, type_params[i]->name);
            if (!xr_parser_healthy(parser)) return NULL;
            do {
                xr_parser_type_scope_define(parser, generic_scope, type_params[i]->name, type_param);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
        parser->type_scope = generic_scope;
    }

    // Parse type definition; alias expansion catches recursive aliases while
    // the placeholder is still unresolved.
    XrTypeRef *type_definition = xr_parse_type_annotation(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    if (type_param_count > 0) {
        parser->type_scope = saved_scope;
        do {
            xr_parser_type_scope_free(parser, generic_scope);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }
    if (!type_definition) {
        do {
            xr_parser_error(parser, "invalid type definition");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        /* The definition is on record as a mistake; a use of the name is not another one. */
        alias_entry->type_ref = xr_tref_error(parser->compiler_session);
        return NULL;
    }

    // Patch the placeholder with the actual type definition.
    alias_entry->type_ref = type_definition;
    // Create AST node so analyzer/LSP can see the declaration.
    // Stash the resolved type in TypeAliasNode::resolved_type so that
    // the analyzer can read it without going through any backchannel
    // on AstNode itself.
    AstNode *node = xr_ast_type_alias(parser->compiler_session, alias_name, NULL, NULL, 0, alias_token.line);
    if (!xr_parser_healthy(parser)) return NULL;

    if (!node) {
        return NULL;
    }
    node->column = alias_token.column;
    node->end_line = parser->previous.line;
    node->end_column = parser->previous.column + parser->previous.length;
    node->as.type_alias.type_params = type_params;
    node->as.type_alias.type_param_count = type_param_count;
    node->as.type_alias.resolved_type = type_definition;

    return node;
}

/*
 * Parse declaration (variable declaration, constant declaration, class declaration or statement)
 */
AstNode *xr_parse_declaration(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_declaration: NULL parser");
    // Module system (only allowed at top level)
    if (xr_parser_match(parser, TK_IMPORT)) {
        if (parser->scope_depth > 0) {
            do {
                xr_parser_error(parser, "'import' must appear at module top level");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        return xr_parse_import_declaration(parser);
    }

    if (xr_parser_match(parser, TK_EXPORT)) {
        if (parser->scope_depth > 0) {
            do {
                xr_parser_error(parser, "'export' must appear at module top level");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        return xr_parse_export_declaration(parser);
    }

    bool unsafe_extern = current_starts_unsafe_extern(parser);
    if (unsafe_extern || xr_parser_check_name(parser, "extern")) {
        if (unsafe_extern) xr_parser_advance(parser);
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        return xr_parse_extern_block_declaration(parser, unsafe_extern);
    }

    if (current_starts_removed_binding_declaration(parser, "owned") ||
        current_starts_removed_binding_declaration(parser, "shared")) {
        Token removed = parser->current;
        const char *spelling =
            current_starts_removed_binding_declaration(parser, "owned") ? "owned" : "shared";
        if (!xr_parser_healthy(parser)) return NULL;
        char title[128];
        xr_parser_format(parser, title, sizeof(title), "'%s' binding syntax was removed; use var or const",
                 spelling);
        do {
            xr_parser_error_coded_note(
            parser, &removed, XR_ERR_SYN_BINDING_CAPABILITY_REMOVED, title,
            "ownership, sharing, and storage are inferred from value capability and explicit "
            "copy/move boundaries");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_skip_invalid_construct(parser, removed.line,
                                         current_can_start_top_level_after_recovery, false);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    if (xr_is_global_asm_start(parser)) {
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // consume asm
        return xr_parse_global_asm_declaration(parser);
    }

    if (xr_parser_check_name(parser, "abstract")) {
        int modifier_line = parser->current.line;
        do {
            xr_parser_error_at_current(parser,
                                   "'abstract' was removed; use an interface for contracts");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_skip_invalid_construct(parser, modifier_line,
                                         current_can_start_top_level_after_recovery, false);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    if (xr_parser_check_name(parser, "virtual")) {
        int modifier_line = parser->current.line;
        if (!xr_parser_healthy(parser)) return NULL;
        const char *msg = "'virtual' was removed; class dispatch strategy is inferred";
        do {
            xr_parser_error_at_current(parser, msg);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            xr_parser_skip_invalid_construct(parser, modifier_line,
                                         current_can_start_top_level_after_recovery, false);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    if (xr_parser_check(parser, TK_CLASS) || xr_parser_check_class_modifier(parser))
        return parse_class_header(parser, parser->previous.type == TK_EXPORT);

    // Struct declaration
    bool moves = false;
    if (!take_move_type(parser, &moves)) return NULL;
    bool is_packed_struct = false;
    if (xr_parser_match(parser, TK_PACKED)) {
        is_packed_struct = true;
        do {
            xr_parser_consume(parser, TK_STRUCT, "expected 'struct' after 'packed'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }
    if (is_packed_struct || xr_parser_match(parser, TK_STRUCT)) {
        AstNode *st = xr_parse_struct_declaration(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (st) {
            st->as.struct_decl.is_packed = is_packed_struct;
            st->as.struct_decl.is_move_only = moves;
        }
        return st;
    }

    if (xr_parser_match(parser, TK_UNION)) {
        return xr_parse_union_declaration(parser);
    }

    // Interface declaration
    if (xr_parser_match(parser, TK_INTERFACE)) {
        return xr_parse_interface_declaration(parser);
    }

    // Enum declaration
    if (xr_parser_match(parser, TK_ENUM)) {
        AstNode *en = xr_parse_enum_declaration(parser);
        if (en && xr_parser_healthy(parser)) en->as.enum_decl.is_move_only = moves;
        return en;
    }

    // Type alias declaration: type Point = { x: float, y: float }
    if (xr_parser_match(parser, TK_TYPE_ALIAS)) {
        return xr_parse_type_alias_declaration(parser);
    }

    // ========== Coroutine syntax ==========

    // Single cleanup form: defer { block }
    if (xr_parser_match(parser, TK_DEFER)) {
        return xr_parse_defer_statement(parser);
    }

    // select statement: select { ... }
    if (xr_parser_match(parser, TK_SELECT)) {
        return xr_parse_select_statement(parser);
    }

    // scope block: scope { ... }
    if (xr_parser_match(parser, TK_SCOPE)) {
        return xr_parse_scope_block(parser);
    }

    // yield statement: `yield expr` produces a generator value. Bare `yield`
    // (cooperative scheduling) was removed in favor of `Task.yieldNow()`.
    if (xr_parser_match(parser, TK_YIELD)) {
        int line = parser->previous.line, column = parser->previous.column;
        if (xr_parser_check(parser, TK_SEMICOLON) || xr_parser_check(parser, TK_RBRACE) ||
            xr_parser_check(parser, TK_EOF)) {
            do {
                xr_parser_error_at_current(
                parser, "`yield` requires a value (generator value production); use `Task.yieldNow()` "
                        "for cooperative scheduling");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        AstNode *value = xr_parse_expression(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!value)
            return NULL;
        AstNode *yield = xr_ast_yield_stmt(parser->compiler_session, value, line);
        if (yield) yield->column = column;
        return yield;
    }

    // Attributed declaration: test hooks, deprecation, and derives.
    if (xr_parser_check(parser, TK_AT)) {
        return xr_parse_attributed_declaration(parser);
    }

    XrFunctionModifiers modifiers = {0};
    if (parse_function_prefix(parser, &modifiers)) {
        AstNode *function = xr_parse_function_declaration(parser);
        if (function) function->as.function_decl.modifiers = xr_parser_keep_modifiers(parser, &modifiers);
        return function;
    }

    // A contextual identifier remains usable; the retired modifier does not.
    if (xr_parser_check(parser, TK_NAME)) {
        Token name_token = parser->current;

        // "linked" go ... | "linked" scope ...
        if (name_token.length == 6 && xr_parser_compare_bytes(parser, name_token.start, "linked", 6) == 0) {
            Scanner saved;
            if (xr_compile_state_copy(parser->state, &saved, &parser->scanner, sizeof(saved)) != XR_COMPILE_RESOURCE_OK) return NULL;
            Token peek = xr_scanner_scan(&saved);
            if (!xr_parser_healthy(parser)) return NULL;
            if (peek.type == TK_GO || peek.type == TK_SCOPE) {
                xr_parser_error_at_current(parser, "linked concurrency syntax was removed; use scope or scope(isolated)");
                return NULL;
            }
        }
    }

    // Detect unsupported 'from ... import' syntax
    if (xr_parser_check_name(parser, "from")) {
        do {
            xr_parser_error_at_current(parser, "Python-style 'from ... import' is not supported. "
                                           "Use 'import { name } from \"module\"' in Xray");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    // Detect common wrong keywords from other languages.
    // Without this, ASI causes misleading "semicolon" errors instead of
    // reporting the actual problem (unknown keyword).
    if (xr_parser_check(parser, TK_NAME)) {
        Token name_token = parser->current;
        // Detect walrus-style short declaration: x := 1
        {
            Parser checkpoint;
            if (xr_compile_state_copy(parser->state, &checkpoint, parser, sizeof(checkpoint)) != XR_COMPILE_RESOURCE_OK) return NULL;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            if (xr_parser_check(parser, TK_COLON)) {
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                if (xr_parser_check(parser, TK_ASSIGN)) {
                    if (xr_compile_state_copy(parser->state, parser, &checkpoint, sizeof(*parser)) != XR_COMPILE_RESOURCE_OK) return NULL;
                    char buf[128];
                    xr_parser_format(parser,
                        buf, sizeof(buf),
                        "':=' is not supported. Use 'var %.*s = ...' to declare variables in Xray",
                        name_token.length, name_token.start);
                    do {
                        xr_parser_error_at_current(parser, buf);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return NULL;
                }
            }
            if (xr_compile_state_copy(parser->state, parser, &checkpoint, sizeof(*parser)) != XR_COMPILE_RESOURCE_OK) return NULL;
        }
        if (name_token.length == 8 && xr_parser_compare_bytes(parser, name_token.start, "function", 8) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "unknown keyword 'function'. Use 'fn' to define functions in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 3 && xr_parser_compare_bytes(parser, name_token.start, "def", 3) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "unknown keyword 'def'. Use 'fn' to define functions in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 4 && xr_parser_compare_bytes(parser, name_token.start, "func", 4) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "unknown keyword 'func'. Use 'fn' to define functions in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 4 && xr_parser_compare_bytes(parser, name_token.start, "elif", 4) == 0) {
            do {
                xr_parser_error_at_current(parser, "unknown keyword 'elif'. Use 'else if' in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 6 && xr_parser_compare_bytes(parser, name_token.start, "switch", 6) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "unknown keyword 'switch'. Use 'match' for pattern matching in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 7 && xr_parser_compare_bytes(parser, name_token.start, "foreach", 7) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "unknown keyword 'foreach'. Use 'for (x in collection) { }' in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 2 && xr_parser_compare_bytes(parser, name_token.start, "do", 2) == 0) {
            do {
                xr_parser_error_at_current(
                parser, "'do...while' is not supported. Use 'while (condition) { }' in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        if (name_token.length == 6 && xr_parser_compare_bytes(parser, name_token.start, "lambda", 6) == 0) {
            do {
                xr_parser_error_at_current(
                parser,
                "'lambda' is not supported. Use 'fn(params) { }' or '(params) => expr' in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
    }

    // Detect type-first declarations: int x = 5, string name = "hello"
    // Type keyword followed by identifier means user intended a declaration
    {
        XrTokenType t = parser->current.type;
        if ((t >= TK_I8 && t <= TK_USIZE) || t == TK_STRING || t == TK_BOOL || t == TK_RUNE) {
            // Peek ahead: if next token is TK_NAME, this is a C-style declaration
            Token saved = parser->current;
            Parser checkpoint;
            if (xr_compile_state_copy(parser->state, &checkpoint, parser, sizeof(checkpoint)) != XR_COMPILE_RESOURCE_OK) return NULL;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            if (xr_parser_check(parser, TK_NAME)) {
                char buf[128];
                xr_parser_format(parser, buf, sizeof(buf),
                         "C-style declaration not supported. Use 'var %.*s: %.*s = ...' in Xray",
                         parser->current.length, parser->current.start, saved.length, saved.start);
                if (xr_compile_state_copy(parser->state, parser, &checkpoint, sizeof(*parser)) != XR_COMPILE_RESOURCE_OK) return NULL;
                do {
                    xr_parser_error_at_current(parser, buf);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
            if (xr_compile_state_copy(parser->state, parser, &checkpoint, sizeof(*parser)) != XR_COMPILE_RESOURCE_OK) return NULL;
        }
    }

    /* Variable declaration
     *
     * Syntax design:
     * 1. var a                - No initialization, default value
     * 2. var a = 1            - Single variable declaration
     * 3. var (a, b) = value   - Tuple destructuring declaration
     * 4. var a, b = ...       - Forbidden obsolete multi-value declaration
     * 5. var a=1, b=2         - Forbidden; write separate declarations
     */
    if (xr_parser_match(parser, TK_VAR)) {
        // Check if destructure declaration
        if (xr_parser_check(parser, TK_LBRACKET) || xr_parser_check(parser, TK_LBRACE) ||
            xr_parser_check(parser, TK_LPAREN)) {
            return xr_parse_destructure_declaration(parser, false);
        }

        if (xr_parser_check(parser, TK_NAME)) {
            int saved_line = parser->current.line;
            int saved_column = parser->current.column;

            // Copy first identifier name
            char *first_name =
                (char *) ast_alloc(parser->compiler_session, (size_t) parser->current.length + 1);
            if (!xr_parser_healthy(parser)) return NULL;
            do { if (!ast_copy(parser->compiler_session, first_name, parser->current.start, parser->current.length)) return NULL; } while (0);
            do { first_name[parser->current.length] = '\0'; } while (0);
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);

            // `var a, b = ...` (bare multi-variable) is the obsolete
            // multi-value form. Tuple destructure `var (a, b) = ...`
            // is the canonical replacement.
            if (xr_parser_check(parser, TK_COMMA)) {
                do {
                    xr_parser_error(parser, "multi-variable declaration is not supported; "
                                        "use tuple destructure: `var (a, b) = ...`");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
            {
                // Single variable declaration: var a or var a = expr or var a: Type = expr
                XrTypeRef *var_type = NULL;
                if (xr_parser_match(parser, TK_COLON)) {
                    do {
                        var_type = xr_parse_type_annotation(parser);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                }

                // Optional initialization expression
                AstNode *initializer = NULL;
                bool borrows = false;
                if (xr_parser_match(parser, TK_ASSIGN)) {
                    do {
                        initializer = xr_parse_initializer(parser, &borrows);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                }

                AstNode *decl = xr_ast_var_decl(parser->compiler_session, first_name, initializer,
                                                false, saved_line);
                if (!xr_parser_healthy(parser)) return NULL;
                decl->column = saved_column;
                if (initializer && initializer->end_line > 0) {
                    decl->end_line = initializer->end_line;
                    decl->end_column = initializer->end_column;
                } else {
                    decl->end_line = saved_line;
                    do {
                        decl->end_column = saved_column + (int) xr_parser_string_length(parser, first_name);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                }
                decl->as.var_decl.type_annotation = var_type;  // Set type annotation
                decl->as.var_decl.borrows = borrows;
                return decl;
            }
        }

        do {
            xr_parser_error_expected_name(parser, "expected variable name");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    /* Constant declaration.
     *
     * `const` uses the same single-binding shape as `var`. Destructuring is the
     * explicit multi-name form; comma-separated declarations are intentionally
     * rejected to keep declaration lowering uniform.
     */
    if (xr_parser_match(parser, TK_CONST)) {
        // Check if destructure declaration
        if (xr_parser_check(parser, TK_LBRACKET) || xr_parser_check(parser, TK_LBRACE) ||
            xr_parser_check(parser, TK_LPAREN)) {
            return xr_parse_destructure_declaration(parser, true);
        }

        AstNode *first_decl = xr_parse_single_var_declaration(parser, 1);
        if (!xr_parser_healthy(parser)) return NULL;  // 1 means constant

        if (xr_parser_check(parser, TK_COMMA)) {
            do {
                xr_parser_error(parser,
                            "multi-const declaration is not supported; write separate const "
                            "declarations or use tuple destructure: `const (a, b) = ...`");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }

        return first_decl;
    }

    // Code block
    if (xr_parser_check(parser, TK_LBRACE) && xr_lbrace_starts_destructure_assignment(parser)) {
        return xr_parse_statement(parser);
    }
    if (xr_parser_match(parser, TK_LBRACE)) {
        return xr_parse_block(parser);
    }

    // Otherwise parse as statement
    return xr_parse_statement(parser);
}
