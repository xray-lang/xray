/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_formatter_comments.c - Every comment stays, wherever it stands
 *
 * KEY CONCEPT:
 *   A comment may stand between any two tokens. Formatting keeps every one,
 *   in order and next to the code it stood next to: at the end of a line, on
 *   lines of its own before what it introduces, or before a closing bracket.
 *   Formatting the result again changes nothing.
 */

#include "../test_framework.h"

#include "frontend/format/xfmt.h"
#include "frontend/parser/xparse.h"
#include "frontend/parser/xast.h"
#include "toolchain/xcompiler_session.h"
#include "xmalloc.h"

#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/* Fixtures                                                                */
/* ====================================================================== */

static XrCompileResources *g_resources;
static XrCompilerSession *g_session;
static void setup(void) {
    if (g_session) return;
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,true};
    ASSERT_EQ_INT(xr_compile_resources_new(&limits, &g_resources), XR_COMPILE_RESOURCE_OK);
    ASSERT_EQ_INT(xr_compile_session_new(g_resources, &g_session), XR_COMPILE_RESOURCE_OK);
}
static void teardown(void) {
    xr_compile_session_free(g_session); g_session = NULL;
    xr_compile_resources_release(g_resources); g_resources = NULL;
}
static AstNode *fixture_parse(XrCompilerSession *session, const char *source, const char *path) {
    AstNode *ast = NULL;
    (void)xr_compile_parse_with_trivia(session, source, path, NULL, &ast);
    return ast;
}
static char *fixture_format(AstNode *ast, const XrFmtConfig *config) {
    XrFmtOutput output = {0};
    (void)xr_compile_format_ast(xr_compile_session_compile_state(g_session), ast, config, &output);
    return output.text;
}


// Parse + format a snippet, returning a heap string the caller frees.
// On parse failure returns NULL so the test fails fast with a clear
// message via ASSERT_NOT_NULL().
static char *parse_and_format(const char *source) {
    AstNode *ast =
        fixture_parse(g_session, source, "<test>");
    if (!ast)
        return NULL;
    char *out = fixture_format(ast, NULL);
    xr_program_destroy(ast);
    return out;
}

// The formatted text is exactly `expected`, and formatting it again keeps it.
static void check_format_with(const char *source, const char *expected, const XrFmtConfig *config) {
    setup();
    const char *text = source;
    char *kept = NULL;
    for (int round = 0; round < 2; ++round) {
        AstNode *ast = fixture_parse(g_session, text, "<test>");
        ASSERT_NOT_NULL(ast);
        char *out = fixture_format(ast, config);
        xr_program_destroy(ast);
        ASSERT_NOT_NULL(out);
        ASSERT_STR_EQ(out, expected);
        xr_compile_resources_free(kept);
        text = kept = out;
    }
    xr_compile_resources_free(kept);
    teardown();
}
static void check_format(const char *source, const char *expected) {
    check_format_with(source, expected, NULL);
}

// strstr() but takes a length-bounded haystack for safety.
static bool contains(const char *haystack, const char *needle) {
    return haystack && needle && strstr(haystack, needle) != NULL;
}

/* ====================================================================== */
/* Tests                                                                   */
/* ====================================================================== */

TEST(override_modifier_round_trip) {
    setup();
    const char *source = "class Base { ref update() {} }\n"
                         "class Child extends Base { protected override ref update() {} }\n";
    char *first = parse_and_format(source);
    ASSERT_NOT_NULL(first);
    ASSERT_TRUE(contains(first, "protected override ref update()"));
    char *second = parse_and_format(first);
    ASSERT_NOT_NULL(second);
    ASSERT_STR_EQ(first, second);
    xr_compile_resources_free(first);
    xr_compile_resources_free(second);
    teardown();
}

TEST(leading_line_comment_preserved) {
    setup();
    const char *src = "// pre-amble\n"
                      "var x = 5;\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);
    // The pre-amble comment must precede the var on its own line.
    ASSERT_TRUE(contains(out, "// pre-amble\nvar x"));
    xr_compile_resources_free(out);
    teardown();
}

TEST(trailing_line_comment_preserved) {
    setup();
    const char *src = "var x = 5; // tail\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);
    // The trailing comment must live on the SAME line as the
    // statement body and use the canonical "  // tail" form (two-
    // space gap, line comment) before the terminating newline.
    ASSERT_TRUE(contains(out, "  // tail\n"));
    // No second copy on a separate line.
    ASSERT_FALSE(contains(out, "// tail\nvar"));
    xr_compile_resources_free(out);
    teardown();
}

TEST(trailing_comment_does_not_steal_next_line_leading) {
    setup();
    // A comment that lives on a line BY ITSELF must remain leading
    // for the NEXT statement, not trailing of the previous one.
    const char *src = "var x = 5;\n"
                      "// belongs to y\n"
                      "var y = 6;\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);

    // The comment must NOT be glued to `5;` as a trailing.
    ASSERT_FALSE(contains(out, "x = 5  // belongs"));
    // It must precede `y` on its own line.
    ASSERT_TRUE(contains(out, "// belongs to y\nvar y"));
    xr_compile_resources_free(out);
    teardown();
}

TEST(multiline_block_comment_stays_leading) {
    setup();
    // Multi-line `/* ... */` after a statement is NOT a trailing
    // candidate; it becomes the next statement's leading.
    const char *src = "var x = 5;\n"
                      "/* multi\n"
                      "   line */\n"
                      "var y = 6;\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);

    // Block comment must NOT be inlined as trailing.
    ASSERT_FALSE(contains(out, "x = 5  /*"));
    // It must appear before `y`.
    ASSERT_TRUE(contains(out, "*/\nvar y"));
    xr_compile_resources_free(out);
    teardown();
}

TEST(format_is_idempotent_with_comments) {
    setup();
    const char *src = "// header\n"
                      "var x = 5; // tail-x\n"
                      "var y = 6;\n"
                      "// before-z\n"
                      "var z = 7;\n";

    char *first = parse_and_format(src);
    ASSERT_NOT_NULL(first);

    char *second = parse_and_format(first);
    ASSERT_NOT_NULL(second);

    // Round-trip stability: re-formatting the formatted output must
    // produce byte-identical bytes (canonical form is a fixed point).
    ASSERT_STR_EQ(second, first);

    xr_compile_resources_free(first);
    xr_compile_resources_free(second);
    teardown();
}

TEST(trailing_comment_on_block_decl) {
    setup();
    // Trailing comments on closing braces of block-bodied declarations
    // must travel with the outer declaration, not the inner block.
    const char *src = "fn foo() {\n"
                      "    var x = 1;\n"
                      "} // end-foo\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(contains(out, "}  // end-foo\n"));
    xr_compile_resources_free(out);
    teardown();
}

TEST(reexport_format_preserves_module_identity_kind) {
    setup();
    const char *src = "export { Base64Options } from base64\n"
                      "export * from \"./local_vectors\"\n";
    char *out = parse_and_format(src);
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(contains(out, "export { Base64Options } from base64\n"));
    ASSERT_TRUE(contains(out, "export * from \"./local_vectors\"\n"));
    xr_compile_resources_free(out);
    teardown();
}

/* ====================================================================== */
/* Driver                                                                  */
/* ====================================================================== */

TEST(conditional_method_requirements_round_trip) {
    setup();
    const char *src = "struct Box<T> { value:T; checked<U>(other:U)->T where T:Sendable & Error,U:Sendable { return this.value } }\n"
                      "enum Choice<T> { Item { value:T }, static checked<U>(other:U)->U where T:Sendable,U:Error { return other } }\n";
    char *first = parse_and_format(src);
    ASSERT_NOT_NULL(first);
    ASSERT_TRUE(contains(first, "where T: Sendable & Error, U: Sendable"));
    ASSERT_TRUE(contains(first, "where T: Sendable, U: Error"));
    char *second = parse_and_format(first);
    ASSERT_NOT_NULL(second);
    ASSERT_STR_EQ(second, first);
    xr_compile_resources_free(second);
    xr_compile_resources_free(first);
    teardown();
}

/* ====================================================================== */
/* One test for each place                                                 */
/* ====================================================================== */

TEST(comments_of_enum_variants_and_methods) {
    check_format("enum Shape {\n"
                 "    // Dot has no size.\n"
                 "    Dot, // trailing dot\n"
                 "    // Line has one.\n"
                 "    Line { size: i64 } // trailing line\n"
                 "\n"
                 "    // area - What it covers.\n"
                 "    area() -> i64 { return 0 }\n"
                 "\n"
                 "    // Second comment.\n"
                 "    name() -> string { return \"s\" } // after\n"
                 "    // Last words.\n"
                 "}\n",
                 "enum Shape {\n"
                 "    // Dot has no size.\n"
                 "    Dot,  // trailing dot\n"
                 "    // Line has one.\n"
                 "    Line { size: i64 }  // trailing line\n"
                 "\n"
                 "    // area - What it covers.\n"
                 "    area() -> i64 {\n"
                 "        return 0\n"
                 "    }\n"
                 "\n"
                 "    // Second comment.\n"
                 "    name() -> string {\n"
                 "        return \"s\"\n"
                 "    }  // after\n"
                 "    // Last words.\n"
                 "}\n");
}

TEST(comments_of_plain_enum_values) {
    check_format("enum Level { // by urgency\n"
                 "    // least\n"
                 "    Low, /* low */\n"
                 "    High // high\n"
                 "    // no more levels\n"
                 "}\n",
                 "enum Level {  // by urgency\n"
                 "    // least\n"
                 "    Low,  /* low */\n"
                 "    High  // high\n"
                 "    // no more levels\n"
                 "}\n");
}

TEST(comments_of_interface_members) {
    check_format("interface Named { // role\n"
                 "    // name - The name.\n"
                 "    name() -> string // t\n"
                 "    // End.\n"
                 "}\n",
                 "interface Named {  // role\n"
                 "    // name - The name.\n"
                 "    name() -> string  // t\n"
                 "    // End.\n"
                 "}\n");
}

TEST(comments_of_class_members) {
    check_format("class C {\n"
                 "    // field\n"
                 "    x: i64 = 0 // tx\n"
                 "    // method\n"
                 "    get() -> i64 { return 1 } // tm\n"
                 "    // end of class\n"
                 "}\n",
                 "class C {\n"
                 "    // field\n"
                 "    x: i64 = 0  // tx\n"
                 "\n"
                 "    // method\n"
                 "    get() -> i64 {\n"
                 "        return 1\n"
                 "    }  // tm\n"
                 "    // end of class\n"
                 "}\n");
}

TEST(members_keep_the_order_that_their_comments_describe) {
    check_format("class C {\n"
                 "    // Reading.\n"
                 "    get() -> i64 { return this.x }\n"
                 "    // Storage.\n"
                 "    x: i64 = 0\n"
                 "}\n",
                 "class C {\n"
                 "    // Reading.\n"
                 "    get() -> i64 {\n"
                 "        return this.x\n"
                 "    }\n"
                 "\n"
                 "    // Storage.\n"
                 "    x: i64 = 0\n"
                 "}\n");
}

TEST(comments_of_match_arms) {
    check_format("fn f(n: i64) -> i64 {\n"
                 "    match (n) { // by value\n"
                 "        // one\n"
                 "        1 => { return 1 }, // t1\n"
                 "        // rest\n"
                 "        _ => { return 2 }\n"
                 "        // end match\n"
                 "    }\n"
                 "}\n",
                 "fn f(n: i64) -> i64 {\n"
                 "    match (n) {  // by value\n"
                 "        // one\n"
                 "        1 => {\n"
                 "            return 1\n"
                 "        },  // t1\n"
                 "        // rest\n"
                 "        _ => {\n"
                 "            return 2\n"
                 "        },\n"
                 "        // end match\n"
                 "    }\n"
                 "}\n");
}

TEST(comments_around_blocks) {
    check_format("fn f(a: bool) { // body\n"
                 "    if (a) { // yes\n"
                 "        print(1)\n"
                 "        // end of yes\n"
                 "    }\n"
                 "    // otherwise\n"
                 "    else {\n"
                 "        // nothing to do\n"
                 "    } // end if\n"
                 "    // end of body\n"
                 "}\n",
                 "fn f(a: bool) {  // body\n"
                 "    if (a) {  // yes\n"
                 "        print(1)\n"
                 "        // end of yes\n"
                 "    }\n"
                 "    // otherwise\n"
                 "    else {\n"
                 "        // nothing to do\n"
                 "    }  // end if\n"
                 "    // end of body\n"
                 "}\n");
}

TEST(comment_before_an_opening_brace_moves_inside) {
    check_format("fn f() // why\n"
                 "{ // first\n"
                 "    print(1)\n"
                 "}\n",
                 "fn f() {  // why\n"
                 "    // first\n"
                 "    print(1)\n"
                 "}\n");
}

TEST(comments_of_list_elements) {
    check_format("var a = [1, // one\n"
                 "    2, // two\n"
                 "    // the last\n"
                 "    3]\n"
                 "f(1, // first\n"
                 "  2)\n",
                 "var a = [\n"
                 "    1,  // one\n"
                 "    2,  // two\n"
                 "    // the last\n"
                 "    3\n"
                 "]\n"
                 "f(\n"
                 "    1,  // first\n"
                 "    2\n"
                 ")\n");
}

TEST(comments_inside_an_expression) {
    check_format("fn f(a: bool, b: bool) -> bool {\n"
                 "    return a || // left\n"
                 "        // right\n"
                 "        b\n"
                 "}\n"
                 "var n = xs.map(f) // each\n"
                 "    .filter(g) // some\n"
                 "var m = 1 /* and */ + 2\n",
                 "fn f(a: bool, b: bool) -> bool {\n"
                 "    return a ||  // left\n"
                 "        // right\n"
                 "        b\n"
                 "}\n"
                 "\n"
                 "var n = xs.map(f)  // each\n"
                 "    .filter(g)  // some\n"
                 "var m = 1 /* and */ + 2\n");
}

TEST(comments_inside_a_template_string) {
    check_format("var s = \"a ${ x /* the x */ } b // no comment\" // c\n",
                 "var s = \"a ${x /* the x */} b // no comment\"  // c\n");
}

TEST(comments_at_the_ends_of_a_file) {
    check_format("// only this\n", "// only this\n");
    check_format("/* first */ print(1)\n\n// tail\n// expect: 1\n",
                 "/* first */ print(1)\n// tail\n// expect: 1\n");
    check_format("print(1) // no line end", "print(1)  // no line end\n");
}

TEST(text_of_a_comment_is_kept) {
    check_format("//no space\n"
                 "///  doc\t \r\n"
                 "/* two\n"
                 "     lines */\n"
                 "/**/print(\"// text\") // a // b /* c\n",
                 "//no space\n"
                 "///  doc\n"
                 "/* two\n"
                 "     lines */\n"
                 "/**/ print(\"// text\")  // a // b /* c\n");
}

TEST(aligned_comments_keep_strings_apart) {
    XrFmtConfig config = xfmt_default_config;
    config.align_trailing_comments = 1;
    check_format_with("var a = 1 // one\n"
                      "var long = \"x // y\" // two\n"
                      "\n"
                      "var c = 3 // three\n"
                      "print(c)\n"
                      "print(a) // four\n",
                      "var a = 1            // one\n"
                      "var long = \"x // y\"  // two\n"
                      "var c = 3            // three\n"
                      "print(c)\n"
                      "print(a)  // four\n",
                      &config);
}

/* Code that the formatter once dropped or changed. */
TEST(parts_of_a_program_are_kept) {
    check_format("const N = 4\n"
                 "class Node {\n"
                 "    weak parent: Node?\n"
                 "    private weak next: Node?\n"
                 "    private unsafe held: i64\n"
                 "}\n"
                 "fn f(a: [u8; N * 2], b: fn([u8; N]) -> (i64,)) -> (i64,) {\n"
                 "    for (var i: u8 = 0; i < 3; i++) { print(i) }\n"
                 "    var c = Color.Red; { print(c) }\n"
                 "    return (1,)\n"
                 "}\n"
                 "enum Color implements Named, Shown { Red }\n"
                 "type Either = (fn() -> i64) | bool\n",
                 "const N = 4\n"
                 "\n"
                 "class Node {\n"
                 "    weak parent: Node?\n"
                 "    private weak next: Node?\n"
                 "    private unsafe held: i64\n"
                 "}\n"
                 "\n"
                 "fn f(a: [u8; N * 2], b: fn([u8; N]) -> (i64,)) -> (i64,) {\n"
                 "    for (var i: u8 = 0; i < 3; i++) {\n"
                 "        print(i)\n"
                 "    }\n"
                 "    var c = Color.Red;\n"
                 "    {\n"
                 "        print(c)\n"
                 "    }\n"
                 "    return (1,)\n"
                 "}\n"
                 "\n"
                 "enum Color implements Named, Shown {\n"
                 "    Red\n"
                 "}\n"
                 "\n"
                 "type Either = (fn() -> i64) | bool\n");
}

TEST_MAIN_BEGIN()
RUN_TEST_SUITE("Formatter comments");
RUN_TEST(comments_of_enum_variants_and_methods);
RUN_TEST(comments_of_plain_enum_values);
RUN_TEST(comments_of_interface_members);
RUN_TEST(comments_of_class_members);
RUN_TEST(members_keep_the_order_that_their_comments_describe);
RUN_TEST(comments_of_match_arms);
RUN_TEST(comments_around_blocks);
RUN_TEST(comment_before_an_opening_brace_moves_inside);
RUN_TEST(comments_of_list_elements);
RUN_TEST(comments_inside_an_expression);
RUN_TEST(comments_inside_a_template_string);
RUN_TEST(comments_at_the_ends_of_a_file);
RUN_TEST(text_of_a_comment_is_kept);
RUN_TEST(aligned_comments_keep_strings_apart);
RUN_TEST(parts_of_a_program_are_kept);
RUN_TEST(override_modifier_round_trip);
RUN_TEST(conditional_method_requirements_round_trip);
RUN_TEST(leading_line_comment_preserved);
RUN_TEST(trailing_line_comment_preserved);
RUN_TEST(trailing_comment_does_not_steal_next_line_leading);
RUN_TEST(multiline_block_comment_stays_leading);
RUN_TEST(format_is_idempotent_with_comments);
RUN_TEST(trailing_comment_on_block_decl);
RUN_TEST(reexport_format_preserves_module_identity_kind);
TEST_MAIN_END()
