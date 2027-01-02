/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_literal.c - Literals with the text of the source
 *
 * See xfmt_literal.h for the rationale.
 */

#include "xfmt_literal.h"

static bool is_literal(const XfmtToken *token) {
    switch (token->type) {
        case TK_LITERAL_INT: case TK_LITERAL_FLOAT: case TK_LITERAL_DURATION:
        case TK_LITERAL_STRING: case TK_RAW_STRING: case TK_LITERAL_BYTE_STRING: case TK_LITERAL_C_STRING:
        case TK_LITERAL_RUNE: case TK_LITERAL_REGEX:
        case TEMPLATE_HEAD: case TEMPLATE_MIDDLE: case TEMPLATE_TAIL: return true;
        default: return false;
    }
}

static const XfmtToken *next_literal(XrFmtContext *ctx) {
    const XfmtText *source = ctx->source;
    if (!xfmt_healthy(ctx)) return NULL;
    while (source && ctx->literal_at < source->token_count) {
        const XfmtToken *token = &source->tokens[ctx->literal_at++];
        if (is_literal(token)) return token;
    }
    /* The tree has a literal more than the text, or it has no text at all. */
    if (source) xfmt_refuse(ctx, XR_FMT_CODE_DIFFERS, source->token_count ? source->tokens[source->token_count - 1].line : 1);
    else xfmt_fail(ctx, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
    return NULL;
}

/* === Quoted blocks === */

typedef struct XfmtBlock {
    int quotes;    /* to write, or 0 for a literal that is no block */
    int margin;    /* characters that the source has before every line */
} XfmtBlock;

static bool is_blank(char c) { return c == ' ' || c == '\t'; }

/* A line that begins with exactly as many quotes as the block ends it. */
static bool ends_early(const XfmtLines *lines, int quotes) {
    for (const char *at = lines->at; at < lines->end;) {
        if (*at++ != '\n') continue;
        while (at < lines->end && is_blank(*at)) ++at;
        int found = 0;
        for (; at < lines->end && *at == '"'; ++at) ++found;
        if (found == quotes) return true;
    }
    return false;
}

/* The pieces of the literal that begins with `first`, without literals inside
 * its interpolations. Returns NULL behind the last one. */
static const XfmtToken *next_piece(const XrFmtContext *ctx, const XfmtToken *piece) {
    const XfmtToken *end = ctx->source->tokens + ctx->source->token_count;
    if (piece->type != TEMPLATE_HEAD && piece->type != TEMPLATE_MIDDLE) return NULL;
    for (int depth = 0; ++piece < end;) {
        if (piece->type == TEMPLATE_HEAD) ++depth;
        else if (depth && piece->type == TEMPLATE_TAIL) --depth;
        else if (!depth && (piece->type == TEMPLATE_MIDDLE || piece->type == TEMPLATE_TAIL)) return piece;
    }
    return NULL;
}

static XfmtBlock read_block(const XrFmtContext *ctx, const XfmtToken *first) {
    XfmtBlock block = {0};
    XfmtLines lines = {0};
    if (first->end_line == first->line && first->type != TEMPLATE_HEAD) return block;
    if (!xfmt_block_lines(first, &lines)) return block;
    block.quotes = 3;
    for (const XfmtToken *piece = first; piece;) {
        (void) xfmt_block_lines(piece, &lines);
        if (ends_early(&lines, block.quotes)) {
            ++block.quotes;
            piece = first;
            continue;
        }
        const XfmtToken *next = next_piece(ctx, piece);
        if (!next)
            while (lines.end - block.margin > lines.at && is_blank(lines.end[-block.margin - 1])) ++block.margin;
        piece = next;
    }
    return block;
}

static void put_quotes(XrFmtContext *ctx, int quotes) {
    for (int i = 0; i < quotes; ++i) xfmt_write_bytes(ctx, "\"", 1);
}

/* Writes the text of a line, which the source may end with a carriage return. */
static void put_line(XrFmtContext *ctx, const char *at, const char *end, int margin) {
    const char *text_end = end;
    if (text_end > at && text_end[-1] == '\n') --text_end;
    if (text_end < end && text_end > at && text_end[-1] == '\r') --text_end;
    if (ctx->line_start) {
        at += text_end - at < margin ? text_end - at : margin;
        if (at < text_end) xfmt_write_indent(ctx);
    }
    xfmt_write_bytes(ctx, at, (size_t) (text_end - at));
    if (end > at && end[-1] == '\n') xfmt_write_bytes(ctx, "\n", 1);
}

static void put_piece(XrFmtContext *ctx, const XfmtToken *piece, const XfmtBlock *block) {
    if (!piece || !xfmt_healthy(ctx)) return;
    XfmtLines lines = {0};
    if (!block->quotes) {
        /* The first character may have to leave the line of a block before it. */
        xfmt_write_char(ctx, piece->text[0]);
        xfmt_write_bytes(ctx, piece->text + 1, (size_t) piece->length - 1);
        return;
    }
    (void) xfmt_block_lines(piece, &lines);
    if (lines.quotes) {
        xfmt_write_char(ctx, piece->text[0]);
        for (int i = 1; i < lines.prefix + block->quotes; ++i)
            xfmt_write_bytes(ctx, i < lines.prefix ? piece->text + i : "\"", 1);
    } else {
        xfmt_write_char(ctx, *lines.at++);
    }
    bool closes = piece->type != TEMPLATE_HEAD && piece->type != TEMPLATE_MIDDLE;
    if (closes) lines.end -= block->margin;
    while (lines.at < lines.end && xfmt_healthy(ctx)) {
        const char *line = lines.at;
        while (lines.at < lines.end && *lines.at++ != '\n') {}
        put_line(ctx, line, lines.at, block->margin);
    }
    if (!closes) return;
    xfmt_write_indent(ctx);
    put_quotes(ctx, block->quotes);
    ctx->block_literal_closed = true;
}

/* === Emission === */

XR_FUNC void xfmt_emit_string(XrFmtContext *ctx, const AstNode *node, XrFmtExprEmitter emit_expr) {
    AstNode *const *parts = NULL;
    int part_count = 0;
    if (node && node->type == AST_TEMPLATE_STRING) {
        parts = node->as.template_str.parts;
        part_count = node->as.template_str.part_count;
    }
    const XfmtToken *piece = next_literal(ctx);
    if (!piece) return;
    XfmtBlock block = read_block(ctx, piece);
    put_piece(ctx, piece, &block);
    for (int part = 0; piece && (piece->type == TEMPLATE_HEAD || piece->type == TEMPLATE_MIDDLE);) {
        while (part < part_count && parts[part]->type == AST_LITERAL_STRING &&
               parts[part]->as.literal.is_template_chunk) ++part;
        /* The tree has nothing for `${}`. */
        if (next_piece(ctx, piece) != piece + 1 && part < part_count) emit_expr(ctx, parts[part++]);
        piece = next_literal(ctx);
        put_piece(ctx, piece, &block);
    }
}

XR_FUNC void xfmt_emit_literal(XrFmtContext *ctx) { xfmt_emit_string(ctx, NULL, NULL); }
