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
 *     1. Read the tokens and the comments of both texts.
 *     2. Pair the tokens of the source with those of the formatted text.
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
#include "../lexer/xlex.h"
#include "../../base/xchecks.h"
#include "../../toolchain/xcompiler_arena_backing.h"
#include <string.h>

/* A string with interpolations is one token of the lexer. Its pieces of text
 * become tokens here, so the code between them can carry comments too. */
enum { TEMPLATE_HEAD = 0x4000, TEMPLATE_MIDDLE, TEMPLATE_TAIL };

typedef struct XfmtToken {
    const char *text;
    int length;
    int type;       /* XrTokenType or one of the pieces above */
    int line;       /* first line */
    int end_line;   /* last line */
    int peer;       /* index of the paired token of the other text, or -1 */
} XfmtToken;

/* Comments of one line with no token and no line break between them. */
typedef struct XfmtRun {
    int first, count; /* its part of the comment list */
    int next;         /* index of the token after the run */
    int slot;         /* index of the formatted token after the run */
    bool own_line;    /* a line break stands before it */
    bool ends_line;   /* a line break stands after it */
    bool after_code;  /* placed at the end of the line of the token before */
} XfmtRun;

typedef struct XfmtText {
    XfmtToken *tokens;
    XfmtRun *runs;
    XrTrivia **comments;
    int token_count, token_capacity;
    int run_count, run_capacity;
    int comment_count, comment_capacity;
    int end_line;    /* last line of what was read last */
    bool broken;     /* the lexer reported an error */
} XfmtText;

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
    XfmtText source, plain;
    XfmtSlot *slots;    /* one per formatted token, and one for the end */
    XrFmtContext out;
    XfmtTail *tails;    /* line comments after code, for the aligned layout */
    int tail_count;
    int out_line;
} XfmtWeave;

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

static int count_breaks(const char *text, int length) {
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
        text->end_line = trivia->line + count_breaks(trivia->start, trivia->length);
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
    added->peer = -1;
    added->end_line = text->end_line = token->line + count_breaks(token->text, token->length);
}

static void read_template(XrFmtContext *ctx, XfmtText *text, const Scanner *scanner, const Token *token);

static void read_lexed(XrFmtContext *ctx, XfmtText *text, const Scanner *scanner, const Token *token) {
    if (token->type == TK_TEMPLATE_STRING || token->type == TK_RAW_TEMPLATE_STRING)
        read_template(ctx, text, scanner, token);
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

static void read_text(XrFmtContext *ctx, XrArena *arena, const char *input, XfmtText *text) {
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
}

static void free_text(XfmtText *text) {
    xr_compile_state_free(text->tokens);
    xr_compile_state_free(text->runs);
    xr_compile_state_free(text->comments);
}

/* === Pairing the tokens === */

/* The formatter adds and removes these freely; they are never paired. */
static bool is_punctuation(const XfmtToken *token) {
    return token->type == TK_COMMA || token->type == TK_SEMICOLON;
}

/* A literal may be spelled another way, so its type alone decides. */
static bool same_token(const XfmtToken *a, const XfmtToken *b) {
    return a->type == b->type &&
           (a->type != TK_NAME || (a->length == b->length && !memcmp(a->text, b->text, (size_t) a->length)));
}

enum { EDIT_LIMIT = 128, EDIT_ROW = 2 * EDIT_LIMIT + 3 };

typedef struct XfmtPairing {
    XfmtToken *a, *b;
    int *a_index, *b_index;    /* the tokens to pair */
    int a_count, b_count;
    int a_at, b_at;            /* the first ones without a decision */
    int *reach;                /* one row of furthest positions per edit */
} XfmtPairing;

static bool pair_equal(const XfmtPairing *p, int x, int y) {
    return same_token(&p->a[p->a_index[p->a_at + x]], &p->b[p->b_index[p->b_at + y]]);
}

static void pair_tokens(XfmtPairing *p, int x, int y) {
    int i = p->a_index[p->a_at + x], j = p->b_index[p->b_at + y];
    p->a[i].peer = j;
    p->b[j].peer = i;
}

/* The best start on diagonal `k` after one more edit, or -1. `*from` is the
 * diagonal it comes from. */
static int edit_step(const XfmtPairing *p, const int *row, int k, int *from) {
    int x_limit = p->a_count - p->a_at, y_limit = p->b_count - p->b_at;
    int removed = row[k - 1] < 0 ? -1 : row[k - 1] + 1;
    int added = row[k + 1];
    if (removed > x_limit) removed = -1;
    if (added >= 0 && added - k > y_limit) added = -1;
    *from = removed > added ? k - 1 : k + 1;
    return removed > added ? removed : added;
}

/* Finds the fewest edits between the two token lists, up to EDIT_LIMIT, and
 * pairs what they leave. Past the limit it keeps the furthest result and
 * leaves the rest to the next call, so the time stays linear in the text. */
static void pair_some(XfmtPairing *p) {
    int x_limit = p->a_count - p->a_at, y_limit = p->b_count - p->b_at;
    int edits = 0, best = 0;
    for (int i = 0; i < EDIT_ROW; ++i) p->reach[i] = -1;
    for (;; ++edits) {
        int *row = p->reach + edits * EDIT_ROW + EDIT_LIMIT + 1;
        const int *before = edits ? row - EDIT_ROW : row;
        if (edits)
            for (int k = -EDIT_LIMIT - 1; k <= EDIT_LIMIT + 1; ++k) row[k] = -1;
        int furthest = -1;
        for (int k = -edits; k <= edits; k += 2) {
            int from;
            int x = edits ? edit_step(p, before, k, &from) : 0;
            if (x < 0) continue;
            while (x < x_limit && x - k < y_limit && pair_equal(p, x, x - k)) ++x;
            row[k] = x;
            if (2 * x - k > furthest) {
                furthest = 2 * x - k;
                best = k;
            }
        }
        if (furthest == x_limit + y_limit || edits == EDIT_LIMIT) break;
    }
    int x = p->reach[edits * EDIT_ROW + EDIT_LIMIT + 1 + best], k = best;
    int x_end = x, y_end = x - k;
    for (;; --edits) {
        const int *before = edits ? p->reach + (edits - 1) * EDIT_ROW + EDIT_LIMIT + 1 : NULL;
        int from = k;
        int start = edits ? edit_step(p, before, k, &from) : 0;
        while (x > start) {
            --x;
            pair_tokens(p, x, x - k);
        }
        if (!edits) break;
        x = before[from];
        k = from;
    }
    p->a_at += x_end;
    p->b_at += y_end;
}

static int *list_paired(XrFmtContext *ctx, const XfmtText *text, int *count) {
    int *index = xfmt_alloc_array(ctx, (size_t) text->token_count + 1, sizeof(*index));
    *count = 0;
    for (int i = 0; index && i < text->token_count; ++i)
        if (!is_punctuation(&text->tokens[i])) index[(*count)++] = i;
    return index;
}

static void pair_texts(XrFmtContext *ctx, XfmtText *source, XfmtText *plain) {
    XfmtPairing p = {.a = source->tokens, .b = plain->tokens};
    p.a_index = list_paired(ctx, source, &p.a_count);
    p.b_index = list_paired(ctx, plain, &p.b_count);
    while (p.a_index && p.b_index && xfmt_healthy(ctx) && p.a_at < p.a_count && p.b_at < p.b_count) {
        if (pair_equal(&p, 0, 0)) {
            pair_tokens(&p, 0, 0);
            ++p.a_at;
            ++p.b_at;
            continue;
        }
        if (!p.reach) p.reach = xfmt_alloc_array(ctx, EDIT_LIMIT + 1, EDIT_ROW * sizeof(*p.reach));
        if (p.reach) pair_some(&p);
    }
    xr_compile_state_free(p.reach);
    xr_compile_state_free(p.a_index);
    xr_compile_state_free(p.b_index);
}

/* === Lines and bracket groups of the formatted text === */

static bool opens_group(int type) {
    return type == TK_LPAREN || type == TK_LBRACKET || type == TK_QUESTION_LBRACKET || type == TK_LBRACE;
}
static bool closes_group(int type) {
    return type == TK_RPAREN || type == TK_RBRACKET || type == TK_RBRACE;
}

/* A comma between type arguments separates no elements of the group. The
 * formatter writes spaces around comparisons and none around these. */
static int angle_depth(const XfmtToken *token, const XfmtSlot *slot, int depth) {
    if (slot->spaces || slot->breaks) return depth;
    if (token->type == TK_LT) return depth + 1;
    int closed = token->type == TK_GT ? 1 : token->type == TK_RSHIFT ? 2 : 0;
    return depth > closed ? depth - closed : 0;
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
            if (closes_group(token->type) && group >= 0) {
                w->slots[group].close = i;
                group = w->slots[group].group;
                angles = 0;
            } else if (opens_group(token->type)) {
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
    bool adjacent = run->next > 0 && w->source.tokens[run->next - 1].peer == left;
    if (adjacent && !run->ends_line) return at;
    while (at < right && !w->slots[at].breaks && is_punctuation(&tokens[at])) ++at;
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
    XfmtText *source = &w->source, *plain = &w->plain;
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
            run->ends_line |= run->slot < plain->token_count && closes_group(plain->tokens[run->slot].type);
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
    XfmtText *source = &w->source;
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
    w->out_line += count_breaks(text, length);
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
        const XrTrivia *comment = w->source.comments[run->first + i];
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
        put_run(w, &w->source.runs[r]);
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
    if (!end && closes_group(w->plain.tokens[at].type)) indent += indent_unit(w);
    bool open = at > 0;    /* something stands on the current line */
    bool joined = false;   /* the token goes on the line of the last comment */
    bool code = true;      /* the current line has code and can take a comment */
    for (int r = first; r < next && xfmt_healthy(&w->out); ++r) {
        const XfmtRun *run = &w->source.runs[r];
        if (run->after_code && code) {
            if (w->source.comments[run->first]->type == TRIVIA_LINE_COMMENT)
                w->tails[w->tail_count++] = (XfmtTail){w->out.length, w->out_line, w->out.column};
            put_text(w, "  ", 2);
        } else if (open) {
            put_breaks(w, breaks, indent);
            breaks = 1;
            code = false;
        }
        put_run(w, run);
        open = true;
        code &= !run_needs_break(&w->source, run);
        joined = !run->after_code && !run->ends_line && !end;
    }
    if (joined) put_text(w, " ", 1);
    else if (open) put_breaks(w, breaks, end ? 0 : slot->spaces);
}

static void put_all(XfmtWeave *w) {
    const XfmtText *source = &w->source, *plain = &w->plain;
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
    read_text(w->ctx, arena, output, &result);
    if (xfmt_healthy(w->ctx)) {
        const XfmtText *source = &w->source;
        int at = 0;
        while (at < source->comment_count && at < result.comment_count &&
               same_comment(source->comments[at], result.comments[at])) ++at;
        if (at < source->comment_count || at < result.comment_count || result.broken ||
            result.token_count != w->plain.token_count)
            xfmt_refuse_comments(w->ctx, at < source->comment_count ? source->comments[at]->line : 1);
    }
    free_text(&result);
}

static void weave(XfmtWeave *w, XrArena *arena) {
    XrFmtContext *ctx = w->ctx;
    read_text(ctx, arena, ctx->source, &w->source);
    read_text(ctx, arena, ctx->output, &w->plain);
    if (!xfmt_healthy(ctx)) return;
    if (!w->source.comment_count && !w->plain.comment_count) return;
    /* The formatter writes a comment only for syntax that it does not know. */
    if (w->plain.comment_count || w->plain.broken || w->source.broken) {
        xfmt_refuse_comments(ctx, w->source.comment_count ? w->source.comments[0]->line : 1);
        return;
    }
    pair_texts(ctx, &w->source, &w->plain);
    read_slots(w);
    w->tails = xfmt_alloc_array(ctx, (size_t) w->source.run_count, sizeof(*w->tails));
    if (!xfmt_healthy(ctx)) return;
    place_runs(w);
    break_lines(w);
    w->out = (XrFmtContext){.state = ctx->state, .config = ctx->config};
    put_all(w);
    if (ctx->config->align_trailing_comments && w->tail_count) align_tails(w);
    if (xfmt_healthy(&w->out)) check_result(w, arena, w->out.output);
}

XR_FUNC void xfmt_write_comments(XrFmtContext *ctx) {
    if (!ctx->source || !xfmt_healthy(ctx)) return;
    XrArena arena = {0};
    XrArenaBacking backing;
    (void) xr_compiler_arena_state_backing(ctx->state, &backing);
    (void) xr_arena_open(&arena, 32 * 1024, &backing);
    (void) xr_compiler_arena_capture_status(&arena, ctx->state);
    XfmtWeave w = {.ctx = ctx};
    if (xfmt_healthy(ctx)) weave(&w, &arena);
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
    free_text(&w.source);
    free_text(&w.plain);
    xr_arena_destroy(&arena);
}
