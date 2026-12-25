/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_coroutine.c - Coroutine syntax parsing
 *
 * KEY CONCEPT:
 *   Parses go/await/select/defer/scope/channel/cancelled expressions.
 *   Extracted from xparse.c for maintainability.
 */

#include "xparse_internal.h"
#include "../../base/xchecks.h"
#include "../../base/xutf8.h"
#include "../../shared/xerror_codes.h"
#include "../lexer/xquoted_literal.h"

/*
 * Parse go expression
 * go fn()                      - Start coroutine on any thread
 * go fn() { block }()                - Inline closure call
 * go(name: "xxx") fn()              - Named coroutine
 * go(main) fn()                     - Main-domain coroutine
 * go(pinned) fn()                   - Coroutine on a thread of its own
 */
/*
 * Internal: parse go expression body with explicit link_mode.
 * Caller must have already consumed the 'go' keyword.
 */
static AstNode *parse_go_body(Parser *parser, uint8_t link_mode) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_go_body: NULL parser");
    int line = parser->previous.line;  // go keyword already consumed
    char *name = NULL;                 // Coroutine name (optional, owned heap)
    bool main_domain = false;
    bool background = false;
    bool pinned = false;

    // Check if has option parameters go(name: "xxx")
    if (xr_parser_check(parser, TK_LPAREN)) {
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // Consume '('

        // Parse options, support multiple options separated by comma
        do {
            if (!xr_parser_check(parser, TK_NAME)) {
                do {
                    xr_parser_error_expected_name(parser, "expected go option (name, main, pinned or background)");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                goto fail;
            }

            Token opt_name = parser->current;

            if (opt_name.length == 4 && xr_parser_compare_bytes(parser, opt_name.start, "main", 4) == 0) {
                if (main_domain) {
                    xr_parser_error_at_current(parser, "duplicate main option on go");
                    return NULL;
                }
                main_domain = true;
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } else if (opt_name.length == 6 && xr_parser_compare_bytes(parser, opt_name.start, "pinned", 6) == 0) {
                if (pinned) {
                    xr_parser_error_at_current(parser, "duplicate pinned option on go");
                    return NULL;
                }
                pinned = true;
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } else if (opt_name.length == 10 && xr_parser_compare_bytes(parser, opt_name.start, "background", 10) == 0) {
                if (background) {
                    xr_parser_error_at_current(parser, "duplicate background option on go");
                    return NULL;
                }
                background = true;
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } else if (opt_name.length == 4 && xr_parser_compare_bytes(parser, opt_name.start, "name", 4) == 0) {
                if (name) {
                    xr_parser_error_at_current(parser, "duplicate name option on go");
                    return NULL;
                }
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);  // Consume 'name'

                if (!xr_parser_match(parser, TK_COLON)) {
                    do {
                        xr_parser_error(parser, "expected ':' after name");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    goto fail;
                }

                // Parse name string
                if (!xr_parser_check(parser, TK_LITERAL_STRING)) {
                    do {
                        xr_parser_error(parser, "expected string as coroutine name");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    goto fail;
                }

                Token str_token = parser->current;
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                XrParsedQuoted payload = {0};
                const char *error = NULL;
                bool decode_escapes = str_token.escape_mode == XR_LITERAL_ESCAPED;
                if (xr_parser_decode_quoted(parser, &str_token, decode_escapes, &payload, &error) != XR_QUOTED_OK) {
                    do {
                        xr_parser_error_at_previous(parser,
                                                error ? error : "invalid coroutine name literal");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    goto fail;
                }
                if (xr_parser_find_byte(parser, payload.bytes, '\0', payload.length) != NULL ||
                    !xr_parser_utf8_validate(parser, (const char *) payload.bytes, payload.length)) {

                    do {
                        xr_parser_error_at_previous(
                        parser, "coroutine name must be valid UTF-8 without NUL bytes");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    goto fail;
                }
                char *str_copy = (char *) ast_alloc(parser->compiler_session, payload.length + 1);
                if (!xr_parser_healthy(parser)) return NULL;
                do { if (!ast_copy(parser->compiler_session, str_copy, payload.bytes, payload.length)) return NULL; } while (0);
                do { str_copy[payload.length] = '\0'; } while (0);

                name = str_copy;
            } else {
                do {
                    xr_parser_error(parser, "go(...) only supports name:, main, pinned and background options");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                goto fail;
            }
        } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));

        if (!xr_parser_match(parser, TK_RPAREN)) {
            do {
                xr_parser_error(parser, "expected ')' to close go options");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            goto fail;
        }
        /* The main thread is the one thread main tasks share. */
        if (main_domain && pinned) {
            xr_parser_error_at_previous(parser, "go(main) already runs on the main thread; drop pinned");
            return NULL;
        }
    }

    /* The block-only spawn surface was removed. A lambda call is the one
     * inline form: it exposes the function boundary and keeps `go`'s AST
     * contract honest that the operand is always a CallExpr. */
    if (xr_parser_check(parser, TK_LBRACE)) {
        do {
            xr_parser_error_at_current(parser,
                                   "go takes a call; wrap an inline block as `go fn() { ... }()`");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        goto fail;
    }

    // go expr - parse function call expression
    AstNode *expr = xr_parse_precedence(parser, PREC_CALL);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!expr) {
        do {
            xr_parser_error(parser, "go takes a call, such as `go f()`");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        goto fail;
    }
    if (expr->type != AST_CALL_EXPR) {
        do {
            xr_parser_error_at_previous(
            parser, "go takes a call; add `()` to call a function or use `go fn() { ... }()`");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        goto fail;
    }

    AstNode *go = xr_ast_go_expr(parser->compiler_session, expr, name, link_mode, line);
    if (go) {
        go->as.go_expr.main_domain = main_domain;
        go->as.go_expr.background = background;
        go->as.go_expr.pinned = pinned;
    }
    return go;

fail:
    return NULL;
}

AstNode *xr_parse_go_expr(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    return parse_go_body(parser, XR_LINK_NONE);
}

AstNode *xr_parse_go_expr_with_link(Parser *parser, uint8_t link_mode) {
    if (!xr_parser_healthy(parser)) return NULL;
    return parse_go_body(parser, link_mode);
}

/*
 * Parse await expression
 * await task
 * await(timeout: N) task
 * await all [tasks]
 * await all [tasks] into results
 * await any [tasks]
 * await anySuccess [tasks]
 */
AstNode *xr_parse_await_expr(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_await_expr: NULL parser");
    if (xr_parser_check(parser, TK_TRY)) {
        xr_parser_error_at_current(parser, "write 'await t' to propagate, 'try? await t' for an optional result, or 'try! await t' to assert success");
        return NULL;
    }
    int line = parser->previous.line;  // await keyword already consumed
    int column = parser->previous.column;

    // Check if has timeout parameter await(timeout: N)
    AstNode *timeout = NULL;
    if (xr_parser_check(parser, TK_LPAREN)) {
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);  // Consume '('

        if (xr_parser_check(parser, TK_MOVE) || xr_parser_check_name(parser, "move")) {
            do {
                xr_parser_error_at_current(
                parser,
                "await move is not allowed; await the Task directly because await performs the "
                "required terminal take automatically");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }

        // Expect 'timeout:'
        if (xr_parser_check(parser, TK_NAME)) {
            Token name = parser->current;
            if (name.length == 7 && xr_parser_compare_bytes(parser, name.start, "timeout", 7) == 0) {
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);  // Consume 'timeout'

                if (!xr_parser_match(parser, TK_COLON)) {
                    do {
                        xr_parser_error(parser, "expected ':' after timeout");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return NULL;
                }

                // Parse timeout value (milliseconds)
                do {
                    timeout = xr_parse_expression(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                if (!timeout) {
                    do {
                        xr_parser_error(parser, "expected timeout value expression");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return NULL;
                }
            } else {
                do {
                    xr_parser_error(parser, "expected 'timeout' after await(");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
        } else {
            do {
                xr_parser_error(parser, "expected 'timeout' after await(");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }

        if (!xr_parser_match(parser, TK_RPAREN)) {
            do {
                xr_parser_error(parser, "expected ')' after timeout parameter");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
    }

    // Check if await all / await any / await anySuccess (context keywords)
    bool is_any = false;
    bool is_all = false;
    bool is_any_success = false;
    if (xr_parser_check(parser, TK_NAME)) {
        Token name = parser->current;
        if (name.length == 3 && xr_parser_compare_bytes(parser, name.start, "all", 3) == 0) {
            is_all = true;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);  // Consume 'all'
        } else if (name.length == 3 && xr_parser_compare_bytes(parser, name.start, "any", 3) == 0) {
            is_any = true;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);  // Consume 'any'
        } else if (name.length == 10 && xr_parser_compare_bytes(parser, name.start, "anySuccess", 10) == 0) {
            is_any_success = true;
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);  // Consume 'anySuccess'
        }
    }
    // Parse awaited expression
    AstNode *expr = xr_parse_precedence(parser, PREC_UNARY);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!expr) {
        do {
            xr_parser_error(parser, "expected expression after await");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    AstNode *into = NULL;
    if (is_all && xr_parser_check(parser, TK_NAME)) {
        Token name = parser->current;
        if (name.length == 4 && xr_parser_compare_bytes(parser, name.start, "into", 4) == 0) {
            if (timeout) {
                do {
                    xr_parser_error_at_current(parser, "await all into does not support timeout");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);  // Consume 'into'
            do {
                into = xr_parse_precedence(parser, PREC_UNARY);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            if (!into) {
                do {
                    xr_parser_error(parser, "expected result array expression after 'into'");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return NULL;
            }
        }
    }

    AstNode *node = xr_ast_await_expr(parser->compiler_session, expr, timeout, into, is_any, is_all,
                                      is_any_success, line);
    if (node) node->column = column;
    return node;
}

/*
 * Parse Channel creation: Channel() or Channel(10).
 *
 * Reached from xr_parse_variable's contextual intercept after the
 * `Channel` identifier has been consumed and a `(` is the next token.
 * Producing a dedicated AST_CHANNEL_NEW node (rather than letting the
 * regular call_expr path take over) is what lets compile_channel_new,
 * the shared-variable preregister pass, and the select compiler all
 * recognise channel-typed variables by AST shape alone.
 */
AstNode *xr_parse_channel_new(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_channel_new: NULL parser");
    int line = parser->previous.line;  // `Channel` IDENT already consumed

    // Expect '('
    if (!xr_parser_match(parser, TK_LPAREN)) {
        do {
            xr_parser_error(parser, "expected '(' after Channel");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    // Parse optional buffer size
    AstNode *buffer_size = NULL;
    if (!xr_parser_check(parser, TK_RPAREN)) {
        do {
            buffer_size = xr_parse_expression(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        if (!buffer_size) {
            do {
                xr_parser_error(parser, "expected buffer size expression");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
    }

    // Expect ')'
    if (!xr_parser_match(parser, TK_RPAREN)) {
        do {
            xr_parser_error(parser, "expected ')' to close Channel call");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    return xr_ast_channel_new(parser->compiler_session, buffer_size, line);
}

/*
 * Parse cancelled() expression
 */
AstNode *xr_parse_cancelled_expr(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_cancelled_expr: NULL parser");
    int line = parser->previous.line;  // cancelled keyword already consumed

    // Expect '()'
    if (!xr_parser_match(parser, TK_LPAREN)) {
        do {
            xr_parser_error(parser, "expected '(' after cancelled");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }
    if (!xr_parser_match(parser, TK_RPAREN)) {
        do {
            xr_parser_error(parser, "expected ')' to close cancelled call");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    return xr_ast_cancelled_expr(parser->compiler_session, line);
}

/*
 * Parse defer statement
 * defer { block }
 */
AstNode *xr_parse_defer_statement(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_defer_statement: NULL parser");
    int line = parser->previous.line;  // defer keyword already consumed
    int column = parser->previous.column;

    if (!xr_parser_match(parser, TK_LBRACE)) {
        do {
            xr_parser_error_at_current(
            parser, "expected '{' after defer; deferred cleanup must use `defer { ... }`");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }
    AstNode *body = xr_parse_block(parser);
    if (!xr_parser_healthy(parser) || !body) return NULL;
    AstNode *node = xr_ast_defer_stmt(parser->compiler_session, body, line);
    if (node) node->column = column;
    return node;
}

static bool select_direction_word(Parser *parser, const Token *token) {
    return token->type == TK_NAME &&
        ((token->length == 2 && !xr_parser_compare_bytes(parser, token->start, "to", 2)) ||
         (token->length == 4 && !xr_parser_compare_bytes(parser, token->start, "from", 4)));
}

static bool select_starts_closed_arm(Parser *parser) {
    if (!xr_parser_check_name(parser, "closed")) return false;
    Scanner lookahead;
    if (xr_compile_state_copy(parser->state, &lookahead, &parser->scanner, sizeof(lookahead)) !=
        XR_COMPILE_RESOURCE_OK) return false;
    lookahead.collect_trivia = false;
    Token token = xr_scanner_scan(&lookahead);
    if (select_direction_word(parser, &token)) {
        // Both "closed from rx" and "closed from => ..." are legal if a
        // receive binding is named closed or an endpoint is named from.
        token = xr_scanner_scan(&lookahead);
        return token.type == TK_FAT_ARROW || token.type == TK_ARROW;
    }
    if (token.type != TK_LPAREN && token.type != TK_LBRACKET)
        return token.type != TK_DOT && token.type != TK_QUESTION_DOT &&
            token.type != TK_QUESTION_LBRACKET && token.type != TK_LT;

    // A parenthesized receiver and a call to a function named closed have
    // the same prefix. A top-level direction word selects the send/recv form.
    unsigned depth = 1;
    XrTokenType previous = token.type;
    while (xr_parser_healthy(parser)) {
        token = xr_scanner_scan(&lookahead);
        if (token.type == TK_ERROR || token.type == TK_EOF) break;
        if (!depth && (token.type == TK_FAT_ARROW || token.type == TK_ARROW ||
                       token.type == TK_COMMA || token.type == TK_RBRACE)) break;
        if (!depth && previous != TK_DOT && previous != TK_QUESTION_DOT &&
            select_direction_word(parser, &token)) return false;
        if (token.type == TK_LPAREN || token.type == TK_LBRACKET ||
            token.type == TK_QUESTION_LBRACKET || token.type == TK_LBRACE) ++depth;
        if (token.type == TK_RPAREN || token.type == TK_RBRACKET || token.type == TK_RBRACE) {
            if (!depth) break;
            --depth;
        }
        previous = token.type;
    }
    return true;
}

static AstNode *parse_select_arm(Parser *parser) {
    int line = parser->current.line;
    int column = parser->current.column;
    XrSelectArmKind kind;
    AstNode *channel = NULL, *value = NULL;
    const char *name = NULL;
    const char *arrow_error = "expected '=>' after channel";
    if (xr_parser_match(parser, TK_UNDERSCORE)) {
        kind = XR_SELECT_DEFAULT;
        arrow_error = "expected '=>' after _";
    } else if (select_starts_closed_arm(parser)) {
        kind = XR_SELECT_CLOSED;
        xr_parser_advance(parser);
        if (xr_parser_check_value_arrow(parser) || xr_parser_check(parser, TK_RBRACE)) {
            xr_parser_error_at_current(parser, "expected a channel after 'closed'");
            return NULL;
        }
    } else {
        AstNode *head = xr_parse_precedence(parser, PREC_CALL);
        if (!head || !xr_parser_healthy(parser)) return NULL;
        if (xr_parser_check_name(parser, "from")) {
            if (head->type != AST_VARIABLE) {
                xr_parser_error(parser, "expected variable name before 'from'");
                return NULL;
            }
            kind = XR_SELECT_RECV;
            name = head->as.variable.name;
            xr_parser_advance(parser);
        } else if (xr_parser_check_name(parser, "to")) {
            kind = XR_SELECT_SEND;
            value = head;
            xr_parser_advance(parser);
        } else if (head->type == AST_VARIABLE &&
                   !xr_parser_compare_string(parser, head->as.variable.name, "after")) {
            kind = XR_SELECT_TIMEOUT;
            if (xr_parser_check_value_arrow(parser)) {
                xr_parser_error(parser, "after requires timeout expression, format: after 1000 => ...");
                return NULL;
            }
            value = xr_parse_precedence(parser, PREC_CALL);
            if (!value) return NULL;
            arrow_error = "expected '=>' after timeout expression";
        } else {
            xr_parser_error(parser, "expected 'from', 'to', 'closed' or 'after' in select case");
            return NULL;
        }
    }

    if (!xr_parser_healthy(parser)) return NULL;
    if (kind == XR_SELECT_RECV || kind == XR_SELECT_SEND || kind == XR_SELECT_CLOSED) {
        int saved_depth = parser->select_operand_depth;
        parser->select_operand_depth = parser->recursion_depth + 1;
        channel = xr_parse_precedence(parser, PREC_CALL);
        parser->select_operand_depth = saved_depth;
        if (!channel || !xr_parser_healthy(parser)) return NULL;
    }
    if (!xr_parser_match_arrow(parser, true)) {
        xr_parser_error_at_current(parser, arrow_error);
        return NULL;
    }
    AstNode *body = xr_parser_match(parser, TK_LBRACE) ? xr_parse_block(parser) : xr_parse_unvalued(parser);
    if (!body || !xr_parser_healthy(parser)) return NULL;
    AstNode *arm = xr_ast_select_case(parser->compiler_session, name, channel, value, body, kind, line);
    if (arm) arm->column = column;
    return arm;
}

/* Parse an ordered list of channel, closed, timeout and fallback arms. */
AstNode *xr_parse_select_statement(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    int line = parser->previous.line;
    int column = parser->previous.column;
    if (!xr_parser_match(parser, TK_LBRACE)) {
        xr_parser_error_at_current(parser, "expected '{' after select");
        return NULL;
    }
    AstNode **cases = NULL;
    int case_count = 0, case_capacity = 0;
    while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RBRACE) &&
           !xr_parser_check(parser, TK_EOF)) {
        AstNode *arm = parse_select_arm(parser);
        if (!arm) return NULL;
        XR_PARSE_PUSH(parser, cases, case_count, case_capacity, arm);
        if (!xr_parser_healthy(parser)) return NULL;
        // Optional comma separator
        do {
            xr_parser_match(parser, TK_COMMA);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    // Expect '}'
    if (!xr_parser_match(parser, TK_RBRACE)) {
        do {
            xr_parser_error(parser, "expected '}' to close select block");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    AstNode *result = xr_ast_select_stmt(parser->compiler_session, cases, case_count, line);
    if (!xr_parser_healthy(parser)) return NULL;
    result->column = column;
    return result;
}

/*
 * Parse scope block
 * scope { ... }
 * scope(isolated) { ... }
 */
static AstNode *parse_scope_body(Parser *parser, uint8_t scope_mode) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_scope_body: NULL parser");
    int line = parser->previous.line;  // scope keyword already consumed
    int column = parser->previous.column;

    if (xr_parser_match(parser, TK_LPAREN)) {
        if (!xr_parser_check_name(parser, "isolated")) {
            xr_parser_error_at_current(parser, "scope accepts only the isolated option");
            return NULL;
        }
        xr_parser_advance(parser);
        xr_parser_consume(parser, TK_RPAREN, "expected ')' after scope(isolated)");
        if (!xr_parser_healthy(parser)) return NULL;
        scope_mode = XR_SOURCE_SCOPE_ISOLATED;
    }

    // Expect '{'
    if (!xr_parser_match(parser, TK_LBRACE)) {
        do {
            xr_parser_error(parser, "expected '{' after scope");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    // Parse block content
    AstNode *body = xr_parse_block(parser);
    if (!xr_parser_healthy(parser)) return NULL;

    AstNode *node = xr_ast_scope_block(parser->compiler_session, body, scope_mode, line);
    if (!xr_parser_healthy(parser)) return NULL;
    node->column = column;
    if (body) {
        node->end_line = body->end_line;
        node->end_column = body->end_column;
    }
    return node;
}

/* Entries are `key: value`, `module.key: value` or `...snapshot`; a trailing
 * comma is allowed and the list may span lines. */
static bool parse_provide_entry(Parser *parser, ProvideBinding *binding) {
    if (xr_parser_match(parser, TK_DOT_DOT_DOT)) {
        AstNode *value = xr_parse_expression(parser);
        if (!value || !xr_parser_healthy(parser)) return false;
        *binding = (ProvideBinding){NULL, value};
        return true;
    }
    Token key_token = parser->current;
    if (!xr_parser_match(parser, TK_NAME)) {
        xr_parser_error_at_current(parser, "expected a ContextKey name or '...' in provide");
        return false;
    }
    char *name = xr_parser_token_string(parser, &key_token);
    if (!name) return false;
    AstNode *key = xr_ast_variable(parser->compiler_session, name, key_token.line);
    if (!key) return false;
    key->column = key_token.column;
    if (xr_parser_match(parser, TK_DOT)) {
        Token member_token = parser->current;
        if (!xr_parser_match(parser, TK_NAME)) {
            xr_parser_error_at_current(parser, "expected a ContextKey name after '.'");
            return false;
        }
        char *member = xr_parser_token_string(parser, &member_token);
        if (!member) return false;
        AstNode *object = key;
        key = xr_ast_member_access(parser->compiler_session, object, member, member_token.line);
        if (!key) return false;
        key->column = member_token.column;
    }
    if (!xr_parser_match(parser, TK_COLON)) {
        xr_parser_error_at_current(parser, "expected ':' after ContextKey name");
        return false;
    }
    AstNode *value = xr_parse_expression(parser);
    if (!value || !xr_parser_healthy(parser)) return false;
    *binding = (ProvideBinding){key, value};
    return true;
}

XR_FUNC AstNode *xr_parse_provide_block(Parser *parser) {
    int line = parser->current.line, column = parser->current.column;
    xr_parser_advance(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!xr_parser_match(parser, TK_LPAREN)) {
        xr_parser_error_at_current(parser, "expected '(' after provide");
        return NULL;
    }
    if (xr_parser_check(parser, TK_RPAREN)) {
        xr_parser_error_at_current(parser, "provide needs at least one binding");
        return NULL;
    }
    ProvideBinding *bindings = NULL;
    int count = 0, capacity = 0;
    do {
        if (!xr_parser_healthy(parser)) return NULL;
        if (count && xr_parser_check(parser, TK_RPAREN)) break;
        ProvideBinding binding;
        if (!parse_provide_entry(parser, &binding)) return NULL;
        XR_PARSE_PUSH(parser, bindings, count, capacity, binding);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));
    if (!xr_parser_healthy(parser)) return NULL;
    if (!xr_parser_match(parser, TK_RPAREN)) {
        xr_parser_error_at_current(parser, "expected ')' after provide bindings");
        return NULL;
    }
    if (!xr_parser_match(parser, TK_LBRACE)) {
        xr_parser_error_at_current(parser, "expected '{' after provide bindings");
        return NULL;
    }
    AstNode *body = xr_parse_block(parser);
    if (!body || !xr_parser_healthy(parser)) return NULL;
    AstNode *node = xr_ast_provide_block(parser->compiler_session, bindings, count, body, line);
    if (node) node->column = column;
    return node;
}

AstNode *xr_parse_scope_block(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    return parse_scope_body(parser, XR_SOURCE_SCOPE_NORMAL);
}

/*
 * Parse move expression: move var
 * Explicit ownership transfer for go/ch.send arguments.
 */
AstNode *xr_parse_move_expr(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_move_expr: NULL parser");
    int line = parser->previous.line;
    int column = parser->previous.column;
    Token moved = parser->current;

    // Parse the expression after 'move' (must be a variable)
    AstNode *expr = xr_parse_precedence(parser, PREC_UNARY);
    if (!xr_parser_healthy(parser)) return NULL;
    if (!expr) {
        do {
            xr_parser_error(parser, "expected expression after 'move'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    if (expr->type != AST_VARIABLE) {
        do {
            xr_parser_error_coded_note(parser, &moved, XR_ERR_ANALYZE_MOVE_CAPABILITY,
                "`move` takes a whole variable; for a part of a value use `copy`, or `exchange` to leave another value there", NULL);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    return xr_ast_move_expr(parser->compiler_session, expr, line, column);
}

/*
 * Parse unsafe expression: unsafe { stmt* }
 *
 * The braces delimit a statement block whose trailing expression (if any)
 * becomes the value of the unsafe expression. The wrapper is semantically
 * transparent — it only marks a region where the analyzer permits extern calls,
 * unsafe fn calls and raw-pointer dereference. Used both as a value (var r = unsafe { sqrt(2.0) }
 * — a single trailing expression) and as a statement block executed for effect
 * (unsafe { p[0] = 1; p[1] = 2; free(p) }).
 */
AstNode *xr_parse_unsafe_expr(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_unsafe_expr: NULL parser");
    int line = parser->previous.line;
    int column = parser->previous.column;

    if (xr_parser_check(parser, TK_FN) || xr_parser_check_modified_fn(parser)) {
        xr_parser_error_at_previous(parser, "unsafe fn declares a module function or a method, not a local function or a function value");
        return NULL;
    }
    do {
        xr_parser_consume(parser, TK_LBRACE, "expected '{' after 'unsafe'");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    /* xr_parse_block assumes the '{' was already consumed and consumes the
     * matching '}'. The body is an AST_BLOCK; the analyzer/lowerer treat its
     * trailing expression statement as the unsafe expression's value. */
    bool saved_observed = parser->expr_value_observed;
    parser->expr_value_observed = true;
    AstNode *body = xr_parse_block(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    parser->expr_value_observed = saved_observed;
    if (!body) {
        do {
            xr_parser_error(parser, "expected statements inside 'unsafe { }'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return NULL;
    }

    return xr_ast_unsafe_expr(parser->compiler_session, body, line, column);
}
