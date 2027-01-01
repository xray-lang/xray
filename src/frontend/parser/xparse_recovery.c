/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_recovery.c - Read a text that is still being written
 *
 * KEY CONCEPT:
 *   An editor asks about names while some statement is unfinished. The parser
 *   then leaves out the innermost statement, member or arm with the mistake and
 *   reads the top-level statement again, so the tree has only complete nodes.
 *   How far such a part reaches, and where a block ends that lacks its `}`,
 *   follows from the indentation: the brackets are what is wrong.
 *   An ordinary parse takes no part in this.
 */
#include "xparse_internal.h"

/* After so many mistakes in one top-level statement, all of it is left out. */
enum { RECOVERY_ROUNDS = 64 };

struct XrParserRecovery {
    XrSourceGaps gaps;
    int capacity;
    const char *statement;  /* the first token of the top-level statement, */
    const XrTypeAlias *aliases; /* what was defined before it, */
    int rounds;             /* and how often it was read */
};

/* ========== Lines ========== */

static const char *line_start(const Parser *parser, const char *at) {
    while (at > parser->scanner.source && at[-1] != '\n') --at;
    return at;
}
static const char *first_text(const Parser *parser, const char *at) {
    while (at < parser->scanner.end && (*at == ' ' || *at == '\t' || *at == '\r')) ++at;
    return at;
}
static XrParserItem item_at(const Parser *parser, const Token *token, bool listed) {
    const char *line = line_start(parser, token->start);
    return (XrParserItem){token->start, token->line, (int) (first_text(parser, line) - line) + 1, listed};
}
static bool begins_line(const Parser *parser, const Token *token) {
    return first_text(parser, line_start(parser, token->start)) == token->start;
}

/* ========== Items ========== */

/* Whether the item before this one went on into the line of this one, as the
 * type of `half:` does into `links: i64` below it. A mistake here is its fault. */
static bool took_the_line(const Parser *parser, const XrParserItem *before, const XrParserItem *item) {
    const char *first = first_text(parser, line_start(parser, item->start));
    return item->line > before->line && first < item->start && item->indent <= before->indent &&
        !strchr("{}()[]", *first);
}
XR_FUNC void xr_parser_begin_item(Parser *parser, const XrParserItem *holder, bool listed) {
    if (!parser->recovery || parser->failed_line) return;
    const XrParserItem item = item_at(parser, &parser->current, listed);
    if (parser->item.start == holder->start || !took_the_line(parser, &parser->item, &item)) parser->item = item;
    /* What stands no deeper than the head of a block is not in the block. */
    if (!parser->unclosed && parser->item.indent <= holder->indent && parser->item.line > holder->line &&
        begins_line(parser, &parser->current)) parser->unclosed = parser->current.start;
}
XR_FUNC void xr_parser_end_items(Parser *parser, const XrParserItem *holder) {
    if (!parser->recovery || parser->failed_line) return;
    const Token *at = &parser->current;
    if (!parser->unclosed && at->length && begins_line(parser, at) && item_at(parser, at, false).indent < holder->indent)
        parser->unclosed = at->start;
    if (!parser->unclosed && at->type == TK_EOF) parser->unclosed = at->start;
    parser->item = *holder;
}

/* `p.` at the end of a line is a name that is still to come, and not the word
 * that the next statement begins with. */
XR_FUNC void xr_parser_note_open_dot(Parser *parser) {
    const Token *at = &parser->current;
    const bool dot = parser->previous.type == TK_DOT || parser->previous.type == TK_QUESTION_DOT;
    if (dot && !parser->failed_line && at->length && begins_line(parser, at) &&
        item_at(parser, at, false).indent <= parser->item.indent)
        xr_parser_error_at_previous(parser, "a name is missing");
}
/* A top-level statement ends where the next one begins, or its last line has
 * been the one of the next statement. */
XR_FUNC void xr_parser_note_taken_line(Parser *parser) {
    const XrParserItem next = item_at(parser, &parser->current, false);
    if (!parser->failed_line && parser->current.length && took_the_line(parser, &parser->item, &next))
        xr_parser_error_at_current(parser, "the statement before this one is not finished");
}

/* ========== How far an item reaches ========== */

/* The place on the line of the item that ends it, or NULL: a closing bracket
 * of something around it, or the separator, which goes with the item. */
static const char *item_end_on_line(const Parser *parser, const XrParserItem *item) {
    static const XrSourceGaps none = {0};
    Scanner scanner = parser->scanner;
    scanner.current = item->start;
    scanner.line = item->line;
    scanner.line_start = line_start(parser, item->start);
    scanner.pending_error = NULL;
    scanner.gaps = &none;
    uint64_t braces = 0; /* one bit for each open bracket, set for `{` */
    int depth = 0;
    for (bool first = true; xr_parser_healthy(parser); first = false) {
        const Token token = xr_scanner_scan(&scanner);
        if (token.type == TK_EOF) return token.start;
        if (token.line != item->line || token.type == TK_ERROR) return NULL;
        switch (token.type) {
        case TK_LPAREN: case TK_LBRACKET: case TK_LBRACE:
            if (depth == 64) return NULL;
            braces = (braces << 1) | (token.type == TK_LBRACE);
            ++depth;
            break;
        case TK_RBRACE: /* ends everything that is open within its braces */
            while (depth && !(braces & 1)) { braces >>= 1; --depth; }
            if (!depth && !first) return token.start;
            braces >>= 1;
            depth -= depth > 0;
            break;
        case TK_RPAREN: case TK_RBRACKET:
            if (!depth && !first) return token.start;
            if (braces & 1) break;
            braces >>= 1;
            depth -= depth > 0;
            break;
        case TK_SEMICOLON: if (!depth) return token.start + token.length; break;
        case TK_COMMA: if (!depth && item->listed) return token.start + token.length; break;
        default: break;
        }
    }
    return NULL;
}
/* Lines that stand deeper belong to the item, and so does a bracket below its
 * first text. Whole lines count, as an open string hides all tokens after it. */
static const char *item_end(const Parser *parser, const XrParserItem *item) {
    const char *end = parser->scanner.end, *at = item_end_on_line(parser, item);
    if (at) return at;
    at = item->start;
    for (;;) {
        while (at < end && *at != '\n') ++at;
        if (at == end) return end;
        const char *line = ++at;
        at = first_text(parser, line);
        if (at == end || *at == '\n' || (*at == '/' && at + 1 < end && at[1] == '/')) continue;
        const int indent = (int) (at - line) + 1;
        if (indent > item->indent) continue;
        if (indent < item->indent || !strchr("{}()[]", *at)) return at;
    }
}

/* ========== Gaps ========== */

static void leave_gap(Parser *parser, const char *start, const char *end) {
    struct XrParserRecovery *recovery = parser->recovery;
    XrSourceGaps *gaps = &recovery->gaps;
    int kept = gaps->first;
    for (int i = gaps->first; i < gaps->count; ++i) {
        XrSourceGap *gap = &gaps->rows[i];
        if (start == end && gap->start == start && gap->end == start) {
            ++gap->braces;
            return;
        }
        /* A larger part holds smaller ones, and blocks that end with it. */
        if (start != end && gap->start >= start && gap->end <= end) continue;
        gaps->rows[kept++] = *gap;
    }
    gaps->count = kept;
    const XrSourceGap gap = {start, end, start == end};
    XR_PARSE_PUSH(parser, gaps->rows, gaps->count, recovery->capacity, gap);
}
XR_FUNC bool xr_parser_recovery_open(Parser *parser) {
    parser->recovery = ast_alloc(parser->compiler_session, sizeof(*parser->recovery));
    if (!parser->recovery) return false;
    *parser->recovery = (struct XrParserRecovery){0};
    parser->scanner.gaps = &parser->recovery->gaps;
    return true;
}
XR_FUNC void xr_parser_begin_statement(Parser *parser) {
    struct XrParserRecovery *recovery = parser->recovery;
    if (!recovery) return;
    parser->unclosed = NULL;
    parser->item = item_at(parser, &parser->current, false);
    if (recovery->statement == parser->current.start) return;
    recovery->statement = parser->current.start;
    recovery->aliases = xr_type_scope_last(parser->type_scope);
    recovery->gaps.first = recovery->gaps.count;
    recovery->rounds = 0;
}
XR_FUNC void xr_parser_read_again(Parser *parser, const Parser *begin) {
    struct XrParserRecovery *recovery = parser->recovery;
    const XrParserItem item = ++recovery->rounds < RECOVERY_ROUNDS ? parser->item : begin->item;
    const char *unclosed = recovery->rounds < RECOVERY_ROUNDS ? parser->unclosed : NULL;
    *parser = *begin;
    xr_type_scope_forget(parser->type_scope, recovery->aliases);
    if (parser->current.type != TK_RBRACE || parser->current.length) {
        leave_gap(parser, unclosed ? unclosed : item.start, unclosed ? unclosed : item_end(parser, &item));
        Scanner *scanner = &parser->scanner; /* Back in front of the first token. */
        scanner->current = scanner->start;
        scanner->line = scanner->start_line;
        scanner->line_start = scanner->start_line_start;
        scanner->pending_error = NULL;
    } /* Otherwise a supplied `}` was one too many; go on behind it. */
    if (xr_parser_healthy(parser)) parser->current = xr_scanner_scan(&parser->scanner);
}

/* ========== What was left out ========== */

static int compare_gaps(const void *left, const void *right) {
    const XrSourceGap *a = left, *b = right;
    return (a->start > b->start) - (a->start < b->start);
}
/* Counts the lines up to AT. */
static XrNameSpan place_of(const char **seen, const char **line, int *number, const char *at) {
    for (; *seen < at; ++*seen) {
        if (**seen != '\n') continue;
        ++*number;
        *line = *seen + 1;
    }
    return (XrNameSpan){*number, (int) (at - *line) + 1};
}
XR_FUNC void xr_parser_list_unread(Parser *parser, ProgramNode *program) {
    const XrSourceGaps *gaps = parser->recovery ? &parser->recovery->gaps : NULL;
    if (!gaps || !gaps->count) return;
    XrUnreadText *rows = ast_alloc_array(parser->compiler_session, sizeof(*rows), (size_t) gaps->count);
    if (!rows) return;
    qsort(gaps->rows, (size_t) gaps->count, sizeof(*gaps->rows), compare_gaps);
    const char *seen = parser->scanner.source, *line = seen;
    int number = 1, count = 0;
    for (int i = 0; i < gaps->count; ++i) {
        const XrSourceGap *gap = &gaps->rows[i];
        if (gap->end == gap->start) continue;
        const XrNameSpan start = place_of(&seen, &line, &number, gap->start);
        const XrNameSpan end = place_of(&seen, &line, &number, gap->end);
        rows[count++] = (XrUnreadText){start.line, start.column, end.line, end.column};
    }
    program->unread = rows;
    program->unread_count = count;
}
