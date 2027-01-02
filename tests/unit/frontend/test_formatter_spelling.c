/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_formatter_spelling.c - The formatter keeps what the source wrote
 *
 * KEY CONCEPT:
 *   One program can be written in many ways: an alias or the type it stands
 *   for, a constraint in the brackets or behind `where`, the words of a
 *   declaration in another order. The formatter moves blanks, line breaks,
 *   commas and semicolons, and writes functions of one expression as arrows.
 *   Everything else stays. Each case here is formatted twice.
 */

#include "../test_framework.h"

#include "frontend/format/xfmt.h"
#include "frontend/parser/xparse.h"
#include "frontend/parser/xast.h"
#include "toolchain/xcompiler_session.h"

#include <stdio.h>
#include <string.h>

/* The formatted text of `source`, or NULL. The caller frees it. */
static char *format(const char *source) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = NULL;
    XrCompilerSession *session = NULL;
    AstNode *ast = NULL;
    XrFmtOutput output = {0};
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) return NULL;
    if (xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK) {
        (void) xr_compile_parse_with_trivia(session, source, "spelling.xr", NULL, &ast);
        if (ast) (void) xr_compile_format_ast(xr_compile_session_compile_state(session), ast, NULL, &output);
        if (ast) xr_program_destroy(ast);
    }
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    return output.text;
}

static bool becomes(const char *source, const char *expected) {
    const char *text = source;
    bool equal = true;
    for (int round = 0; equal && round < 2; ++round) {
        char *out = format(text);
        equal = out && !strcmp(out, expected);
        if (!equal)
            fprintf(stderr, "--- round %d of\n%s\n--- expected\n%s\n--- found\n%s\n", round + 1, source, expected,
                    out ? out : "(no text)");
        xr_compile_resources_free(out);
        text = expected;
    }
    return equal;
}

#define CHECK_KEPT(...)                                                      \
    do {                                                                     \
        static const char *const kept[] = {__VA_ARGS__};                     \
        for (size_t i = 0; i < sizeof(kept) / sizeof(kept[0]); ++i)          \
            ASSERT_TRUE(becomes(kept[i], kept[i]));                          \
    } while (0)

TEST(literals_outside_expressions_keep_their_text) {
    CHECK_KEPT("var b: [u8; 0x10] = [0; 0x10]\n",
               "var c: [[i64; 0b11]; N + 0x2] = d\n",
               "struct A align(0x10) {\n    x: i64\n}\n",
               "@test(timeout: 1_000)\nfn a() {\n}\n",
               "@test(panics: \"E\\x30430\")\nfn a() {\n}\n",
               "@deprecated(\"use \\\"b\\\"\\x21\")\nfn a() {\n}\n",
               "@native(\"a\\x41\")\nfn a() -> i64\n",
               "import \"./a\\x41\" as b\n",
               "import { x, y as z } from \"./a\\x41\"\n",
               "export { x, y as z } from \"./a\\x41\"\n",
               "go(name: \"a\\x41\") f()\n",
               "asm {\n    \"a\\x41\"\n    \"b\"\n}\n",
               "fn f(x = 0x1, y = 'a', z: string = \"\\x41\") {\n}\n");
}

TEST(comparisons_keep_their_symbols_and_conditions) {
    ASSERT_TRUE(becomes("struct V{operator ==(a:V,b:V)->bool{return true}\n"
                        "operator <(a:V,b:V)->bool{return false}}\n",
                        "struct V {\n    operator ==(a: V, b: V) -> bool {\n        return true\n    }\n\n"
                        "    operator <(a: V, b: V) -> bool {\n        return false\n    }\n}\n"));
    CHECK_KEPT("class V {\n    operator ==(a: V, b: V) -> bool {\n        return true\n    }\n}\n",
               "@derive(Eq, Ord)\nstruct V {\n    n: i64\n}\n",
               "enum V {\n    One\n\n    operator ==(a: V, b: V) -> bool {\n        return true\n    }\n}\n",
               "struct V<T> {\n    operator ==(a: V<T>, b: V<T>) -> bool where T: Equal {\n"
               "        return true\n    }\n}\n");
}

TEST(aliases_of_types_keep_their_name) {
    CHECK_KEPT("type Mapper = fn(i64) -> i64\n\nfn f(m: Mapper) -> i64 {\n    return m(0xFF)\n}\n",
               "type StringList = Array<string>\nvar a: StringList = b\nvar c = f<StringList>(StringList())\n",
               "type A = i64\ntype B = A\ntype C = Array<B>\n\nfn f(a: C, b: B?, c: Map<A, C>) -> A {\n}\n",
               "type P<T> = (T, T)\ntype Q<T> = P<P<T>>\nvar a: Q<i64> = b\nvar c: [P<string>; 0x2] = d\n",
               "type U = i64 | string\nvar a: U | null = b\nvar c: U? = d\nvar e: Array<U?> = f\n",
               "type F = fn(i64)\nvar a: F? = b\nvar c: F | null = d\nvar e: fn(F) -> F = g\n",
               "type N = (fn(i64) -> i64)?\nvar a: N = b\n",
               "type T = i64\n\nfn f<T>(a: T) -> T {\n    return a\n}\n",
               "type E = m.X\n\nfn f() throws(E) -> m.X {\n    throw E.A\n}\n",
               "type S = string\nvar a = b as S\nvar c = b is S\n");
}

TEST(types_keep_their_parentheses_and_words) {
    CHECK_KEPT("var a: (string) = b\n",
               "var a: ((i64)) = b\n",
               "var a: (i64 | string)? = b\n",
               "var a: i64 | (string | null) = b\n",
               "var a: ((fn(i64) -> i64))? = b\n",
               "var a: fn(i64) -> (fn(i64) -> i64) = b\n",
               "var a: Array<(i64)> = b\n",
               "var a: (i64,) = b\n",
               "var a: ((i64, string))? = b\n",
               "fn f(a: suspend main fn(), b: escaping suspend sendable fn()) {\n}\n");
}

TEST(constraints_stay_where_they_are) {
    CHECK_KEPT("fn f<T: Eq & Hash, U>(a: T) -> U where U: Clone, T: Copy {\n}\n",
               "fn f<T>(a: T) where T: Eq, T: Hash {\n}\n",
               "fn f<T: Eq>(a: T) where T: Hash & Clone {\n}\n",
               "class A<T, U: Eq> extends B implements C<T> where T: Eq, U: Clone {\n    x: T\n}\n",
               "class A {\n    f<T>(x: T) -> i64 where T: Eq {\n        return 1\n    }\n}\n",
               "struct A<T> where T: Eq {\n    x: T\n}\n",
               "interface A<T> where T: Eq {\n    f<U>(x: U) -> T where U: Hash\n}\n",
               "enum A<T> where T: Eq {\n    B,\n    C { x: T }\n}\n");
}

TEST(words_keep_their_order) {
    CHECK_KEPT("@derive(Hash, Clone, Eq)\nstruct A {\n    x: i64\n}\n",
               "@derive(Eq, Hash, Clone)\nstruct A {\n    x: i64\n}\n",
               "@native(\"a\", suspends, ctfe)\nfn a() -> i64\n",
               "@native(\"a\", ctfe, suspends)\nfn a() -> i64\n",
               "go(pinned, name: \"a\", background) f()\n",
               "go(background, name: \"a\") f()\n",
               "go(name: \"\", pinned) f()\n",
               "unsafe extern \"C\" {\n    safe main fn a() blocks reenters\n    main safe fn b() reenters blocks\n}\n");
}

TEST(declarations_keep_their_shape) {
    CHECK_KEPT("extern \"C\" {\n    fn a(x: i32) -> i32\n    fn b()\n}\n\nextern \"C\" {\n    fn c()\n}\n",
               "import \"./b\" as b\nimport \"./c\"\nimport io as io\nimport io\n",
               "import { x as x, y } from io\n",
               "fn f([a, b]: Array<i64>, x: i64, (c, d): (i64, i64)) {\n    print(a)\n}\n",
               "var [a, , b] = c\nvar [d, _, e] = f\nvar (g, _) = h\nvar (i,) = j\n",
               "var [a, ,] = b\nvar [, c, , ,] = d\nvar [,] = e\nvar [, f] = g\n",
               "var a, b: i64\nvar c: i64\nvar d: i64\nvar (e, f): (i64, u8) = g\n",
               "fn f() {\n    var a, b, c: Array<i64>?\n    var d, e: bool\n    print(a)\n}\n",
               "class A {\n    f(x = 1, y: i64 = 2) {\n    }\n}\n",
               "interface A {\n    len() throws(E) -> i64\n    length() -> i64\n}\n");
}

TEST(branch_heads_with_literals_are_aligned) {
    ASSERT_TRUE(becomes("fn f(n: i64) -> string {\nreturn match (n) { 0x1 => \"a long result\", 2, 3 => \"b\", "
                        "0x10..0xFF => match (n) { 1 => \"\\x41\", _ => 'c' }, _ => \"d\" }\n}\n",
                        "fn f(n: i64) -> string {\n    return match (n) {\n"
                        "        0x1        => \"a long result\",\n"
                        "        2, 3       => \"b\",\n"
                        "        0x10..0xFF => match (n) {\n"
                        "            1 => \"\\x41\",\n"
                        "            _ => 'c',\n"
                        "        },\n"
                        "        _          => \"d\",\n"
                        "    }\n}\n"));
    ASSERT_TRUE(becomes("select {\na from b => { print(\"a long text\", 0x1000) }\nafter 0x10 => { print(1) }\n}\n",
                        "select {\n    a from b   => {\n        print(\"a long text\", 0x1000)\n    }\n"
                        "    after 0x10 => {\n        print(1)\n    }\n}\n"));
}

TEST(functions_of_one_expression_become_arrows) {
    static const struct { const char *source, *expected; } cases[] = {
        {"var f = fn(x) { return x }\n", "var f = x => x\n"},
        {"var f = (x) => { return 0xFF }\n", "var f = x => 0xFF\n"},
        {"var f = fn(x, y) { return y => { return \"\\x41\" } }\n", "var f = (x, y) => y => \"\\x41\"\n"},
        {"var f = x => { return { \"a\": x } }\n", "var f = x => ({ \"a\": x })\n"},
        {"var f = x => { return { \"a\": x }.size }\n", "var f = x => ({ \"a\": x }.size)\n"},
        {"var f = fn(x) -> i64 { return x }\n", "var f = fn(x) -> i64 {\n    return x\n}\n"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        ASSERT_TRUE(becomes(cases[i].source, cases[i].expected));
}

TEST(blocks_keep_their_lines) {
    ASSERT_TRUE(becomes("fn f() {\n  var a = \"\"\"\"\n      x \\x41\n        ${y}\n\n      \"\"\"\n      \"\"\"\"\n}\n",
                        "fn f() {\n    var a = \"\"\"\"\n    x \\x41\n      ${y}\n\n    \"\"\"\n    \"\"\"\"\n}\n"));
    ASSERT_TRUE(becomes("var a = br\"\"\"\"\"\n  \\x41\n    \"\"\"\"\n  \"\"\"\"\"\n",
                        "var a = br\"\"\"\n\\x41\n  \"\"\"\"\n\"\"\"\n"));
}

TEST_MAIN_BEGIN()
RUN_TEST_SUITE("formatter keeps the spelling of the source");
RUN_TEST(literals_outside_expressions_keep_their_text);
RUN_TEST(comparisons_keep_their_symbols_and_conditions);
RUN_TEST(aliases_of_types_keep_their_name);
RUN_TEST(types_keep_their_parentheses_and_words);
RUN_TEST(constraints_stay_where_they_are);
RUN_TEST(words_keep_their_order);
RUN_TEST(declarations_keep_their_shape);
RUN_TEST(branch_heads_with_literals_are_aligned);
RUN_TEST(functions_of_one_expression_become_arrows);
RUN_TEST(blocks_keep_their_lines);
TEST_MAIN_END()
