/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_tokens.h - The tokens and comments of a text
 *
 * KEY CONCEPT:
 *   The syntax tree keeps what a program means. The source text also has a
 *   spelling: `0xFF`, "\x41", an alias of a type, the order of some words.
 *   Reading the tokens of the source gives the emitters the exact text of
 *   every literal, and comparing them with the tokens of the result shows
 *   whether the formatter changed anything but the layout.
 */

#ifndef XFMT_TOKENS_H
#define XFMT_TOKENS_H

#include "../lexer/xlex.h"
#include "../../base/xarena.h"
#include "../../base/xdefs.h"

struct XrFmtContext;

/* A string with interpolations is one token of the lexer. Its pieces of text
 * become tokens here, so the code between them has tokens and comments too. */
enum { TEMPLATE_HEAD = 0x4000, TEMPLATE_MIDDLE, TEMPLATE_TAIL };

typedef struct XfmtToken {
    const char *text;
    int length;
    int type;       /* XrTokenType or one of the pieces above */
    int line;       /* first line */
    int end_line;   /* last line */
    int close;      /* for an opening bracket: index of the closing one, or -1 */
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

/* The lines of a quoted block, or of a piece of one, without prefix and quotes. */
typedef struct XfmtLines {
    const char *at, *end;
    int prefix;    /* characters before the opening quotes */
    int quotes;    /* opening quotes, or 0 for a piece behind an interpolation */
} XfmtLines;

/* Only for the literals with double quotes. False when it is no block. */
XR_FUNC bool xfmt_block_lines(const XfmtToken *token, XfmtLines *lines);

/* `text` borrows `input` and the arena, which holds the comments. */
XR_FUNC void xfmt_read_text(struct XrFmtContext *ctx, XrArena *arena, const char *input, XfmtText *text);
XR_FUNC void xfmt_free_text(XfmtText *text);

XR_FUNC int xfmt_count_breaks(const char *text, int length);
XR_FUNC bool xfmt_opens_group(int type);
XR_FUNC bool xfmt_closes_group(int type);

/* The formatter adds and removes commas and semicolons freely. */
XR_FUNC bool xfmt_is_separator(const XfmtToken *token);

/* Pairs every token of the source with the same token of the result. Only
 * separators and the words of a function that the result writes as an arrow
 * stay without a partner. Refuses the result at the first other difference. */
XR_FUNC void xfmt_pair_texts(struct XrFmtContext *ctx, XfmtText *source, XfmtText *result);

#endif  // XFMT_TOKENS_H
