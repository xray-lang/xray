/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_tokens.c - Read the tokens of a text and compare two texts
 *
 * KEY CONCEPT:
 *   The formatted text has the tokens of the source, in the same order and
 *   with the same spelling. Three things may differ, and nothing else:
 *
 *     - commas and semicolons, which the formatter adds and removes;
 *     - a function that is written as an arrow: `fn(x) { return e }`,
 *       `(x) => e` and `x => { return e }` all become `x => e`;
 *     - a quoted block may have another margin and number of quotes.
 *
 *   A result with any other difference is refused, so a construct that an
 *   emitter does not know, or writes in another way, cannot change a file.
 */

#include "xfmt_internal.h"
#include <string.h>

/* === Reading a text === */

static bool grow_array(XrFmtContext *ctx, void **memory, int *capacity, int count, size_t size) {
    if (!xfmt_healthy(ctx)) return false;
    if (count < *capacity) return true;
    int next = *capacity ? *capacity * 2 : 64;
    if (*capacity > INT32_MAX / 2 || (size_t) next > SIZE_MAX / size) {
        xfmt_fail(ctx, XR_COMPILE_RESOURCE_OVERFLOW);
        return false;
    }
    if (xr_compile_state_resize(ctx->state, memory, (size_t) next * size) != XR_COMPILE_RESOURCE_OK)
        return false;
    *capacity = next;
    return true;
}

XR_FUNC int xfmt_count_breaks(const char *text, int length) {
    int breaks = 0;
    for (int i = 0; i < length; ++i)
        if (text[i] == '\n') ++breaks;
    return breaks;
}

/* Something begins on `line`: a comment run before it is now complete. */
static bool begins_line(XfmtText *text, int line) {
    bool begins = line > text->end_line;
    if (begins && text->run_count && text->runs[text->run_count - 1].next == text->token_count)
        text->runs[text->run_count - 1].ends_line = true;
    return begins;
}

static void read_comments(XrFmtContext *ctx, XfmtText *text, XrTrivia *trivia) {
    for (; trivia && xfmt_healthy(ctx); trivia = trivia->next) {
        bool own_line = begins_line(text, trivia->line);
        XfmtRun *last = text->run_count ? &text->runs[text->run_count - 1] : NULL;
        void *memory = text->comments;
        if (!grow_array(ctx, &memory, &text->comment_capacity, text->comment_count,
                        sizeof(*text->comments))) return;
        text->comments = memory;
        text->comments[text->comment_count++] = trivia;
        text->end_line = trivia->line + xfmt_count_breaks(trivia->start, trivia->length);
        if (last && last->next == text->token_count && !own_line) {
            ++last->count;
            continue;
        }
        memory = text->runs;
        if (!grow_array(ctx, &memory, &text->run_capacity, text->run_count, sizeof(*text->runs))) return;
        text->runs = memory;
        text->runs[text->run_count++] = (XfmtRun){
            .first = text->comment_count - 1, .count = 1, .next = text->token_count, .own_line = own_line};
    }
}

static void read_token(XrFmtContext *ctx, XfmtText *text, const XfmtToken *token) {
    (void) begins_line(text, token->line);
    void *memory = text->tokens;
    if (!grow_array(ctx, &memory, &text->token_capacity, text->token_count, sizeof(*text->tokens))) return;
    text->tokens = memory;
    XfmtToken *added = &text->tokens[text->token_count++];
    *added = *token;
    added->peer = added->close = -1;
    added->end_line = text->end_line = token->line + xfmt_count_breaks(token->text, token->length);
}

/* `>>`, `>=` and `??` can be the ends of two types or of a type and what
 * follows it, and white space between them is layout. */
static bool joins_marks(const Token *token) {
    return token->type == TK_RSHIFT || token->type == TK_GE || token->type == TK_RSHIFT_ASSIGN ||
           token->type == TK_NULLISH_COALESCE;
}
static int mark_type(char mark) {
    return mark == '>' ? TK_GT : mark == '=' ? TK_ASSIGN : TK_QUESTION;
}

static void read_template(XrFmtContext *ctx, XfmtText *text, const Scanner *scanner, const Token *token);

static void read_lexed(XrFmtContext *ctx, XfmtText *text, const Scanner *scanner, const Token *token) {
    if (token->type == TK_TEMPLATE_STRING || token->type == TK_RAW_TEMPLATE_STRING)
        read_template(ctx, text, scanner, token);
    else if (joins_marks(token))
        for (int i = 0; i < token->length; ++i)
            read_token(ctx, text, &(XfmtToken){.text = token->start + i, .length = 1, .line = token->line,
                                               .type = mark_type(token->start[i])});
    else
        read_token(ctx, text, &(XfmtToken){.text = token->start, .length = token->length,
                                           .type = token->type, .line = token->line});
    read_comments(ctx, text, token->trailing_trivia);
}

/* Reads the code of one interpolation and returns its closing brace. */
static const char *read_interpolation(XrFmtContext *ctx, XfmtText *text, Scanner *scanner, int *line) {
    for (int depth = 0; xfmt_healthy(ctx);) {
        Token token = xr_scanner_scan(scanner);
        if (!xfmt_healthy(ctx)) return NULL;
        read_comments(ctx, text, token.leading_trivia);
        if (token.type == TK_EOF || token.type == TK_ERROR) break;
        if (token.type == TK_RBRACE && depth-- == 0) {
            *line = token.line;
            return token.start;
        }
        if (token.type == TK_LBRACE) ++depth;
        read_lexed(ctx, text, scanner, &token);
    }
    text->broken = true;
    return NULL;
}

static void read_template(XrFmtContext *ctx, XfmtText *text, const Scanner *scanner, const Token *token) {
    const char *piece = token->start, *end = token->start + token->length;
    const char *at = piece + token->prefix_length + token->quote_count;
    int line = token->line;
    int type = TEMPLATE_HEAD;
    while (xfmt_healthy(ctx) && at + 1 < end) {
        if (token->escape_mode == XR_LITERAL_ESCAPED && *at == '\\') {
            at += 2;
            continue;
        }
        if (at[0] != '$' || at[1] != '{') {
            ++at;
            continue;
        }
        at += 2;
        read_token(ctx, text, &(XfmtToken){.text = piece, .length = (int) (at - piece),
                                           .type = type, .line = line});
        Scanner inner;
        if (xr_compile_state_copy(ctx->state, &inner, scanner, sizeof(inner)) != XR_COMPILE_RESOURCE_OK) return;
        inner.start = inner.current = inner.line_start = at;
        inner.end = end;
        inner.line = text->end_line;
        inner.pending_trivia = inner.trivia_tail = NULL;
        inner.pending_error = NULL;
        at = read_interpolation(ctx, text, &inner, &line);
        if (!at) return;
        piece = at++;
        type = TEMPLATE_MIDDLE;
    }
    read_token(ctx, text, &(XfmtToken){.text = piece, .length = (int) (end - piece),
                                       .type = TEMPLATE_TAIL, .line = line});
}

XR_FUNC bool xfmt_opens_group(int type) {
    return type == TK_LPAREN || type == TK_LBRACKET || type == TK_QUESTION_LBRACKET || type == TK_LBRACE;
}
XR_FUNC bool xfmt_closes_group(int type) {
    return type == TK_RPAREN || type == TK_RBRACKET || type == TK_RBRACE;
}

/* While a bracket is open, its `close` leads to the open one around it. */
static void close_groups(XfmtText *text) {
    int open = -1;
    for (int i = 0; i < text->token_count; ++i) {
        XfmtToken *token = &text->tokens[i];
        if (xfmt_opens_group(token->type)) {
            token->close = open;
            open = i;
        } else if (xfmt_closes_group(token->type) && open >= 0) {
            int outer = text->tokens[open].close;
            text->tokens[open].close = i;
            open = outer;
        }
    }
    while (open >= 0) {
        int outer = text->tokens[open].close;
        text->tokens[open].close = -1;
        open = outer;
    }
}

XR_FUNC void xfmt_read_text(XrFmtContext *ctx, XrArena *arena, const char *input, XfmtText *text) {
    Scanner scanner = {0};
    if (xr_compile_scanner_open_source(&scanner, ctx->state, arena, input, true, NULL) != XR_COMPILE_RESOURCE_OK)
        return;
    while (xfmt_healthy(ctx)) {
        Token token = xr_scanner_scan(&scanner);
        if (!xfmt_healthy(ctx)) return;
        read_comments(ctx, text, token.leading_trivia);
        if (token.type == TK_ERROR) text->broken = true;
        if (token.type == TK_EOF || token.type == TK_ERROR || text->broken) break;
        read_lexed(ctx, text, &scanner, &token);
    }
    (void) begins_line(text, INT32_MAX);
    close_groups(text);
}

XR_FUNC void xfmt_free_text(XfmtText *text) {
    xr_compile_state_free(text->tokens);
    xr_compile_state_free(text->runs);
    xr_compile_state_free(text->comments);
}

/* === Comparing two texts === */

XR_FUNC bool xfmt_is_separator(const XfmtToken *token) {
    return token->type == TK_COMMA || token->type == TK_SEMICOLON;
}

typedef struct XfmtPairing {
    XfmtText *source, *result;
    uint8_t *source_marks, *result_marks;
    int source_at, result_at;
} XfmtPairing;

enum {
    MARK_ALONE = 1,    /* the token has no partner */
    MARK_ARROW = 2     /* the result has an arrow before the partner of this token */
};

XR_FUNC bool xfmt_block_lines(const XfmtToken *token, XfmtLines *lines) {
    *lines = (XfmtLines){.at = token->text, .end = token->text + token->length};
    if (token->type != TEMPLATE_MIDDLE && token->type != TEMPLATE_TAIL) {
        for (; *lines->at != '"'; ++lines->at) ++lines->prefix;
        for (; *lines->at == '"'; ++lines->at) ++lines->quotes;
        if (lines->quotes < 3) return false;
    }
    if (token->type != TEMPLATE_HEAD && token->type != TEMPLATE_MIDDLE)
        while (lines->end > lines->at && lines->end[-1] == '"') --lines->end;
    return true;
}

/* Two spellings of one quoted block: the lines are equal after a margin that
 * every line of one of them has more than the other. A line of blanks only
 * needs a line of blanks, or an empty one, on the other side. */
static bool same_block(const XfmtToken *a, const XfmtToken *b) {
    XfmtLines a_lines = {0}, b_lines = {0};
    if (!xfmt_block_lines(a, &a_lines) || !xfmt_block_lines(b, &b_lines) || a_lines.prefix != b_lines.prefix)
        return false;
    const char *a_at = a_lines.at, *a_end = a_lines.end, *b_at = b_lines.at, *b_end = b_lines.end;
    bool known = false;
    ptrdiff_t margin = 0;
    for (;;) {
        if (a_at + 1 < a_end && a_at[0] == '\r' && a_at[1] == '\n') ++a_at;
        if (b_at + 1 < b_end && b_at[0] == '\r' && b_at[1] == '\n') ++b_at;
        if (a_at == a_end || b_at == b_end) return a_at == a_end && b_at == b_end;
        if (*a_at != *b_at) return false;
        bool line_ends = *a_at == '\n';
        ++a_at;
        ++b_at;
        if (!line_ends) continue;
        const char *a_line = a_at, *b_line = b_at;
        while (a_at < a_end && (*a_at == ' ' || *a_at == '\t')) ++a_at;
        while (b_at < b_end && (*b_at == ' ' || *b_at == '\t')) ++b_at;
        if (a_at < a_end && (*a_at == '\n' || *a_at == '\r')) continue;
        ptrdiff_t moved = (a_at - a_line) - (b_at - b_line);
        if (known && moved != margin) return false;
        known = true;
        margin = moved;
    }
}

static bool same_token(const XfmtToken *a, const XfmtToken *b) {
    if (a->type != b->type) return false;
    if (a->length == b->length && !memcmp(a->text, b->text, (size_t) a->length)) return true;
    return a->end_line > a->line && b->end_line > b->line && same_block(a, b);
}

/* The source has `(name) =>` where the result has `name =>`. */
static bool drops_parentheses(XfmtPairing *p, const XfmtToken *here, const XfmtToken *there) {
    int close = here->close;
    if (here->type != TK_LPAREN || there->type != TK_NAME || close < 0 ||
        close + 1 >= p->source->token_count || p->source->tokens[close + 1].type != TK_FAT_ARROW) return false;
    p->source_marks[p->source_at] |= MARK_ALONE;
    p->source_marks[close] |= MARK_ALONE;
    return true;
}

/* The source has `fn(...) {` where the result has `(...) => {`. */
static bool turns_into_arrow(XfmtPairing *p, const XfmtToken *here, const XfmtToken *there) {
    int open = p->source_at + 1;
    if (here->type != TK_FN || open >= p->source->token_count || p->source->tokens[open].type != TK_LPAREN) return false;
    int body = p->source->tokens[open].close + 1;
    if (body <= open || body >= p->source->token_count || p->source->tokens[body].type != TK_LBRACE) return false;
    p->source_marks[p->source_at] |= MARK_ALONE;
    p->source_marks[body] |= MARK_ARROW;
    if (there->type == TK_LPAREN) return true;
    p->source_marks[open] |= MARK_ALONE;
    p->source_marks[body - 1] |= MARK_ALONE;
    return true;
}

/* The source has `{ return value }` behind an arrow that in the result stands
 * before the value. A map literal gets parentheses there. */
static bool drops_return(XfmtPairing *p, const XfmtToken *here, const XfmtToken *there) {
    const XfmtToken *tokens = p->source->tokens;
    int at = p->source_at;
    if (here->type != TK_LBRACE || here->close < at + 2 || tokens[at + 1].type != TK_RETURN || !p->result_at ||
        p->result->tokens[p->result_at - 1].type != TK_FAT_ARROW) return false;
    p->source_marks[at] |= MARK_ALONE;
    p->source_marks[at + 1] |= MARK_ALONE;
    p->source_marks[here->close] |= MARK_ALONE;
    if (tokens[at + 2].type == TK_LBRACE && there->type == TK_LPAREN && there->close >= 0) {
        p->result_marks[p->result_at] |= MARK_ALONE;
        p->result_marks[there->close] |= MARK_ALONE;
    }
    return true;
}

static int next_partner(const XfmtText *text, const uint8_t *marks, int at) {
    while (at < text->token_count && (marks[at] == MARK_ALONE || xfmt_is_separator(&text->tokens[at]))) ++at;
    return at;
}

/* Takes one step and returns false at a difference that has no reason. */
static bool pair_next(XfmtPairing *p) {
    if (p->source_at == p->source->token_count || p->result_at == p->result->token_count) return false;
    XfmtToken *here = &p->source->tokens[p->source_at], *there = &p->result->tokens[p->result_at];
    if (p->source_marks[p->source_at] & MARK_ARROW) {
        p->source_marks[p->source_at] &= (uint8_t) ~MARK_ARROW;
        ++p->result_at;
        return there->type == TK_FAT_ARROW;
    }
    if (!same_token(here, there))
        return drops_parentheses(p, here, there) || turns_into_arrow(p, here, there) || drops_return(p, here, there);
    here->peer = p->result_at++;
    there->peer = p->source_at++;
    return true;
}

XR_FUNC void xfmt_pair_texts(XrFmtContext *ctx, XfmtText *source, XfmtText *result) {
    XfmtPairing p = {.source = source, .result = result};
    p.source_marks = xfmt_alloc_array(ctx, (size_t) source->token_count + 1, 1);
    p.result_marks = xfmt_alloc_array(ctx, (size_t) result->token_count + 1, 1);
    bool same = xfmt_healthy(ctx);
    if (same) {
        memset(p.source_marks, 0, (size_t) source->token_count + 1);
        memset(p.result_marks, 0, (size_t) result->token_count + 1);
    }
    while (same) {
        p.source_at = next_partner(source, p.source_marks, p.source_at);
        p.result_at = next_partner(result, p.result_marks, p.result_at);
        if (p.source_at == source->token_count && p.result_at == result->token_count) break;
        same = pair_next(&p);
    }
    if (!same || source->broken || result->broken) {
        int at = p.source_at < source->token_count ? p.source_at : source->token_count - 1;
        xfmt_refuse(ctx, XR_FMT_CODE_DIFFERS, at >= 0 ? source->tokens[at].line : 1);
    }
    xr_compile_state_free(p.source_marks);
    xr_compile_state_free(p.result_marks);
}
