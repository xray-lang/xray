/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_comments.c - Put the comments of the source into the formatted text
 *
 * KEY CONCEPT:
 *   The syntax tree has no comments. The formatter first writes the program
 *   without them, and this file puts every comment back between the same two
 *   tokens that it stood between in the source.
 *
 *     1. Read the tokens and the comments of the formatted text.
 *     2. Pair the tokens of the source with those of the formatted text, which
 *        also shows that the formatter changed no code.
 *     3. Give every comment a place between two formatted tokens, and break
 *        lines where a comment needs its own line or the end of one.
 *     4. Write the text, read it again and compare the comments in order.
 *
 *   A comment may stand between any two tokens, so no construct of the
 *   language needs code of its own here, and a new one cannot lose comments.
 *   Step 4 refuses the result instead of returning a text with a comment that
 *   is missing, repeated, changed or out of order.
 */

#include "xfmt_internal.h"
#include "../../base/xchecks.h"
#include <string.h>

/* The white space before a formatted token, and the bracket group around it. */
typedef struct XfmtSlot {
    int breaks;       /* line breaks */
    int spaces;       /* characters after the last break */
    int group;        /* index of the opening bracket, or -1 */
    int close;        /* for an opening bracket: index of the closing one */
    int separators;   /* for an opening bracket: commas of the list */
    bool separator;   /* a comma of the list in `group` */
    bool continued;   /* the line goes on with the statement of the line before */
} XfmtSlot;

typedef struct XfmtTail {
    size_t at;    /* where the white space before the comment begins */
    int line;
    int width;    /* columns before it */
} XfmtTail;

typedef struct XfmtWeave {
    XrFmtContext *ctx;
    XfmtText *source, plain;
    XfmtSlot *slots;    /* one per formatted token, and one for the end */
    XrFmtContext out;
    XfmtTail *tails;    /* line comments after code, for the aligned layout */
    int tail_count;
    int out_line;
} XfmtWeave;

/* === Lines and bracket groups of the formatted text === */

/* A comma between type arguments separates no elements of the group. The
 * formatter writes spaces around comparisons and none around these. */
static int angle_depth(const XfmtToken *token, const XfmtSlot *slot, int depth) {
    if (slot->spaces || slot->breaks) return depth;
    if (token->type == TK_LT) return depth + 1;
    return depth - (depth > 0 && token->type == TK_GT);
}

static void read_slots(XfmtWeave *w) {
    XfmtText *plain = &w->plain;
    XrFmtContext *ctx = w->ctx;
    int count = plain->token_count;
    w->slots = xfmt_alloc_array(ctx, (size_t) count + 1, sizeof(*w->slots));
    if (!w->slots) return;
    int group = -1, angles = 0;
    const char *at = ctx->output, *text_end = ctx->output + ctx->length;
    for (int i = 0; i <= count; ++i) {
        const XfmtToken *token = i < count ? &plain->tokens[i] : NULL;
        XfmtSlot slot = {.group = group, .close = -1};
        for (const char *end = token ? token->text : text_end; at < end; ++at) {
            slot.spaces = *at == '\n' ? 0 : slot.spaces + 1;
            slot.breaks += *at == '\n';
        }
        if (token) {
            at = token->text + token->length;
            angles = angle_depth(token, &slot, angles);
            slot.separator = token->type == TK_COMMA && group >= 0 && !angles;
            if (slot.separator) ++w->slots[group].separators;
            if (xfmt_closes_group(token->type) && group >= 0) {
                w->slots[group].close = i;
                group = w->slots[group].group;
                angles = 0;
            } else if (xfmt_opens_group(token->type)) {
                group = i;
                angles = 0;
            }
        }
        w->slots[i] = slot;
    }
}

static int last_line_indent(const XfmtToken *token) {
    const char *end = token->text + token->length, *line = end;
    while (line > token->text && line[-1] != '\n') --line;
    int width = 0;
    while (line + width < end && (line[width] == ' ' || line[width] == '\t')) ++width;
    return width;
}

/* Indentation of the line that holds the white space before token `at`. */
static int line_indent(const XfmtWeave *w, int at, bool *continued) {
    *continued = false;
    while (at > 0 && !w->slots[at].breaks) {
        const XfmtToken *before = &w->plain.tokens[at - 1];
        if (before->end_line > before->line) return last_line_indent(before);
        --at;
    }
    *continued = w->slots[at].continued;
    return w->slots[at].spaces;
}

static int indent_unit(const XfmtWeave *w) {
    return w->ctx->config->use_tabs ? 1 : w->ctx->config->indent_size;
}

/* === Placing the comments === */

/* The comment stands after a token: stay on its line, but pass the
 * punctuation and other tokens there that the source does not have. */
static int slot_after(const XfmtWeave *w, const XfmtRun *run, int left, int right) {
    const XfmtToken *tokens = w->plain.tokens;
    int at = left + 1;
    bool adjacent = run->next > 0 && w->source->tokens[run->next - 1].peer == left;
    if (adjacent && !run->ends_line) return at;
    while (at < right && !w->slots[at].breaks && xfmt_is_separator(&tokens[at])) ++at;
    if (!run->ends_line) return at;
    while (at < right && !w->slots[at].breaks) ++at;
    return at;
}

/* The comment stands before a token: go to the start of its line when only
 * tokens that the source does not have stand between. */
static int slot_before(const XfmtWeave *w, int left, int right) {
    int at = right;
    while (at > left + 1 && !w->slots[at].breaks) --at;
    return w->slots[at].breaks || at == 0 ? at : right;
}

static void place_runs(XfmtWeave *w) {
    XfmtText *source = w->source, *plain = &w->plain;
    int source_at = 0, left = -1;
    for (int r = 0; r < source->run_count; ++r) {
        XfmtRun *run = &source->runs[r];
        for (; source_at < run->next; ++source_at)
            if (source->tokens[source_at].peer >= 0) left = source->tokens[source_at].peer;
        int right = plain->token_count;
        for (int i = run->next; i < source->token_count && right == plain->token_count; ++i)
            if (source->tokens[i].peer >= 0) right = source->tokens[i].peer;
        XR_DCHECK(left < right, "tokens are paired in order");
        run->after_code = !run->own_line && left >= 0;
        run->slot = run->after_code ? slot_after(w, run, left, right) : slot_before(w, left, right);
        const XfmtRun *before = r ? run - 1 : NULL;
        if (before && run->slot <= before->slot) {
            run->slot = before->slot;
            /* Two places of the source fell together; the later one starts a line. */
            if (before->next != run->next) {
                run->after_code = false;
                run[-1].ends_line |= !run[-1].after_code;
            }
        }
        if (!run->after_code) continue;
        const XfmtToken *code = &plain->tokens[run->slot - 1];
        bool block = code->type == TK_LBRACE && w->slots[run->slot].breaks && !run->ends_line;
        /* A quoted block ends its line, so no comment can follow it there. */
        if (block || (code->end_line > code->line && w->slots[run->slot].breaks)) {
            run->after_code = false;
            run->ends_line |= run->slot < plain->token_count && xfmt_closes_group(plain->tokens[run->slot].type);
        }
    }
}

/* Only the last comment of a run can be a line comment. */
static bool run_needs_break(const XfmtText *source, const XfmtRun *run) {
    if (!run->after_code && run->ends_line) return true;
    return source->comments[run->first + run->count - 1]->type == TRIVIA_LINE_COMMENT;
}

/* One element per line, as the formatter writes a list that is too long. */
static void break_list(XfmtWeave *w, int open) {
    XfmtSlot *slots = w->slots;
    int close = slots[open].close, unit = indent_unit(w);
    bool continued;
    int base = line_indent(w, open, &continued);
    for (int i = open + 1; i <= close; ++i) {
        bool element = slots[i].group == open && (i == open + 1 || slots[i - 1].separator);
        if (i == close || element) {
            slots[i].breaks = 1;
            slots[i].spaces = i == close ? base : base + unit;
            slots[i].continued = false;
        } else if (slots[i].breaks) {
            slots[i].spaces += unit;
        }
    }
}

static void break_line(XfmtWeave *w, int at) {
    const XfmtToken *tokens = w->plain.tokens;
    XfmtSlot *slot = &w->slots[at];
    int open = slot->group;
    if (open >= 0 && w->slots[open].close > open && !w->slots[open + 1].breaks &&
        (w->slots[open].separators || at == open + 1 || at == w->slots[open].close)) {
        break_list(w, open);
        if (slot->breaks) return;
    }
    bool continued, clause = at < w->plain.token_count &&
        (tokens[at].type == TK_ELSE || tokens[at].type == TK_CATCH);
    int indent = line_indent(w, at, &continued);
    slot->breaks = 1;
    slot->spaces = continued || clause ? indent : indent + indent_unit(w);
    slot->continued = !clause;
}

static void break_lines(XfmtWeave *w) {
    XfmtText *source = w->source;
    int count = w->plain.token_count;
    for (int first = 0, next; first < source->run_count && xfmt_healthy(w->ctx); first = next) {
        int at = source->runs[first].slot;
        bool needed = false;
        for (next = first; next < source->run_count && source->runs[next].slot == at; ++next)
            needed |= run_needs_break(source, &source->runs[next]);
        if (!needed || w->slots[at].breaks) continue;
        if (at == count) {
            w->slots[at].breaks = 1;
            continue;
        }
        if (at == 0) continue;
        /* `if (x) // why` before a brace on the next line: the brace stays on
         * the line of its statement and the comment follows it. */
        if (w->plain.tokens[at].type == TK_LBRACE && at + 1 < count && w->slots[at + 1].breaks) {
            for (int r = first; r < next; ++r) source->runs[r].slot = at + 1;
            next = first;
            continue;
        }
        break_line(w, at);
    }
}

/* === Writing === */

static void put_breaks(XfmtWeave *w, int breaks, int indent) {
    for (int i = 0; i < breaks; ++i) xfmt_write_bytes(&w->out, "\n", 1);
    w->out_line += breaks;
    for (int i = 0; i < indent && xfmt_healthy(&w->out); ++i)
        xfmt_write_bytes(&w->out, w->ctx->config->use_tabs ? "\t" : " ", 1);
}

static void put_text(XfmtWeave *w, const char *text, int length) {
    xfmt_write_bytes(&w->out, text, (size_t) length);
    w->out_line += xfmt_count_breaks(text, length);
}

/* White space at the end of a line comment is not part of its text. */
static int comment_length(const XrTrivia *comment) {
    int length = comment->length;
    if (comment->type == TRIVIA_LINE_COMMENT)
        while (length && (comment->start[length - 1] == ' ' || comment->start[length - 1] == '\t' ||
                          comment->start[length - 1] == '\r')) --length;
    return length;
}

static void put_run(XfmtWeave *w, const XfmtRun *run) {
    for (int i = 0; i < run->count && xfmt_healthy(&w->out); ++i) {
        const XrTrivia *comment = w->source->comments[run->first + i];
        bool line = comment->type == TRIVIA_LINE_COMMENT;
        if (i) put_text(w, " ", 1);
        put_text(w, line ? "//" : "/*", 2);
        put_text(w, comment->start, comment_length(comment));
        if (!line) put_text(w, "*/", 2);
    }
}

static bool ends_open(const XfmtToken *token) {
    return token->type == TK_LPAREN || token->type == TK_LBRACKET || token->type == TK_QUESTION_LBRACKET ||
           token->type == TEMPLATE_HEAD || token->type == TEMPLATE_MIDDLE;
}
static bool starts_tight(const XfmtToken *token, const XfmtSlot *slot) {
    if (slot->spaces) return false;
    switch (token->type) {
        case TK_RPAREN: case TK_RBRACKET: case TK_COMMA: case TK_SEMICOLON: case TK_COLON:
        case TK_LPAREN: case TK_LBRACKET: case TK_QUESTION_LBRACKET: case TK_DOT: case TK_QUESTION_DOT:
        case TEMPLATE_MIDDLE: case TEMPLATE_TAIL: return true;
        default: return false;
    }
}

/* All comments of a slot that stays on one line. */
static void put_inline(XfmtWeave *w, int at, int first, int next) {
    const XfmtSlot *slot = &w->slots[at];
    bool tight = at > 0 && ends_open(&w->plain.tokens[at - 1]);
    for (int r = first; r < next; ++r) {
        if (r > first || !tight) put_text(w, " ", 1);
        put_run(w, &w->source->runs[r]);
    }
    int spaces = slot->spaces ? slot->spaces : !starts_tight(&w->plain.tokens[at], slot);
    for (int i = 0; i < spaces; ++i) put_text(w, " ", 1);
}

/* All comments of a slot with a line break. */
static void put_lines(XfmtWeave *w, int at, int first, int next) {
    const XfmtSlot *slot = &w->slots[at];
    bool end = at == w->plain.token_count;
    int breaks = slot->breaks ? slot->breaks : 1;
    int indent = slot->spaces;
    if (!end && xfmt_closes_group(w->plain.tokens[at].type)) indent += indent_unit(w);
    bool open = at > 0;    /* something stands on the current line */
    bool joined = false;   /* the token goes on the line of the last comment */
    bool code = true;      /* the current line has code and can take a comment */
    for (int r = first; r < next && xfmt_healthy(&w->out); ++r) {
        const XfmtRun *run = &w->source->runs[r];
        if (run->after_code && code) {
            if (w->source->comments[run->first]->type == TRIVIA_LINE_COMMENT)
                w->tails[w->tail_count++] = (XfmtTail){w->out.length, w->out_line, w->out.column};
            put_text(w, "  ", 2);
        } else if (open) {
            put_breaks(w, breaks, indent);
            breaks = 1;
            code = false;
        }
        put_run(w, run);
        open = true;
        code &= !run_needs_break(w->source, run);
        joined = !run->after_code && !run->ends_line && !end;
    }
    if (joined) put_text(w, " ", 1);
    else if (open) put_breaks(w, breaks, end ? 0 : slot->spaces);
}

static void put_all(XfmtWeave *w) {
    const XfmtText *source = w->source, *plain = &w->plain;
    int first = 0;
    for (int at = 0; at <= plain->token_count && xfmt_healthy(&w->out); ++at) {
        const XfmtSlot *slot = &w->slots[at];
        int next = first;
        while (next < source->run_count && source->runs[next].slot == at) ++next;
        if (next == first) {
            if (slot->breaks) {
                put_breaks(w, slot->breaks, slot->spaces);
            } else {
                for (int i = 0; i < slot->spaces; ++i) put_text(w, " ", 1);
            }
        } else if (slot->breaks || at == 0 || at == plain->token_count) {
            put_lines(w, at, first, next);
        } else {
            put_inline(w, at, first, next);
        }
        first = next;
        if (at < plain->token_count) put_text(w, plain->tokens[at].text, plain->tokens[at].length);
    }
    XR_DCHECK(!xfmt_healthy(&w->out) || first == source->run_count, "every comment has a place");
}

/* Line comments after code on consecutive lines start in one column. */
static void align_tails(XfmtWeave *w) {
    XrFmtContext plain = w->out;
    w->out = (XrFmtContext){.state = plain.state, .config = plain.config};
    size_t copied = 0;
    for (int first = 0, next; first < w->tail_count; first = next) {
        int width = w->tails[first].width;
        for (next = first + 1; next < w->tail_count &&
             w->tails[next].line == w->tails[next - 1].line + 1; ++next)
            if (w->tails[next].width > width) width = w->tails[next].width;
        for (int i = first; i < next && xfmt_healthy(&w->out); ++i) {
            xfmt_write_bytes(&w->out, plain.output + copied, w->tails[i].at - copied);
            copied = w->tails[i].at;
            for (int pad = w->tails[i].width; pad < width; ++pad) xfmt_write_bytes(&w->out, " ", 1);
        }
    }
    xfmt_write_bytes(&w->out, plain.output + copied, plain.length - copied);
    if (w->ctx->local_status == XR_FMT_OK) w->ctx->local_status = plain.local_status;
    xr_compile_state_free(plain.output);
}

/* === Checking the result === */

static bool same_comment(const XrTrivia *a, const XrTrivia *b) {
    int length = comment_length(a);
    return a->type == b->type && length == comment_length(b) && !memcmp(a->start, b->start, (size_t) length);
}

/* Refuses a text whose comments are not exactly those of the source, in
 * order, or whose tokens are not those the formatter wrote. */
static void check_result(XfmtWeave *w, XrArena *arena, const char *output) {
    XfmtText result = {0};
    xfmt_read_text(w->ctx, arena, output, &result);
    if (xfmt_healthy(w->ctx)) {
        const XfmtText *source = w->source;
        int at = 0;
        while (at < source->comment_count && at < result.comment_count &&
               same_comment(source->comments[at], result.comments[at])) ++at;
        if (at < source->comment_count || at < result.comment_count || result.broken ||
            result.token_count != w->plain.token_count)
            xfmt_refuse(w->ctx, XR_FMT_COMMENTS_DIFFER, at < source->comment_count ? source->comments[at]->line : 1);
    }
    xfmt_free_text(&result);
}

static void weave(XfmtWeave *w, XrArena *arena) {
    XrFmtContext *ctx = w->ctx;
    read_slots(w);
    w->tails = xfmt_alloc_array(ctx, (size_t) w->source->run_count, sizeof(*w->tails));
    if (!xfmt_healthy(ctx)) return;
    place_runs(w);
    break_lines(w);
    w->out = (XrFmtContext){.state = ctx->state, .config = ctx->config};
    put_all(w);
    if (ctx->config->align_trailing_comments && w->tail_count) align_tails(w);
    if (xfmt_healthy(&w->out)) check_result(w, arena, w->out.output);
}

XR_FUNC void xfmt_write_comments(XrFmtContext *ctx, XrArena *arena) {
    XfmtWeave w = {.ctx = ctx, .source = ctx->source};
    if (!xfmt_healthy(ctx)) return;
    xfmt_read_text(ctx, arena, ctx->output, &w.plain);
    xfmt_pair_texts(ctx, w.source, &w.plain);
    /* The formatter writes a comment only for syntax that it does not know. */
    if (w.plain.comment_count) xfmt_refuse(ctx, XR_FMT_CODE_DIFFERS, 1);
    if (xfmt_healthy(ctx) && w.source->comment_count) weave(&w, arena);
    if (w.out.output && xfmt_healthy(ctx)) {
        xr_compile_state_free(ctx->output);
        ctx->output = w.out.output;
        ctx->length = w.out.length;
        ctx->capacity = w.out.capacity;
        w.out.output = NULL;
    }
    xr_compile_state_free(w.out.output);
    xr_compile_state_free(w.tails);
    xr_compile_state_free(w.slots);
    xfmt_free_text(&w.plain);
}
