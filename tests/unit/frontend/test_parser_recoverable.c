/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_parser_recoverable.c - parser error-recovery contract tests
 *
 * KEY CONCEPT:
 *   xr_compile_parse_recoverable() is the typed recovery entry point.
 *   Its recoverable AST contract has three load-bearing properties:
 *
 *     1. It MUST return a (possibly partial) AST_PROGRAM even when
 *        errors are present -- LSP shows incomplete symbol lists
 *        from a still-being-typed buffer, so a NULL return on the
 *        first error breaks "as you type" features.
 *
 *     2. It MUST resync after a syntax error and continue parsing
 *        sibling top-level declarations, otherwise a single typo
 *        hides every symbol that follows.
 *
 *     3. The error callback MUST fire with sensible (line, column,
 *        end_line, end_column, message) coordinates -- LSP turns
 *        them directly into a diagnostic range.
 *
 *   Pre-Phase-1 the recoverable path silently returned NULL on
 *   isolated invalid sources and the panic-mode resync was patchy.
 *   These tests pin down the closed-loop contract so a regression
 *   in any of (lexer error reporting / parser panic-mode sync set /
 *   AST partial construction) shows up here.
 *
 *   The test only uses public APIs:
 *     - xr_compile_parser_open / xr_parser_set_error_callback
 *     - xr_compile_parse_recoverable
 *     - parser.had_error / parser.error_count / parser.max_errors
 *     - the AST_PROGRAM root structure
 */

#include "../test_framework.h"

#include "frontend/parser/xparse.h"
#include "frontend/parser/xast.h"
#include "frontend/parser/xtype_ref.h"
#include "base/xarena.h"
#include "base/xmalloc.h"
#include "toolchain/xcompiler_session.h"
#include "toolchain/xcompiler_arena_backing.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/* Fixtures                                                                */
/* ====================================================================== */

#define OWNER_CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
static XrCompileResources *g_resources = NULL;
static XrCompilerSession *g_session = NULL;
static XrCompileResourceStats g_baseline;

static void setup(void) {
    /* Each original test is one ordinary owner; repeated parses keep its ledger. */
    /* The original depth-overflow case includes nested arrow-head lookahead. */
    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    OWNER_CHECK(!g_resources && !g_session);
    OWNER_CHECK(xr_compile_resources_new(&limits, &g_resources) == XR_COMPILE_RESOURCE_OK);
    OWNER_CHECK(xr_compile_resources_stats(g_resources, &g_baseline) == XR_COMPILE_RESOURCE_OK);
    OWNER_CHECK(xr_compile_session_new(g_resources, &g_session) == XR_COMPILE_RESOURCE_OK);
}

static void teardown(void) {
    OWNER_CHECK(xr_compile_session_resource_status(g_session) == XR_COMPILE_RESOURCE_OK);
    OWNER_CHECK(!xr_compile_session_current_arena(g_session));
    xr_compile_session_free(g_session);
    g_session = NULL;
    XrCompileResourceStats observed = {0};
    OWNER_CHECK(xr_compile_resources_stats(g_resources, &observed) == XR_COMPILE_RESOURCE_OK);
    OWNER_CHECK(observed.held_bytes == g_baseline.held_bytes);
    printf("Recoverable fixed root allocated=%llu peak=%llu owner-live-baseline=%llu\n",
        (unsigned long long) observed.allocated_bytes, (unsigned long long) observed.peak_bytes,
         (unsigned long long) observed.held_bytes);
    xr_compile_resources_release(g_resources);
    g_resources = NULL;
}

// Diagnostic capture: collects every callback invocation so the test
// can assert on counts AND on the structural fields LSP relies on.
typedef struct DiagRecord {
    int line;
    int column;
    int end_line;
    int end_column;
    char message[256];
} DiagRecord;

#define DIAG_CAP 32

typedef struct DiagSink {
    DiagRecord records[DIAG_CAP];
    int count;
} DiagSink;

static void diag_callback(void *user_data, int line, int column, int end_line, int end_column,
                          const char *message, const XrParseFix *fix) {
    (void) fix;
    DiagSink *sink = (DiagSink *) user_data;
    if (sink->count >= DIAG_CAP)
        return;  // overflow -- assert in test
    DiagRecord *r = &sink->records[sink->count++];
    r->line = line;
    r->column = column;
    r->end_line = end_line;
    r->end_column = end_column;
    r->message[0] = '\0';
    if (message) {
        size_t n = strlen(message);
        if (n >= sizeof(r->message))
            n = sizeof(r->message) - 1;
        memcpy(r->message, message, n);
        r->message[n] = '\0';
    }
}

// The parser owns its scope; the caller retains the exact State-backed arena
// until all borrowed AST and diagnostic fields have been inspected.
typedef struct Reading {
    int max_errors;
    bool one_error_each;  // Report the first error of each statement only
    int calls;            // Calls that the parser showed to the observer
} Reading;
static XrCompileResourceStatus count_call(void *context, const XrParseCallSyntax *call) {
    OWNER_CHECK(call->node && call->boundary_count);
    ++((Reading *) context)->calls;
    return XR_COMPILE_RESOURCE_OK;
}
static AstNode *parse_reading(const char *source, Parser *out_parser, DiagSink *sink,
                              Reading *reading, XrArena **out_arena) {
    OWNER_CHECK(source && out_parser && sink && out_arena && !*out_arena);
    sink->count = 0;
    XrCompileState *state = xr_compile_session_compile_state(g_session);
    OWNER_CHECK(xr_compile_state_resources(state) == g_resources);
    void *memory = NULL;
    OWNER_CHECK(xr_compile_state_calloc(state, 1, sizeof(XrArena), &memory) == XR_COMPILE_RESOURCE_OK);
    XrArena *arena = memory;
    XrArenaBacking backing;
    OWNER_CHECK(xr_compiler_arena_state_backing(state, &backing) == XR_ARENA_OK);
    OWNER_CHECK(xr_arena_open(arena, XR_ARENA_SEGMENT_SIZE, &backing) == XR_ARENA_OK);
    OWNER_CHECK(xr_compiler_arena_matches_state(arena, state));
    *out_parser = (Parser) {0};
    OWNER_CHECK(xr_compile_parser_open(out_parser, g_session, source, "<test>", arena) == XR_PARSE_OK);
    xr_parser_set_error_callback(out_parser, diag_callback, sink, reading->max_errors);
    xr_parser_set_call_syntax_callback(out_parser, count_call, reading);
    out_parser->one_error_each = reading->one_error_each;
    AstNode *ast = NULL;
    XrParseStatus status = xr_compile_parse_recoverable(out_parser, &ast);
    if (status != XR_PARSE_OK && status != XR_PARSE_RECOVERED) {
        XrCompileResourceStats stats = {0};
        OWNER_CHECK(xr_compile_resources_stats(g_resources, &stats) == XR_COMPILE_RESOURCE_OK);
        fprintf(stderr, "Recoverable failure status=%u state=%u allocated=%llu peak=%llu diagnostics=%d\n",
            status, xr_compile_state_status(state), (unsigned long long) stats.allocated_bytes,
            (unsigned long long) stats.peak_bytes,  sink->count);
    }
    OWNER_CHECK(status == XR_PARSE_OK || status == XR_PARSE_RECOVERED);
    OWNER_CHECK(ast && ast->type == AST_PROGRAM && ast->as.program.arena == arena);
    OWNER_CHECK(!ast->as.program.owns_arena);
    OWNER_CHECK(out_parser->state == state && !out_parser->type_scope);
    OWNER_CHECK(!xr_compile_session_current_arena(g_session));
    OWNER_CHECK(xr_compile_session_resource_status(g_session) == XR_COMPILE_RESOURCE_OK);
    *out_arena = arena;
    return ast;
}

static AstNode *parse_recoverable(const char *source, Parser *out_parser, DiagSink *sink,
                                  int max_errors, XrArena **out_arena) {
    Reading reading = {.max_errors = max_errors};
    return parse_reading(source, out_parser, sink, &reading, out_arena);
}

// Release the borrowed AST only after the parser has closed its scopes.
static void release_arena(XrArena *arena) {
    if (!arena) return;
    xr_arena_destroy(arena);
    xr_compile_state_free(arena);
}

// Count how many top-level statements made it into the AST.
static int program_decl_count(AstNode *ast) {
    if (!ast || ast->type != AST_PROGRAM)
        return -1;
    return ast->as.program.count;
}

/* ====================================================================== */
/* Tests                                                                   */
/* ====================================================================== */

TEST(clean_source_no_errors) {
    // Baseline: clean source must produce an AST with 0 diagnostics
    // and parser.had_error == 0. This pins the "no false positives"
    // half of the contract.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var a = 1;\n"
                                     "var b = 2;\n"
                                     "fn f() { return a + b; }\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(parser.had_error, 0);
    ASSERT_EQ_INT(parser.error_count, 0);
    ASSERT_EQ_INT(sink.count, 0);
    ASSERT_EQ_INT(program_decl_count(ast), 3);
    release_arena(arena);
    teardown();
}

TEST(generic_closers_preserve_adjacent_assignment) {
    setup();
    Parser parser; DiagSink sink; XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var a:Array<i64>=[1]\n"
        "var b:Array<Array<i64>>=[[2]]\nvar shifted=8>>1\nvar compared=2>=1\n",
        &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(parser.had_error, 0);
    ASSERT_EQ_INT(sink.count, 0);
    ASSERT_EQ_INT(program_decl_count(ast), 4);
    VarDeclNode *a = &ast->as.program.statements[0]->as.var_decl;
    VarDeclNode *b = &ast->as.program.statements[1]->as.var_decl;
    ASSERT_EQ_INT(a->type_annotation->kind, XR_TREF_GENERIC);
    ASSERT_EQ_INT(b->type_annotation->children[0]->kind, XR_TREF_GENERIC);
    ASSERT_EQ_INT(a->initializer->type, AST_ARRAY_LITERAL);
    ASSERT_EQ_INT(b->initializer->type, AST_ARRAY_LITERAL);
    ASSERT_EQ_INT(ast->as.program.statements[2]->as.var_decl.initializer->type, AST_BINARY_RSHIFT);
    ASSERT_EQ_INT(ast->as.program.statements[3]->as.var_decl.initializer->type, AST_BINARY_GE);
    release_arena(arena);
    arena = NULL;
    ast = parse_recoverable("var extra:Array<i64>>=[1]\n", &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(sink.count > 0);
    ASSERT_TRUE(parser.had_error);
    release_arena(arena); teardown();
}

TEST(invalid_utf8_source_reports_lexer_diagnostic) {
    setup();
    static const unsigned char source[] = {'v', 'a', 'r', ' ', 'a', '=', '1',         '\n', 'v',
                                  'a', 'r', ' ', 'b', '=', ' ', 0x80, '\n', 'v',
                                  'a', 'r', ' ', 'c', '=', '2', '\n',        '\0'};
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable((const char *) source, &parser, &sink, 1, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(parser.had_error, 1);
    ASSERT_TRUE(parser.error_count >= 1);
    ASSERT_TRUE(sink.count >= 1);
    ASSERT_EQ_INT(sink.records[0].line, 2);
    ASSERT_TRUE(strcmp(sink.records[0].message, "source must be valid UTF-8") == 0);

    release_arena(arena);
    teardown();
}

TEST(returns_partial_ast_on_error) {
    // The defining property of xr_parse_recoverable: even when the
    // source has a syntax error, the function MUST return an
    // AST_PROGRAM root (not NULL). LSP relies on this to surface
    // partial symbols while the user is still typing.
    setup();
    Parser parser;
    DiagSink sink;
    // Deliberately broken: `var x =` has no expression. The parser
    // must report it AND keep going for the next two decls.
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var x =\n"
                                     "var y = 2;\n"
                                     "var z = 3;\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(ast->type, AST_PROGRAM);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(parser.error_count >= 1);
    ASSERT_TRUE(sink.count >= 1);
    release_arena(arena);
    teardown();
}

TEST(resync_after_error_keeps_following_decls) {
    // Panic-mode resynchronisation must allow the parser to recover at
    // the next statement boundary. With ONE bad declaration in the
    // middle, the surrounding two clean ones must still appear in
    // the AST. Without resync, a typo would silently hide every
    // symbol below it -- a known LSP-killing bug pre-Phase-1.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var good_before = 1;\n"
                                     "var *** = ;\n"  // pure garbage -- multiple syntax errors
                                     "var good_after = 3;\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);

    int decls = program_decl_count(ast);
    // The middle (broken) decl may produce 0, 1, or "garbage" nodes
    // depending on resync granularity. The contract is only that
    // BOTH surrounding clean declarations land in the AST -- so we
    // require at least 2 decls.
    ASSERT_TRUE(decls >= 2);
    release_arena(arena);
    teardown();
}

TEST(multiple_errors_collected) {
    // The error callback must fire ONCE PER DIAGNOSTIC. A pre-
    // Phase-1 bug suppressed every error after the first by
    // staying in panic_mode forever. This test pins down "many
    // separate errors -> many separate callback hits".
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var a = ;\n"   // error 1
                                     "var b = ;\n"   // error 2
                                     "var c = ;\n",  // error 3
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(sink.count >= 3);
    ASSERT_EQ_INT(parser.error_count, sink.count);

    // Each diagnostic must carry coordinates LSP can convert:
    //   - line >= 1 (1-indexed; LSP later subtracts 1 itself)
    //   - column >= 0 (synthetic anchors at EOL emit column=0,
    //     which LSP maps to character=0 -- still valid)
    //   - end_line >= line (range cannot run backwards)
    //   - message non-empty
    for (int i = 0; i < sink.count; i++) {
        ASSERT_TRUE(sink.records[i].line >= 1);
        ASSERT_TRUE(sink.records[i].column >= 0);
        ASSERT_TRUE(sink.records[i].end_line >= sink.records[i].line);
        ASSERT_TRUE(sink.records[i].message[0] != '\0');
    }
    release_arena(arena);
    teardown();
}

TEST(max_errors_caps_callback_count) {
    // `max_errors` must be respected so a hugely broken source
    // does not flood the LSP transport. The cap is on CALLBACK
    // invocations; the parser may continue internally to keep the
    // AST consistent, but no more than `max_errors` diagnostics
    // are forwarded to the user.
    setup();
    Parser parser;
    DiagSink sink;
    // 8 broken decls; cap at 3.
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var a = ;\n"
                                     "var b = ;\n"
                                     "var c = ;\n"
                                     "var d = ;\n"
                                     "var e = ;\n"
                                     "var f = ;\n"
                                     "var g = ;\n"
                                     "var h = ;\n",
                                     &parser, &sink, 3, &arena);

    ASSERT_NOT_NULL(ast);
    // Some implementations include a final "too many errors" note
    // beyond max_errors; allow that single overflow but no more.
    ASSERT_TRUE(sink.count >= 1);
    ASSERT_TRUE(sink.count <= 4);
    release_arena(arena);
    teardown();
}

TEST(broken_function_body_does_not_eat_following_decls) {
    // A specific LSP-killer scenario: a half-typed function body
    // would historically swallow everything until EOF because the
    // resync set lacked `}` or `fn`. This test asserts the modern
    // resync set does the right thing: the var following `fn f`
    // still lands in the AST.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("fn f() {\n"
                                     "    var oops =\n"  // missing expression + missing `;`
                                     "}\n"
                                     "var after = 99;\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(program_decl_count(ast) >= 2);
    release_arena(arena);
    teardown();
}

TEST(empty_and_whitespace_source_no_error) {
    // Edge: empty source / pure-whitespace source must NOT trigger
    // an error. The recoverable parser is the LSP path -- a buffer
    // that the user just opened is empty for a few keystrokes and
    // must not show diagnostics.
    setup();

    {
        Parser parser;
        DiagSink sink;
        XrArena *arena = NULL;
        AstNode *ast = parse_recoverable("", &parser, &sink, 0, &arena);
        ASSERT_NOT_NULL(ast);
        ASSERT_EQ_INT(ast->type, AST_PROGRAM);
        ASSERT_EQ_INT(parser.had_error, 0);
        ASSERT_EQ_INT(sink.count, 0);
        ASSERT_EQ_INT(program_decl_count(ast), 0);
        release_arena(arena);
    }

    {
        Parser parser;
        DiagSink sink;
        XrArena *arena = NULL;
        AstNode *ast = parse_recoverable("   \n\n\t  \n", &parser, &sink, 0, &arena);
        ASSERT_NOT_NULL(ast);
        ASSERT_EQ_INT(parser.had_error, 0);
        ASSERT_EQ_INT(sink.count, 0);
        release_arena(arena);
    }
    teardown();
}

TEST(error_coordinates_in_source_bounds) {
    // Stronger structural check: every reported diagnostic's
    // (line, column) must point INSIDE the source buffer. A
    // pre-Phase-1 bug emitted (line=0, column=0) for "synthetic"
    // errors which broke LSP range conversion.
    setup();
    Parser parser;
    DiagSink sink;
    const char *src = "var a = 1;\n"
                      "var b = ;\n"  // error here at line 2
                      "var c = 3;\n";
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable(src, &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(sink.count >= 1);
    // Count newlines to find max line.
    int max_line = 1;
    for (const char *p = src; *p; p++)
        if (*p == '\n')
            max_line++;
    for (int i = 0; i < sink.count; i++) {
        ASSERT_TRUE(sink.records[i].line >= 1);
        ASSERT_TRUE(sink.records[i].line <= max_line);
    }
    release_arena(arena);
    teardown();
}

TEST(deep_expression_reports_error_instead_of_crashing) {
    // Deep expression nesting is user-controlled input in the CLI and LSP.
    // The parser must turn it into a normal diagnostic instead of exhausting
    // the host C stack.
    setup();
    const int depth = XR_PARSER_MAX_DEPTH + 1;
    const char *prefix = "var x = ";
    const char *suffix = "1;\n";
    size_t prefix_len = strlen(prefix);
    size_t suffix_len = strlen(suffix);
    size_t total = prefix_len + (size_t) depth * 2 + suffix_len + 1;
    char *src = (char *) xr_malloc(total);
    ASSERT_NOT_NULL(src);

    size_t pos = 0;
    memcpy(src + pos, prefix, prefix_len);
    pos += prefix_len;
    for (int i = 0; i < depth; i++)
        src[pos++] = '(';
    src[pos++] = '1';
    for (int i = 0; i < depth; i++)
        src[pos++] = ')';
    src[pos++] = ';';
    src[pos++] = '\n';
    src[pos] = '\0';

    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable(src, &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);
    bool found = false;
    for (int i = 0; i < sink.count; i++) {
        if (strstr(sink.records[i].message, "expression nesting too deep") != NULL) {
            found = true;
            break;
        }
    }
    ASSERT_TRUE(found);

    release_arena(arena);
    xr_free(src);
    teardown();
}

TEST(select_closed_missing_receiver_keeps_following_declaration) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("select {\n"
                                     "    closed => {}\n"
                                     "}\n"
                                     "var after = 1\n",
                                     &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(sink.count >= 1);
    ASSERT_EQ_INT(sink.records[0].line, 2);
    ASSERT_TRUE(strstr(sink.records[0].message, "expected a channel after 'closed'") != NULL);
    ASSERT_TRUE(program_decl_count(ast) >= 1);
    AstNode *after = ast->as.program.statements[ast->as.program.count - 1];
    ASSERT_EQ_INT(after->type, AST_VAR_DECL);
    ASSERT_STR_EQ(after->as.var_decl.name, "after");
    release_arena(arena);
    teardown();
}

TEST(malformed_match_arrow_recovers_without_null_assignment_lhs) {
    // Separated `= >` tokens are not the `=>` match-arm delimiter.
    // Error recovery reaches the `=` token after rejecting the arm pattern;
    // it must not call the assignment infix parser with a NULL left operand.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("fn f(x) {\n"
                                     "    return match (x) {\n"
                                     "        _ = > null,\n"
                                     "    }\n"
                                     "}\n"
                                     "var after = 1\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);

    release_arena(arena);
    teardown();
}

TEST(malformed_type_list_recovers_without_unbounded_growth) {
    // A missing comma followed by a malformed struct type used to leave the
    // current token unchanged while both field/type arrays doubled forever.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("fn f() -> (string, str{ni ) {\n"
                                     "    return ()\n"
                                     "}\n"
                                     "var after = 1\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);

    release_arena(arena);
    teardown();
}

TEST(invalid_loop_label_recovers_without_revisiting_tokens) {
    // A name/colon pair immediately after a malformed declaration used to be
    // restored to its checkpoint after reporting the invalid label, so the
    // recoverable loop emitted the same diagnostic forever.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("fn value()up: (string) {\n"
                                     "    return \"ok\"\n"
                                     "}\n"
                                     "var after = 1\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);

    release_arena(arena);
    teardown();
}

static void member_counts(AstNode *type, int *fields, int *methods) {
    const bool is_class = type->type == AST_CLASS_DECL;
    OWNER_CHECK(is_class || type->type == AST_STRUCT_DECL);
    *fields = is_class ? type->as.class_decl.field_count : type->as.struct_decl.field_count;
    *methods = is_class ? type->as.class_decl.method_count : type->as.struct_decl.method_count;
}

TEST(rejected_member_keeps_the_members_around_it) {
    // `unsafe` without a field name on its line, as while typing, is rejected
    // without being taken. Behind a member that ends in a closing brace the
    // loop read it again forever.
    static const struct {
        const char *body;
        int fields, methods, mistakes;
    } cases[] = {
        {"    f() { }\n    unsafe\n    fn g() { }\n}\n", 0, 2, 1},
        {"    f() { }\n    unsafe\n    g() { }\n    x: i64\n}\n", 1, 2, 1},
        {"    f() { }\n    unsafe\n    @deprecated\n    g() { }\n}\n", 0, 2, 1},
        {"    x: i64 = one()\n    unsafe\n    g() { }\n}\n", 1, 1, 1},
        {"    unsafe\n    g() { }\n}\n", 0, 1, 1},
        {"    f() { }\n    unsafe g() { }\n    h() { }\n}\n", 0, 2, 1},
        {"    f() { }\n    unsafe }\n", 0, 1, 1},
        {"    f() { }\n    unsafe\n", 0, 1, 2},  // the closing brace is missing too
        {"    f() { }\n    unsafe", 0, 1, 2},
    };
    static const char *const kinds[] = {"class", "struct"};
    setup();
    for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            char source[256];
            snprintf(source, sizeof(source), "%s A {\n%s", kinds[k], cases[i].body);
            Parser parser;
            DiagSink sink;
            XrArena *arena = NULL;
            int fields = 0, methods = 0;
            AstNode *ast = parse_recoverable(source, &parser, &sink, 0, &arena);
            ASSERT_EQ_INT(program_decl_count(ast), 1);
            member_counts(ast->as.program.statements[0], &fields, &methods);
            ASSERT_EQ_INT(fields, cases[i].fields);
            ASSERT_EQ_INT(methods, cases[i].methods);
            ASSERT_EQ_INT(sink.count, cases[i].mistakes);
            ASSERT_TRUE(strstr(sink.records[0].message, "write an unsafe method as") != NULL);
            release_arena(arena);
        }
    }
    teardown();
}

TEST(misplaced_union_name_recovers_without_revisiting_tokens) {
    // `union` is a keyword, so this call starts a declaration. A body without
    // its closing brace used to diagnose the same token forever.
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("fn run() {\n"
                                     "    union(7)\n"
                                     "    if (true) { print(1) }\n"
                                     "    return\n"
                                     "}\n"
                                     "var after = 1\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1 && sink.count < 32);

    release_arena(arena);
    teardown();
}

TEST(override_modifier_has_exact_declaration_scope) {
    static const char *const rejected[] = {
        "class A { override static value() {} }",
        "class A { override static init() {} }",
        "class A { override init() {} }",
        "class A { override value: i64 }",
        "class A { override override value() {} }",
        "struct A { override value() {} }",
        "enum A { One; override value() {} }",
        "interface A { override value() }",
    };
    setup();
    for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
        Parser parser;
        DiagSink sink;
        XrArena *arena = NULL;
        parse_recoverable(rejected[i], &parser, &sink, 0, &arena);
        ASSERT_TRUE(parser.had_error != 0);
        ASSERT_TRUE(sink.count > 0);
        release_arena(arena);
    }
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("class A { protected override ref value() {} }\n"
                                     "var override = 42\n",
                                     &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(parser.had_error, 0);
    MethodDeclNode *method = &ast->as.program.statements[0]->as.class_decl.methods[0]->as.method_decl;
    ASSERT_TRUE(method->is_override);
    ASSERT_TRUE(method->is_protected);
    ASSERT_EQ_INT(method->receiver_mode, XR_PARAM_REF);
    release_arena(arena);
    teardown();
}

TEST(comparison_declarations_preserve_their_signature) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable(
        "struct V {\n"
        "    operator ==(a: V, b: V) -> bool { return true }\n"
        "    operator <(a: V, b: V) -> bool { return false }\n"
        "    static byName(a: V, b: V) -> bool { return true }\n"
        "}\n"
        "class Box { operator ==(a: Box, b: Box) -> bool { return true } }\n"
        "enum Tag { Empty, operator ==(a: Tag, b: Tag) -> bool { return true } }\n"
        "struct Pair<T> { operator ==(a: Pair<T>, b: Pair<T>) -> bool where T: Equal { return true } }\n",
        &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(sink.count, 0);
    ASSERT_EQ_INT(program_decl_count(ast), 4);
    AstNode **decls = ast->as.program.statements;
    ASSERT_EQ_INT(decls[0]->as.class_decl.method_count, 3);
    ASSERT_EQ_INT(decls[1]->as.class_decl.method_count, 1);
    ASSERT_EQ_INT(decls[2]->as.enum_decl.method_count, 1);
    ASSERT_EQ_INT(decls[3]->as.class_decl.method_count, 1);
    AstNode *operators[] = {decls[0]->as.class_decl.methods[0], decls[0]->as.class_decl.methods[1],
                            decls[1]->as.class_decl.methods[0], decls[2]->as.enum_decl.methods[0],
                            decls[3]->as.class_decl.methods[0]};
    for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); ++i) {
        MethodDeclNode *method = &operators[i]->as.method_decl;
        ASSERT_STR_EQ(method->name, i == 1 ? "<" : "==");
        ASSERT_EQ_INT(method->operator_kind, i == 1 ? AST_BINARY_LT : AST_BINARY_EQ);
        ASSERT_TRUE(method->is_static);
        ASSERT_EQ_INT(method->param_count, 2);
        ASSERT_EQ_INT(method->params[0]->passing_mode, XR_PARAM_READ);
        ASSERT_EQ_INT(method->params[1]->passing_mode, XR_PARAM_READ);
        ASSERT_EQ_INT(method->return_type->kind, XR_TREF_BOOL);
        ASSERT_NOT_NULL(method->body);
    }
    ASSERT_EQ_INT(operators[0]->line, 2);
    ASSERT_EQ_INT(operators[0]->column, 14);
    ASSERT_EQ_INT(operators[4]->as.method_decl.condition_count, 1);
    ASSERT_STR_EQ(decls[0]->as.class_decl.methods[2]->as.method_decl.name, "byName");
    ASSERT_EQ_INT(decls[0]->as.class_decl.methods[2]->as.method_decl.operator_kind, 0);
    release_arena(arena);
    teardown();
}

TEST(comparison_declarations_recover_at_the_next_member) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable(
        "struct V {\n"
        "    operator !=(a: V, b: V) -> bool { return true }\n"
        "    operator >(a: V, b: V) -> bool { return true }\n"
        "    operator <=(a: V, b: V) -> bool { return true }\n"
        "    operator >=(a: V, b: V) -> bool { return true }\n"
        "    operator ==(a: V) -> bool { return true }\n"
        "    operator ==(a: V, b: V) -> bool { return true }\n"
        "    operator <\n"
        "    value() -> i64 { return 1 }\n"
        "}\n"
        "enum Box { Empty,\n"
        "    operator ==\n"
        "    present() -> bool { return false }\n"
        "}\n", &parser, &sink, 0, &arena);
    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(sink.count, 7);
    ASSERT_EQ_INT(sink.records[0].line, 2);
    ASSERT_EQ_INT(sink.records[0].column, 5);
    ASSERT_STR_EQ(sink.records[0].message, "E0212: '!=' is the negation of '=='. Declare 'operator ==' instead");
    for (int i = 1; i < 4; ++i) {
        ASSERT_EQ_INT(sink.records[i].line, i + 2);
        ASSERT_EQ_INT(sink.records[i].column, 5);
        ASSERT_STR_EQ(sink.records[i].message, "E0212: this comparison follows from '<'. Declare 'operator <' instead");
    }
    ASSERT_EQ_INT(sink.records[4].line, 6);
    ASSERT_EQ_INT(sink.records[4].column, 14);
    ASSERT_NOT_NULL(strstr(sink.records[4].message, "two operands"));
    ASSERT_EQ_INT(sink.records[5].line, 8);
    ASSERT_EQ_INT(sink.records[6].line, 12);
    ASSERT_EQ_INT(program_decl_count(ast), 2);
    AstNode *type = ast->as.program.statements[0];
    ASSERT_EQ_INT(type->as.class_decl.method_count, 2);
    ASSERT_STR_EQ(type->as.class_decl.methods[0]->as.method_decl.name, "==");
    ASSERT_STR_EQ(type->as.class_decl.methods[1]->as.method_decl.name, "value");
    AstNode *enumeration = ast->as.program.statements[1];
    ASSERT_EQ_INT(enumeration->as.enum_decl.method_count, 1);
    ASSERT_STR_EQ(enumeration->as.enum_decl.methods[0]->as.method_decl.name, "present");
    release_arena(arena);
    teardown();
}

TEST(removed_oop_member_modifier_drops_invalid_member) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("class Shape {\n"
                                     "    final bad() { return 1; }\n"
                                     "    abstract gone() { return 2; }\n"
                                     "    virtual nope() { return 3; }\n"
                                     "    ok() -> i64 { return 4; }\n"
                                     "}\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(ast->type, AST_PROGRAM);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 3);
    ASSERT_EQ_INT(program_decl_count(ast), 1);

    AstNode *decl = ast->as.program.statements[0];
    ASSERT_NOT_NULL(decl);
    ASSERT_EQ_INT(decl->type, AST_CLASS_DECL);
    ASSERT_EQ_INT(decl->as.class_decl.method_count, 1);
    ASSERT_STR_EQ(decl->as.class_decl.methods[0]->as.method_decl.name, "ok");

    release_arena(arena);
    teardown();
}

TEST(removed_top_level_oop_modifier_drops_invalid_class) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("abstract class Bad {\n"
                                     "    ghost() { return 1; }\n"
                                     "}\n"
                                     "class Good {\n"
                                     "    ok() -> i64 { return 2; }\n"
                                     "}\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_EQ_INT(ast->type, AST_PROGRAM);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);
    ASSERT_EQ_INT(program_decl_count(ast), 1);

    AstNode *decl = ast->as.program.statements[0];
    ASSERT_NOT_NULL(decl);
    ASSERT_EQ_INT(decl->type, AST_CLASS_DECL);
    ASSERT_STR_EQ(decl->as.class_decl.name, "Good");
    ASSERT_EQ_INT(decl->as.class_decl.method_count, 1);

    release_arena(arena);
    teardown();
}

TEST(malformed_namespace_struct_literal_does_not_invent_field_or_hide_sibling) {
    setup();
    Parser parser;
    DiagSink sink;
    XrArena *arena = NULL;
    AstNode *ast = parse_recoverable("var broken = boxes.Box<i64>{: 1}\n"
                                     "var after = 4\n",
                                     &parser, &sink, 0, &arena);

    ASSERT_NOT_NULL(ast);
    ASSERT_TRUE(parser.had_error != 0);
    ASSERT_TRUE(sink.count >= 1);
    ASSERT_TRUE(program_decl_count(ast) >= 2);
    AstNode *broken = ast->as.program.statements[0];
    ASSERT_NOT_NULL(broken);
    ASSERT_EQ_INT(broken->type, AST_VAR_DECL);
    ASSERT_NOT_NULL(broken->as.var_decl.initializer);
    ASSERT_EQ_INT(broken->as.var_decl.initializer->type, AST_STRUCT_LITERAL);
    ASSERT_EQ_INT(broken->as.var_decl.initializer->as.struct_literal.field_count, 0);

    AstNode *after = ast->as.program.statements[ast->as.program.count - 1];
    ASSERT_NOT_NULL(after);
    ASSERT_EQ_INT(after->type, AST_VAR_DECL);
    ASSERT_STR_EQ(after->as.var_decl.name, "after");
    release_arena(arena);
    teardown();
}

TEST(rejected_operator_ends_its_expression) {
    // An operator that is rejected leaves no operand for the operator after it.
    static const char *const expressions[] = {
        "1++ ++", "1-- --", "x++ --", "x. ++", "x++ + 1", "x++.b", "x++[0]", "x++(1)",
        "x++ as i64", "x++ is i64", "x++ ? 1 : 2", "x++ ?? 2", "x++ = 3", "x++ += 3", "x++ .. 3", "x++!",
        "1 = = 3", "1 += = 3", "f() = += 3", "[1] = = 3",
    };
    static const char *const shapes[] = {
        "var y = %s\nvar after = 2\n",
        "f(%s)\nvar after = 2\n",
        "class A {\n  m() {\n    %s\n  }\n}\nvar after = 2\n",
    };
    setup();
    for (size_t s = 0; s < sizeof(shapes) / sizeof(shapes[0]); ++s) {
        for (size_t i = 0; i < sizeof(expressions) / sizeof(expressions[0]); ++i) {
            char source[128];
            snprintf(source, sizeof(source), shapes[s], expressions[i]);
            Parser parser;
            DiagSink sink;
            XrArena *arena = NULL;
            AstNode *ast = parse_recoverable(source, &parser, &sink, 0, &arena);
            ASSERT_NOT_NULL(ast);
            ASSERT_EQ_INT(parser.had_error, 1);
            ASSERT_TRUE(sink.count >= 1);
            ASSERT_TRUE(program_decl_count(ast) >= 1);
            AstNode *after = ast->as.program.statements[ast->as.program.count - 1];
            ASSERT_EQ_INT(after->type, AST_VAR_DECL);
            ASSERT_STR_EQ(after->as.var_decl.name, "after");
            release_arena(arena);
        }
    }
    teardown();
}

TEST(enum_lookahead_leaves_a_lexical_error_to_the_reader) {
    // The name before the bad token was looked at again and again from the same place.
    static const char *const sources[] = {
        "enum C { A, ) x` }\nvar after = 2\n",
        "enum C { A, B, x` }\nvar after = 2\n",
    };
    setup();
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        Parser parser;
        DiagSink sink;
        XrArena *arena = NULL;
        AstNode *ast = parse_recoverable(sources[i], &parser, &sink, 0, &arena);
        ASSERT_NOT_NULL(ast);
        ASSERT_EQ_INT(parser.had_error, 1);
        ASSERT_TRUE(sink.count <= 2);
        int lexical = 0;
        for (int r = 0; r < sink.count; ++r)
            lexical += strstr(sink.records[r].message, "Backtick") != NULL;
        ASSERT_EQ_INT(lexical, 1);
        AstNode *after = ast->as.program.statements[ast->as.program.count - 1];
        ASSERT_EQ_INT(after->type, AST_VAR_DECL);
        ASSERT_STR_EQ(after->as.var_decl.name, "after");
        release_arena(arena);
    }
    teardown();
}

TEST(one_error_of_each_statement_keeps_what_was_read) {
    setup();
    Parser parser;
    DiagSink sink;
    Reading reading = {.one_error_each = true};
    XrArena *arena = NULL;
    AstNode *ast = parse_reading(
        "fn one() {\n"
        "    var a = ;\n"
        "    var b = ;\n"
        "}\n"
        "fn two() -> i64 { return ) }\n"
        "var after = 1\n", &parser, &sink, &reading, &arena);
    ASSERT_EQ_INT(sink.count, 2);
    ASSERT_EQ_INT(sink.records[0].line, 2);
    ASSERT_EQ_INT(sink.records[1].line, 5);
    ASSERT_EQ_INT(program_decl_count(ast), 3);
    ASSERT_STR_EQ(ast->as.program.statements[0]->as.function_decl.name, "one");
    ASSERT_STR_EQ(ast->as.program.statements[1]->as.function_decl.name, "two");
    ASSERT_STR_EQ(ast->as.program.statements[2]->as.var_decl.name, "after");
    release_arena(arena);
    teardown();
}

TEST(a_missing_literal_is_only_a_mistake) {
    // What needs a literal used to decode the token that it met instead, and
    // that ended the reading of the whole text.
    static const char *const sources[] = {"@native", "@native(", "@native(x)", "extern fn f()\n", "extern", "import { a } from"};
    setup();
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        Parser parser;
        DiagSink sink;
        XrArena *arena = NULL;
        (void) parse_recoverable(sources[i], &parser, &sink, 0, &arena);
        ASSERT_TRUE(sink.count >= 1);
        release_arena(arena);
    }
    teardown();
}

TEST(a_call_read_with_a_mistake_is_not_observed) {
    // A parser that already recovers reports no second error, but the call is
    // as wrong as one with a reported error.
    static const struct {
        const char *source;
        int calls;
    } cases[] = {{"f(1, g(2))\n", 2}, {"f(1, g(\n", 0}, {"print(\"\nprint(a[\"", 0}, {"f(\"\nt(e['", 0}, {"f(;)\ng(1)\n", 1}};
    setup();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Parser parser;
        DiagSink sink;
        Reading reading = {0};
        XrArena *arena = NULL;
        (void) parse_reading(cases[i].source, &parser, &sink, &reading, &arena);
        ASSERT_EQ_INT(reading.calls, cases[i].calls);
        ASSERT_EQ_INT(sink.count > 0, i > 0);
        release_arena(arena);
    }
    teardown();
}

TEST(null_parser_returns_null_safely) {
    // NULL-safety: xr_parse_recoverable with NULL parser must NOT
    // crash. Callers (e.g. fuzz harness) rely on this for early-
    // exit on init failure.
    AstNode *ast = NULL;
    ASSERT_EQ_INT(xr_compile_parse_recoverable(NULL, &ast), XR_PARSE_BAD_ARGUMENT);
    ASSERT_NULL(ast);
}

/* ====================================================================== */
/* Driver                                                                  */
/* ====================================================================== */

TEST_MAIN_BEGIN()
RUN_TEST_SUITE("xr_parse_recoverable contract");
RUN_TEST(clean_source_no_errors);
RUN_TEST(generic_closers_preserve_adjacent_assignment);
RUN_TEST(invalid_utf8_source_reports_lexer_diagnostic);
RUN_TEST(returns_partial_ast_on_error);
RUN_TEST(resync_after_error_keeps_following_decls);
RUN_TEST(multiple_errors_collected);
RUN_TEST(max_errors_caps_callback_count);
RUN_TEST(broken_function_body_does_not_eat_following_decls);
RUN_TEST(empty_and_whitespace_source_no_error);
RUN_TEST(error_coordinates_in_source_bounds);
RUN_TEST(deep_expression_reports_error_instead_of_crashing);
RUN_TEST(select_closed_missing_receiver_keeps_following_declaration);
RUN_TEST(malformed_match_arrow_recovers_without_null_assignment_lhs);
RUN_TEST(malformed_type_list_recovers_without_unbounded_growth);
RUN_TEST(invalid_loop_label_recovers_without_revisiting_tokens);
RUN_TEST(rejected_member_keeps_the_members_around_it);
RUN_TEST(misplaced_union_name_recovers_without_revisiting_tokens);
RUN_TEST(override_modifier_has_exact_declaration_scope);
RUN_TEST(comparison_declarations_preserve_their_signature);
RUN_TEST(comparison_declarations_recover_at_the_next_member);
RUN_TEST(removed_oop_member_modifier_drops_invalid_member);
RUN_TEST(removed_top_level_oop_modifier_drops_invalid_class);
RUN_TEST(malformed_namespace_struct_literal_does_not_invent_field_or_hide_sibling);
RUN_TEST(rejected_operator_ends_its_expression);
RUN_TEST(enum_lookahead_leaves_a_lexical_error_to_the_reader);
RUN_TEST(one_error_of_each_statement_keeps_what_was_read);
RUN_TEST(a_missing_literal_is_only_a_mistake);
RUN_TEST(a_call_read_with_a_mistake_is_not_observed);
RUN_TEST(null_parser_returns_null_safely);
TEST_MAIN_END()
