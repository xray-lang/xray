/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_fitting.c - Which words can stand at a place of a text
 *
 * KEY CONCEPT:
 *   An editor offers the keywords that can follow. The parser says which they
 *   are: it reads the text up to that place with each of them in turn. Statements
 *   and members that end before it are left out, as they do not count.
 */
#include "xparse_internal.h"
#include "../../toolchain/xcompiler_arena_backing.h"

/* Trials of one word after the other behind the same text. */
typedef struct WordTrial {
    XrCompilerSession *session;
    XrCompileState *state;
    XrArena arena;  /* what one trial needs */
    char *text;
    size_t front;   /* how much of the text stands before the word */
    XrParseStatus status;
} WordTrial;

static void trial_open_arena(WordTrial *trial) {
    XrArenaBacking backing;
    (void) xr_compiler_arena_state_backing(trial->state, &backing);
    (void) xr_arena_open(&trial->arena, 32 * 1024, &backing);
    (void) xr_compiler_arena_capture_status(&trial->arena, trial->state);
}
static Parser trial_parser(WordTrial *trial, const char *text) {
    Parser parser = {0};
    trial->status = xr_compile_parser_open(&parser, trial->session, text, NULL, &trial->arena);
    parser.one_error_each = true;
    parser.max_errors = 1;
    xr_parser_set_error_callback(&parser, xr_parser_ignore_mistake, NULL, 1);
    return parser;
}
static void trial_read(WordTrial *trial, Parser *parser) {
    AstNode *program = NULL;
    if (trial->status != XR_PARSE_OK) return;
    const XrParseStatus status = xr_compile_parse_recoverable(parser, &program);
    if (status != XR_PARSE_RECOVERED && status != XR_PARSE_SYNTAX) trial->status = status;
}
/* Whether the parser takes the words without a complaint. An error at their end
 * only says that more must follow. */
static bool trial_takes(WordTrial *trial, const char *word, const char *tail) {
    const size_t length = strlen(word), rest = strlen(tail), end = trial->front + length + rest;
    memcpy(trial->text + trial->front, word, length);
    memcpy(trial->text + trial->front + length, tail, rest + 1);
    trial_open_arena(trial);
    Parser parser = trial_parser(trial, trial->text);
    trial_read(trial, &parser);
    const bool takes = trial->status == XR_PARSE_OK && (!parser.failed_at || parser.failed_at >= trial->text + end);
    xr_arena_destroy(&trial->arena);
    return takes;
}
/* Whether the wanted name is a token, and not a part of a string or a comment,
 * nor a member, whose name can be any word. */
static bool trial_stands_alone(WordTrial *trial, const char *wanted) {
    memcpy(trial->text + trial->front, wanted, strlen(wanted) + 1);
    trial_open_arena(trial);
    Scanner scanner = {0};
    Token before = {.type = TK_EOF}, last = before;
    if (xr_compile_scanner_open_source(&scanner, trial->state, &trial->arena, trial->text, false,
            xr_compile_session_request(trial->session)) == XR_COMPILE_RESOURCE_OK)
        for (Token at = xr_scanner_scan(&scanner); at.type != TK_EOF && at.type != TK_ERROR; at = xr_scanner_scan(&scanner)) {
            before = last;
            last = at;
        }
    const bool alone = last.type == TK_NAME && last.start == trial->text + trial->front &&
        before.type != TK_DOT && before.type != TK_QUESTION_DOT;
    xr_arena_destroy(&trial->arena);
    return alone;
}
/* Gives the trial the text in front of the name and ROOM for a word. INSIDE says
 * whether that is in a block. An item before the name that has a mistake itself
 * would hide everything behind it, so it does not count either. */
static void trial_front(WordTrial *trial, const char *source, const char *wanted, size_t room, bool *inside) {
    trial_open_arena(trial);
    Parser parser = trial_parser(trial, source);
    parser.max_errors = 0;
    size_t whole = 0, plain = SIZE_MAX;
    void *texts[2] = {NULL, NULL};
    if (trial->status == XR_PARSE_OK && xr_parser_recovery_open(&parser, wanted)) {
        trial_read(trial, &parser);
        whole = xr_parser_wanted_front(&parser, true, NULL);
        plain = xr_parser_wanted_front(&parser, false, NULL);
    }
    if (trial->status == XR_PARSE_OK && plain != SIZE_MAX &&
        (xr_compile_state_calloc(trial->state, whole + room, 1, &texts[0]) != XR_COMPILE_RESOURCE_OK ||
         xr_compile_state_calloc(trial->state, plain + room, 1, &texts[1]) != XR_COMPILE_RESOURCE_OK))
        trial->status = XR_PARSE_OUT_OF_MEMORY;
    if (texts[1]) {
        (void) xr_parser_wanted_front(&parser, true, texts[0]);
        (void) xr_parser_wanted_front(&parser, false, texts[1]);
        *inside = memchr(texts[1], '{', plain) != NULL;
    }
    xr_compile_parser_close(&parser);
    xr_arena_destroy(&trial->arena);
    const bool with = texts[1] && (trial->text = texts[0], trial->front = whole, trial_takes(trial, "", ""));
    if (!with) {
        trial->text = texts[1];
        trial->front = plain;
    }
    xr_compile_state_free(texts[with]);
}
XR_FUNC XrParseStatus xr_compile_parse_fitting(XrCompilerSession *session, const char *source,
    const char *wanted, const XrParserWord *words, size_t count, bool *fits) {
    const char *place = source && wanted ? strstr(source, wanted) : NULL;
    if (!session || !place || !words || !fits) return XR_PARSE_BAD_ARGUMENT;
    memset(fits, 0, count * sizeof(*fits));
    WordTrial trial = {.session = session, .state = xr_compile_session_compile_state(session)};
    size_t word = strlen(wanted), behind = 0;
    for (size_t i = 0; i < count; ++i) {
        const size_t length = strlen(words[i].word), rest = strlen(words[i].tail);
        word = length > word ? length : word;
        behind = rest > behind ? rest : behind;
    }
    bool inside = false;
    trial_front(&trial, source, wanted, word + behind + 1, &inside);
    const bool alone = trial.status == XR_PARSE_OK && trial.text && trial_stands_alone(&trial, wanted);
    for (size_t i = 0; alone && i < count && trial.status == XR_PARSE_OK; ++i)
        fits[i] = !(inside && words[i].of_module) && trial_takes(&trial, words[i].word, words[i].tail) &&
            (!*words[i].tail || words[i].names || !trial_takes(&trial, wanted, words[i].tail));
    xr_compile_state_free(trial.text);
    return trial.status;
}
