/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lexer.c - Unit tests for lexical analyzer
 */

#include "../test_framework.h"
#include "lexer_fixture_owner.h"
#include "base/xutf8.h"
#include "xlex.h"
#include "xlookalike.h"

/* ========== Helper Functions ========== */

static Token scan_single(const char *source) {
    Scanner scanner;
    lexer_scanner_open(&scanner, source, false);
    return xr_scanner_scan(&scanner);
}

static void assert_token(Token t, XrTokenType expected_type, const char *expected_text) {
    ASSERT_EQ_INT(t.type, expected_type);
    if (expected_text) {
        ASSERT_EQ_INT(t.length, (int) strlen(expected_text));
        ASSERT_TRUE(strncmp(t.start, expected_text, t.length) == 0);
    }
}

static void assert_error_token(Token t, const char *expected_text, const char *expected_message) {
    assert_token(t, TK_ERROR, expected_text);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strcmp(t.error_message, expected_message) == 0);
}

/* ========== Single Character Token Tests ========== */

TEST(lexer_single_chars) {
    assert_token(scan_single("("), TK_LPAREN, "(");
    assert_token(scan_single(")"), TK_RPAREN, ")");
    assert_token(scan_single("{"), TK_LBRACE, "{");
    assert_token(scan_single("}"), TK_RBRACE, "}");
    assert_token(scan_single("["), TK_LBRACKET, "[");
    assert_token(scan_single("]"), TK_RBRACKET, "]");
    assert_token(scan_single(","), TK_COMMA, ",");
    assert_token(scan_single(":"), TK_COLON, ":");
    assert_token(scan_single(";"), TK_SEMICOLON, ";");
    assert_token(scan_single("+"), TK_PLUS, "+");
    assert_token(scan_single("-"), TK_MINUS, "-");
    assert_token(scan_single("*"), TK_STAR, "*");
    assert_token(scan_single("/"), TK_SLASH, "/");
    assert_token(scan_single("%"), TK_PERCENT, "%");
}

/* ========== Comparison Operator Tests ========== */

TEST(lexer_comparison_ops) {
    assert_token(scan_single("=="), TK_EQ, "==");
    assert_token(scan_single("!="), TK_NE, "!=");
    assert_error_token(scan_single("==="),
                       "===", "strict equality operator '===' was removed; use '=='");
    assert_error_token(scan_single("!=="),
                       "!==", "strict inequality operator '!==' was removed; use '!='");
    assert_token(scan_single("<"), TK_LT, "<");
    assert_token(scan_single("<="), TK_LE, "<=");
    assert_token(scan_single(">"), TK_GT, ">");
    assert_token(scan_single(">="), TK_GE, ">=");
}

TEST(lexer_type_and_value_arrows_use_longest_match) {
    Scanner scanner;
    lexer_scanner_open(&scanner, "-> => >= == = >", false);
    const XrTokenType expected[] = {
        TK_ARROW, TK_FAT_ARROW, TK_GE, TK_EQ, TK_ASSIGN, TK_GT, TK_EOF
    };
    const int widths[] = {2, 2, 2, 2, 1, 1, 0};
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        Token token = xr_scanner_scan(&scanner);
        ASSERT_EQ_INT(token.type, expected[i]);
        ASSERT_EQ_INT(token.length, widths[i]);
    }
}

/* ========== Assignment Operator Tests ========== */

TEST(lexer_assignment_ops) {
    assert_token(scan_single("="), TK_ASSIGN, "=");
    assert_token(scan_single("+="), TK_PLUS_ASSIGN, "+=");
    assert_token(scan_single("-="), TK_MINUS_ASSIGN, "-=");
    assert_token(scan_single("*="), TK_MUL_ASSIGN, "*=");
    assert_token(scan_single("/="), TK_DIV_ASSIGN, "/=");
    assert_token(scan_single("%="), TK_MOD_ASSIGN, "%=");
}

/* ========== Logical Operator Tests ========== */

TEST(lexer_logical_ops) {
    assert_token(scan_single("&&"), TK_AND, "&&");
    assert_token(scan_single("||"), TK_OR, "||");
    assert_token(scan_single("!"), TK_NOT, "!");
}

/* ========== Bitwise Operator Tests ========== */

TEST(lexer_bitwise_ops) {
    assert_token(scan_single("&"), TK_AMP, "&");
    assert_token(scan_single("|"), TK_PIPE,
                 "|");  // TK_PIPE used for both bitwise or and union type
    assert_token(scan_single("^"), TK_CARET, "^");
    assert_token(scan_single("~"), TK_TILDE, "~");
    assert_token(scan_single("<<"), TK_LSHIFT, "<<");
    assert_token(scan_single(">>"), TK_RSHIFT, ">>");
}

/* ========== Increment/Decrement Tests ========== */

TEST(lexer_inc_dec) {
    assert_token(scan_single("++"), TK_INC, "++");
    assert_token(scan_single("--"), TK_DEC, "--");
}

/* ========== Keyword Tests ========== */

TEST(lexer_keywords) {
    assert_token(scan_single("var"), TK_VAR, "var");
    assert_token(scan_single("let"), TK_NAME, "let");
    assert_token(scan_single("const"), TK_CONST, "const");
    assert_token(scan_single("fn"), TK_FN, "fn");
    assert_token(scan_single("return"), TK_RETURN, "return");
    assert_token(scan_single("if"), TK_IF, "if");
    assert_token(scan_single("else"), TK_ELSE, "else");
    assert_token(scan_single("while"), TK_WHILE, "while");
    assert_token(scan_single("for"), TK_FOR, "for");
    assert_token(scan_single("in"), TK_IN, "in");
    assert_token(scan_single("break"), TK_BREAK, "break");
    assert_token(scan_single("continue"), TK_CONTINUE, "continue");
    assert_token(scan_single("true"), TK_TRUE, "true");
    assert_token(scan_single("false"), TK_FALSE, "false");
    assert_token(scan_single("null"), TK_NULL, "null");
}

TEST(lexer_class_keywords) {
    assert_token(scan_single("class"), TK_CLASS, "class");
    assert_token(scan_single("extends"), TK_EXTENDS, "extends");
    assert_token(scan_single("constructor"), TK_NAME, "constructor");
    assert_token(scan_single("this"), TK_THIS, "this");
    assert_token(scan_single("new"), TK_NEW, "new");
    assert_token(scan_single("static"), TK_STATIC, "static");
}

TEST(lexer_coro_keywords) {
    assert_token(scan_single("go"), TK_GO, "go");
    assert_token(scan_single("await"), TK_AWAIT, "await");
    assert_token(scan_single("select"), TK_SELECT, "select");
    assert_token(scan_single("defer"), TK_DEFER, "defer");
}

TEST(lexer_other_keywords) {
    assert_token(scan_single("try"), TK_TRY, "try");
    assert_token(scan_single("catch"), TK_CATCH, "catch");
    assert_token(scan_single("throw"), TK_THROW, "throw");
    assert_token(scan_single("import"), TK_IMPORT, "import");
    assert_token(scan_single("export"), TK_EXPORT, "export");
    assert_token(scan_single("match"), TK_MATCH, "match");
    assert_token(scan_single("enum"), TK_ENUM, "enum");
}

/* ========== Integer Literal Tests ========== */

TEST(lexer_int_literals) {
    Token t;

    t = scan_single("0");
    assert_token(t, TK_LITERAL_INT, "0");

    t = scan_single("123");
    assert_token(t, TK_LITERAL_INT, "123");

    t = scan_single("999999");
    assert_token(t, TK_LITERAL_INT, "999999");
}

TEST(lexer_number_followed_by_name) {
    Scanner scanner;
    lexer_scanner_open(&scanner, "5n 0xFFn 0b10n 0o77n 1.5n 1e2n 7nsec 7 ns", false);
    const char *integers[] = {"5", "0xFF", "0b10", "0o77"};
    for (size_t i = 0; i < sizeof(integers) / sizeof(integers[0]); ++i) {
        assert_token(xr_scanner_scan(&scanner), TK_LITERAL_INT, integers[i]);
        assert_token(xr_scanner_scan(&scanner), TK_NAME, "n");
    }
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_FLOAT, "1.5");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "n");
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_FLOAT, "1e2");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "n");
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_INT, "7");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "nsec");
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_INT, "7");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "ns");
    assert_token(xr_scanner_scan(&scanner), TK_EOF, NULL);
}

TEST(lexer_duration_literals) {
    Scanner scanner;
    lexer_scanner_open(&scanner, "7ns 1_000us 100ms 1.5s 10min 24h 0x5d 1e3s 0b11ms", false);
    const char *durations[] = {"7ns", "1_000us", "100ms", "1.5s", "10min", "24h"};
    for (size_t i = 0; i < sizeof(durations) / sizeof(durations[0]); ++i)
        assert_token(xr_scanner_scan(&scanner), TK_LITERAL_DURATION, durations[i]);
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_INT, "0x5d");
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_FLOAT, "1e3");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "s");
    assert_token(xr_scanner_scan(&scanner), TK_LITERAL_INT, "0b11");
    assert_token(xr_scanner_scan(&scanner), TK_NAME, "ms");
    assert_token(xr_scanner_scan(&scanner), TK_EOF, NULL);
}

TEST(lexer_hex_literals) {
    Token t;

    t = scan_single("0x0");
    assert_token(t, TK_LITERAL_INT, "0x0");

    t = scan_single("0xFF");
    assert_token(t, TK_LITERAL_INT, "0xFF");

    t = scan_single("0xABCDEF");
    assert_token(t, TK_LITERAL_INT, "0xABCDEF");
}

/* ========== Float Literal Tests ========== */

TEST(lexer_float_literals) {
    Token t;

    t = scan_single("3.14");
    assert_token(t, TK_LITERAL_FLOAT, "3.14");

    t = scan_single("0.5");
    assert_token(t, TK_LITERAL_FLOAT, "0.5");

    t = scan_single("1e10");
    assert_token(t, TK_LITERAL_FLOAT, "1e10");

    t = scan_single("1.5e-3");
    assert_token(t, TK_LITERAL_FLOAT, "1.5e-3");
}

/* ========== String Literal Tests ========== */

TEST(lexer_string_literals) {
    Token t;

    t = scan_single("\"hello\"");
    assert_token(t, TK_LITERAL_STRING, "\"hello\"");

    t = scan_single("\"\"");
    assert_token(t, TK_LITERAL_STRING, "\"\"");
}

TEST(lexer_rune_literals) {
    Token t;

    t = scan_single("'a'");
    assert_token(t, TK_LITERAL_RUNE, "'a'");

    t = scan_single("'\\n'");
    assert_token(t, TK_LITERAL_RUNE, "'\\n'");

    t = scan_single("'\\u{1F600}'");
    assert_token(t, TK_LITERAL_RUNE, "'\\u{1F600}'");
}

TEST(lexer_raw_single_quote_removed) {
    Token t = scan_single("r'abc'");
    assert_error_token(t, "r'", "single-quoted raw strings were removed; use r\"...\"");
}

TEST(lexer_string_escapes) {
    Token t;

    t = scan_single("\"hello\\nworld\"");
    assert_token(t, TK_LITERAL_STRING, "\"hello\\nworld\"");

    t = scan_single("\"tab\\there\"");
    assert_token(t, TK_LITERAL_STRING, "\"tab\\there\"");

    t = scan_single("\"quote\\\"inside\"");
    assert_token(t, TK_LITERAL_STRING, "\"quote\\\"inside\"");
}

TEST(lexer_invalid_utf8_source_uses_shared_diagnostic_span) {
    static const char source[] = {'v', 'a',         'r',         ' ',         's', '=',
                                  '"', (char) 0xED, (char) 0xA0, (char) 0x80, '"', '\0'};
    XrUtf8ScanResult scan = xr_utf8_scan_strict((const uint8_t *) source, sizeof(source) - 1);
    ASSERT_EQ_INT(scan.error, XR_UTF8_SURROGATE);
    ASSERT_EQ_UINT(scan.byte_offset, 7);
    ASSERT_EQ_UINT(scan.invalid_length, 3);

    Scanner scanner;
    lexer_scanner_open(&scanner, source, false);
    Token t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_ERROR);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strcmp(t.error_message, "source must be valid UTF-8") == 0);
    ASSERT_EQ_INT(t.line, 1);
    ASSERT_EQ_INT(t.column, (int) scan.byte_offset + 1);
    ASSERT_EQ_INT(t.length, (int) scan.invalid_length);
    ASSERT_TRUE(memcmp(t.start, source + scan.byte_offset, scan.invalid_length) == 0);
}

TEST(lexer_invalid_utf8_source_reports_original_line_and_column) {
    static const char source[] = {'v', 'a', 'r', ' ', 'a', '=', '1',         '\n', 'v',
                                  'a', 'r', ' ', 'b', '=', ' ', (char) 0x80, '\0'};
    XrUtf8ScanResult scan = xr_utf8_scan_strict((const uint8_t *) source, sizeof(source) - 1);
    ASSERT_EQ_INT(scan.error, XR_UTF8_STRAY_CONTINUATION);
    ASSERT_EQ_UINT(scan.byte_offset, 15);
    ASSERT_EQ_UINT(scan.invalid_length, 1);

    Scanner scanner;
    lexer_scanner_open(&scanner, source, false);
    Token t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_ERROR);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strcmp(t.error_message, "source must be valid UTF-8") == 0);
    ASSERT_EQ_INT(t.line, 2);
    ASSERT_EQ_INT(t.column, 8);
    ASSERT_EQ_INT(t.length, (int) scan.invalid_length);
}

/* ========== Identifier Tests ========== */

TEST(lexer_identifiers) {
    Token t;

    t = scan_single("foo");
    assert_token(t, TK_NAME, "foo");

    t = scan_single("_bar");
    assert_token(t, TK_NAME, "_bar");

    t = scan_single("camelCase");
    assert_token(t, TK_NAME, "camelCase");

    t = scan_single("with_underscore");
    assert_token(t, TK_NAME, "with_underscore");

    t = scan_single("var123");
    assert_token(t, TK_NAME, "var123");

    t = scan_single("abstract");
    assert_token(t, TK_NAME, "abstract");

    t = scan_single("override");
    assert_token(t, TK_NAME, "override");
}

/* ========== Characters That Are Taken for Others ========== */

TEST(lexer_lookalike_ends_a_name_and_says_what_was_meant) {
    static const struct { const char *character, *message; } cases[] = {
        {"\xEF\xBC\x88", "`\xEF\xBC\x88` (U+FF08) can stand only in a string or a comment"},
        {"\xEF\xBC\x9B", "`\xEF\xBC\x9B` (U+FF1B) can stand only in a string or a comment"},
        {"\xE3\x80\x82", "`\xE3\x80\x82` (U+3002) can stand only in a string or a comment"},
        {"\xE2\x80\x9C", "`\xE2\x80\x9C` (U+201C) can stand only in a string or a comment; "
                         "write `\"` around a string and `'` around a character"},
        {"\xE2\x89\xA4", "`\xE2\x89\xA4` (U+2264) can stand only in a string or a comment"},
        {"\xEF\xBC\x91", "`\xEF\xBC\x91` (U+FF11) can stand only in a string or a comment"},
        {"\xEF\xBC\x83", "`\xEF\xBC\x83` (U+FF03) can stand only in a string or a comment"},
        {"\xE2\x80\x94", "`\xE2\x80\x94` (U+2014) can stand only in a string or a comment"},
        {"\xC2\xA0", "a space of another kind (U+00A0) can stand only in a string or a comment"},
        {"\xE3\x80\x80", "a space of another kind (U+3000) can stand only in a string or a comment"},
        {"\xE2\x80\x8B", "a character that nobody can see (U+200B) can stand only in a string or a comment"},
        {"\xEF\xBB\xBF", "a character that nobody can see (U+FEFF) can stand only in a string or a comment"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        char source[32];
        snprintf(source, sizeof(source), "a%sb", cases[i].character);
        Scanner scanner;
        lexer_scanner_open(&scanner, source, false);
        assert_token(xr_scanner_scan(&scanner), TK_NAME, "a");
        assert_error_token(xr_scanner_scan(&scanner), cases[i].character, cases[i].message);
        assert_token(xr_scanner_scan(&scanner), TK_NAME, "b");
        ASSERT_EQ_INT(xr_scanner_scan(&scanner).type, TK_EOF);
    }
}

/* Every full-width form is refused, and what it is replaced by is its ASCII twin.
 * A quotation mark has none: the other one of its pair would still be wrong. */
TEST(lexer_lookalike_full_width_forms) {
    for (uint32_t ascii = 0x21; ascii < 0x7F; ++ascii) {
        char source[8] = {0};
        XrLookalike found = {0};
        const int length = xr_utf8_encode(ascii + 0xFEE0, source);
        ASSERT_TRUE(xr_lookalike_at(source, source + length, &found));
        ASSERT_EQ_INT(found.length, length);
        const char expected[2] = {(char) ascii, 0};
        if (strchr("\"#$'\\`", (int) ascii)) ASSERT_TRUE(found.replacement == NULL);
        else ASSERT_TRUE(found.replacement != NULL && strcmp(found.replacement, expected) == 0);
    }
}

TEST(lexer_lookalike_leaves_letters_strings_and_comments) {
    static const char *const names[] = {
        "\xE4\xB8\xAD\xE6\x96\x87", "caf\xC3\xA9", "\xD0\xB0\xD0\xB1", "\xED\x95\x9C\xEA\xB8\x80",
        "\xE3\x81\x8C\xE3\x83\xBC", "\xE3\x80\x85", "\xE3\x80\x87", "\xC2\xB5x"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) assert_token(scan_single(names[i]), TK_NAME, names[i]);
    Scanner scanner;
    lexer_scanner_open(&scanner, "// \xEF\xBC\x88\n/* \xE2\x80\x9C */ \"\xEF\xBC\x8C\xC2\xA0\" r\"\xE3\x80\x82\" '\xEF\xBC\x9F'", false);
    ASSERT_EQ_INT(xr_scanner_scan(&scanner).type, TK_LITERAL_STRING);
    ASSERT_EQ_INT(xr_scanner_scan(&scanner).type, TK_RAW_STRING);
    ASSERT_EQ_INT(xr_scanner_scan(&scanner).type, TK_LITERAL_RUNE);
    ASSERT_EQ_INT(xr_scanner_scan(&scanner).type, TK_EOF);
}

/* ========== Special Token Tests ========== */

TEST(lexer_special_tokens) {
    assert_token(scan_single("->"), TK_ARROW, "->");
    assert_token(scan_single("?."), TK_QUESTION_DOT, "?.");
    assert_token(scan_single("??"), TK_NULLISH_COALESCE, "??");
    assert_token(scan_single(".."), TK_RANGE, "..");  // TK_RANGE is used for ".."
    assert_token(scan_single("..="), TK_RANGE_INCLUSIVE, "..=");
    assert_token(scan_single("..."), TK_DOT_DOT_DOT, "...");
}

/* ========== Whitespace and Comment Tests ========== */

TEST(lexer_skip_whitespace) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "   123   ", false);
    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LITERAL_INT, "123");
}

TEST(lexer_skip_line_comment) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "// comment\n42", false);
    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LITERAL_INT, "42");
}

TEST(lexer_skip_block_comment) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "/* block */ 99", false);
    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LITERAL_INT, "99");
}

TEST(lexer_skip_nested_block_comment) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "/* outer /* inner */ still outer */ 99", false);
    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LITERAL_INT, "99");
}

/* ========== Token Sequence Tests ========== */

TEST(lexer_token_sequence) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "var x = 42", false);

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_VAR, "var");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_NAME, "x");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_ASSIGN, "=");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LITERAL_INT, "42");

    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_EOF);
}

TEST(lexer_function_def) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "fn add(a, b) { return a + b }", false);

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_FN, "fn");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_NAME, "add");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_LPAREN, "(");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_NAME, "a");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_COMMA, ",");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_NAME, "b");

    t = xr_scanner_scan(&scanner);
    assert_token(t, TK_RPAREN, ")");
}

/* ========== Line Number Tests ========== */

TEST(lexer_line_numbers) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "a\nb\nc", false);

    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.line, 1);

    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.line, 2);

    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.line, 3);
}

/* ========== EOF Tests ========== */

TEST(lexer_empty_source) {
    Token t = scan_single("");
    ASSERT_EQ_INT(t.type, TK_EOF);
}

TEST(lexer_whitespace_only) {
    Token t = scan_single("   \t\n   ");
    ASSERT_EQ_INT(t.type, TK_EOF);
}

/* ========== Multi-line Token Position (L-02) ========== */

// A multi-line string token must report the START line/column, not the
// position where its closing quote happens to land.
TEST(lexer_multiline_string_start_position) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "\"\"\"\nline1\nline2\nline3\n\"\"\"\nx", false);
    t = xr_scanner_scan(&scanner);  // string token starts on line 1
    ASSERT_EQ_INT(t.type, TK_LITERAL_STRING);
    ASSERT_EQ_INT(t.line, 1);
    ASSERT_EQ_INT(t.column, 1);

    t = xr_scanner_scan(&scanner);  // x on line 6
    ASSERT_EQ_INT(t.type, TK_NAME);
    ASSERT_EQ_INT(t.line, 6);
    ASSERT_EQ_INT(t.column, 1);
}

TEST(lexer_multiline_raw_string_start_position) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "  r\"\"\"\nabc\ndef\n\"\"\"\nx", false);
    t = xr_scanner_scan(&scanner);  // raw string starts on line 1, col 3
    ASSERT_EQ_INT(t.type, TK_RAW_STRING);
    ASSERT_EQ_INT(t.line, 1);
    ASSERT_EQ_INT(t.column, 3);

    t = xr_scanner_scan(&scanner);  // x on line 5
    ASSERT_EQ_INT(t.type, TK_NAME);
    ASSERT_EQ_INT(t.line, 5);
    ASSERT_EQ_INT(t.column, 1);
}

TEST(lexer_quoted_literal_prefix_metadata) {
    struct {
        const char *source;
        XrTokenType type;
        XrQuotedLiteralKind kind;
        XrLiteralEscapeMode escape_mode;
        int prefix_length;
    } cases[] = {
        {"\"x\"", TK_LITERAL_STRING, XR_QUOTED_STRING, XR_LITERAL_ESCAPED, 0},
        {"r\"x\"", TK_RAW_STRING, XR_QUOTED_STRING, XR_LITERAL_RAW, 1},
        {"b\"x\"", TK_LITERAL_BYTE_STRING, XR_QUOTED_BYTES, XR_LITERAL_ESCAPED, 1},
        {"br\"x\"", TK_LITERAL_BYTE_STRING, XR_QUOTED_BYTES, XR_LITERAL_RAW, 2},
        {"c\"x\"", TK_LITERAL_C_STRING, XR_QUOTED_C_BYTES, XR_LITERAL_ESCAPED, 1},
        {"cr\"x\"", TK_LITERAL_C_STRING, XR_QUOTED_C_BYTES, XR_LITERAL_RAW, 2},
    };
    int count = (int) (sizeof(cases) / sizeof(cases[0]));
    for (int i = 0; i < count; i++) {
        Token t = scan_single(cases[i].source);
        ASSERT_EQ_INT(t.type, cases[i].type);
        ASSERT_EQ_INT(t.quoted_kind, cases[i].kind);
        ASSERT_EQ_INT(t.escape_mode, cases[i].escape_mode);
        ASSERT_EQ_INT(t.source_form, XR_LITERAL_INLINE);
        ASSERT_EQ_INT(t.prefix_length, cases[i].prefix_length);
        ASSERT_EQ_INT(t.quote_count, 1);
    }
}

TEST(lexer_variable_quote_blocks) {
    Token t = scan_single("r\"\"\"\n<div title=\"x\">\n\"\"\"");
    ASSERT_EQ_INT(t.type, TK_RAW_STRING);
    ASSERT_EQ_INT(t.source_form, XR_LITERAL_BLOCK);
    ASSERT_EQ_INT(t.quote_count, 3);

    t = scan_single("br\"\"\"\"\n\"\"\"\n\"\"\"\"");
    ASSERT_EQ_INT(t.type, TK_LITERAL_BYTE_STRING);
    ASSERT_EQ_INT(t.escape_mode, XR_LITERAL_RAW);
    ASSERT_EQ_INT(t.quote_count, 4);
}

TEST(lexer_empty_quote_runs_and_fixed_byte_dollar) {
    Token t = scan_single("cr\"\"");
    ASSERT_EQ_INT(t.type, TK_LITERAL_C_STRING);
    ASSERT_EQ_INT(t.quote_count, 2);

    t = scan_single("br\"${HOME}\"");
    ASSERT_EQ_INT(t.type, TK_LITERAL_BYTE_STRING);
    ASSERT_EQ_INT(t.escape_mode, XR_LITERAL_RAW);
}

TEST(lexer_variable_quote_rejections) {
    ASSERT_EQ_INT(scan_single("\"line 1\nline 2\"").type, TK_ERROR);
    ASSERT_EQ_INT(scan_single("\"\"\"same line\"\"\"").type, TK_ERROR);
    ASSERT_EQ_INT(scan_single("\"\"\"\nbody\n\"\"\";").type, TK_ERROR);
    ASSERT_EQ_INT(scan_single("rb\"x\"").type, TK_ERROR);
    ASSERT_EQ_INT(scan_single("rc\"x\"").type, TK_ERROR);
}

// After consuming a multi-line block comment, the next token's line/column
// must reflect its actual position, not the start-of-comment line.
TEST(lexer_multiline_block_comment_position) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "/* a\nb\nc */\nx", false);
    t = xr_scanner_scan(&scanner);  // x on line 4, col 1
    ASSERT_EQ_INT(t.type, TK_NAME);
    ASSERT_EQ_INT(t.line, 4);
    ASSERT_EQ_INT(t.column, 1);
}

/* ========== Keyword-Prefix Identifiers (L-01) ========== */

// Identifiers that share a prefix with a keyword must NOT be recognised as
// the keyword. This is the regression test for the original `TK_IF` length
// guard bug, but now applies structurally to every keyword via the X-macro
// driven binary-search lookup table.
TEST(lexer_keyword_prefix_identifiers) {
    // 2-char keywords prefix-extended to identifiers
    assert_token(scan_single("iffy"), TK_NAME, "iffy");
    assert_token(scan_single("ifElse"), TK_NAME, "ifElse");
    assert_token(scan_single("if_done"), TK_NAME, "if_done");
    assert_token(scan_single("fnord"), TK_NAME, "fnord");
    assert_token(scan_single("isOpen"), TK_NAME, "isOpen");
    assert_token(scan_single("inflate"), TK_NAME, "inflate");
    assert_token(scan_single("gophers"), TK_NAME, "gophers");
    assert_token(scan_single("asana"), TK_NAME, "asana");
    // 3-char keywords prefix-extended
    assert_token(scan_single("letter"), TK_NAME, "letter");
    assert_token(scan_single("intuit"), TK_NAME, "intuit");
    assert_token(scan_single("forge"), TK_NAME, "forge");
    assert_token(scan_single("newest"), TK_NAME, "newest");
    // 5-char keyword `class` prefixed
    assert_token(scan_single("classy"), TK_NAME, "classy");
    assert_token(scan_single("classValue"), TK_NAME, "classValue");
    // const vs constructor vs continue
    assert_token(scan_single("consume"), TK_NAME, "consume");
    assert_token(scan_single("contour"), TK_NAME, "contour");
    // null vs nullable
    assert_token(scan_single("nullable"), TK_NAME, "nullable");
    // true vs truely
    assert_token(scan_single("truely"), TK_NAME, "truely");
    // Case-sensitive: lowercase is NOT the type keyword
    assert_token(scan_single("array"), TK_NAME, "array");  // != Array
    assert_token(scan_single("map"), TK_NAME, "map");      // != Map
}

// Every keyword in xkeywords.def must round-trip to its declared XrTokenType.
// This guards against silent coverage gaps when the table is edited.
TEST(lexer_keyword_table_completeness) {
    struct {
        const char *spelling;
        XrTokenType expected;
    } cases[] = {
        // Lowercase keywords
        {"as", TK_AS},
        {"await", TK_AWAIT},
        {"bool", TK_BOOL},
        {"break", TK_BREAK},
        {"catch", TK_CATCH},
        {"class", TK_CLASS},
        {"const", TK_CONST},
        {"constructor", TK_NAME},
        {"continue", TK_CONTINUE},
        {"defer", TK_DEFER},
        {"else", TK_ELSE},
        {"enum", TK_ENUM},
        {"export", TK_EXPORT},
        {"extends", TK_EXTENDS},
        {"false", TK_FALSE},
        {"final", TK_NAME},
        {"f32", TK_F32},
        {"f64", TK_F64},
        {"fn", TK_FN},
        {"for", TK_FOR},
        {"go", TK_GO},
        {"if", TK_IF},
        {"implements", TK_IMPLEMENTS},
        {"import", TK_IMPORT},
        {"in", TK_IN},
        {"i8", TK_I8},
        {"i16", TK_I16},
        {"i32", TK_I32},
        {"i64", TK_I64},
        {"isize", TK_ISIZE},
        {"interface", TK_INTERFACE},
        {"is", TK_IS},
        {"match", TK_MATCH},
        {"new", TK_NEW},
        {"null", TK_NULL},
        {"operator", TK_OPERATOR},
        {"private", TK_PRIVATE},
        {"return", TK_RETURN},
        {"scope", TK_SCOPE},
        {"select", TK_SELECT},
        {"static", TK_STATIC},
        {"string", TK_STRING},
        {"struct", TK_STRUCT},
        {"super", TK_SUPER},
        {"this", TK_THIS},
        {"throw", TK_THROW},
        {"true", TK_TRUE},
        {"try", TK_TRY},
        {"type", TK_TYPE_ALIAS},
        {"u8", TK_U8},
        {"u16", TK_U16},
        {"u32", TK_U32},
        {"u64", TK_U64},
        {"usize", TK_USIZE},
        {"var", TK_VAR},
        {"while", TK_WHILE},
        {"yield", TK_YIELD},
        // None of the uppercase native type names are lexer keywords:
        // Array / Array<u8> / Channel / DateTime / Json / Map /
        // Range / Regex / Set / StringBuilder all resolve through the
        // prelude registry as plain identifiers.
    };
    int n = (int) (sizeof(cases) / sizeof(cases[0]));
    for (int i = 0; i < n; i++) {
        Token t = scan_single(cases[i].spelling);
        if (t.type != cases[i].expected) {
            printf("FAIL: keyword '%s' expected type %d, got %d\n", cases[i].spelling,
                   cases[i].expected, t.type);
        }
        ASSERT_EQ_INT(t.type, cases[i].expected);
    }

    assert_token(scan_single("unknown"), TK_NAME, "unknown");
    assert_token(scan_single("public"), TK_NAME, "public");
}

// `r` alone is an identifier; only `r` followed by a quote is a raw string.
TEST(lexer_lone_r_is_identifier) {
    Token t = scan_single("r");
    ASSERT_EQ_INT(t.type, TK_NAME);
    t = scan_single("rusty");
    ASSERT_EQ_INT(t.type, TK_NAME);
}

/* ========== Error Token Contract (L-03) ========== */

// TK_ERROR carries the diagnostic in error_message; start/length point
// into the source buffer at the offending characters.
TEST(lexer_error_token_message_field) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "\"unterminated", false);
    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_ERROR);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strstr(t.error_message, "Unterminated") != NULL ||
                strstr(t.error_message, "unterminated") != NULL);
}

TEST(lexer_template_string_nested_same_quote) {
    assert_token(scan_single("\"${m[\"k\"]}\""), TK_TEMPLATE_STRING, "\"${m[\"k\"]}\"");
    assert_token(scan_single("\"${\"a}b\"}\""), TK_TEMPLATE_STRING, "\"${\"a}b\"}\"");
    assert_token(scan_single("\"${'}'}\""), TK_TEMPLATE_STRING, "\"${'}'}\"");
    assert_token(scan_single("r\"${m[\"k\"]}\""), TK_RAW_TEMPLATE_STRING, "r\"${m[\"k\"]}\"");
}

TEST(lexer_error_token_unterminated_block_comment) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "/* never closes", false);
    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_ERROR);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strstr(t.error_message, "unterminated") != NULL);
}

TEST(lexer_error_token_unterminated_nested_block_comment) {
    Scanner scanner;
    Token t;

    lexer_scanner_open(&scanner, "/* outer /* inner */", false);
    t = xr_scanner_scan(&scanner);
    ASSERT_EQ_INT(t.type, TK_ERROR);
    ASSERT_TRUE(t.error_message != NULL);
    ASSERT_TRUE(strstr(t.error_message, "unterminated") != NULL);
}

// Successful tokens MUST have error_message == NULL so callers can branch
// on the field without inspecting the type tag.
TEST(lexer_normal_token_no_error_message) {
    Token t = scan_single("foo");
    ASSERT_EQ_INT(t.type, TK_NAME);
    ASSERT_TRUE(t.error_message == NULL);

    t = scan_single("123");
    ASSERT_EQ_INT(t.type, TK_LITERAL_INT);
    ASSERT_TRUE(t.error_message == NULL);

    t = scan_single("\"hello\"");
    ASSERT_EQ_INT(t.type, TK_LITERAL_STRING);
    ASSERT_TRUE(t.error_message == NULL);
}

/* ========== Main ========== */

static void run_all_tests(void) {
    RUN_TEST_SUITE("Single Character Tokens");
    RUN_TEST(lexer_single_chars);

    RUN_TEST_SUITE("Comparison Operators");
    RUN_TEST(lexer_comparison_ops);
    RUN_TEST(lexer_type_and_value_arrows_use_longest_match);

    RUN_TEST_SUITE("Assignment Operators");
    RUN_TEST(lexer_assignment_ops);

    RUN_TEST_SUITE("Logical Operators");
    RUN_TEST(lexer_logical_ops);

    RUN_TEST_SUITE("Bitwise Operators");
    RUN_TEST(lexer_bitwise_ops);

    RUN_TEST_SUITE("Increment/Decrement");
    RUN_TEST(lexer_inc_dec);

    RUN_TEST_SUITE("Keywords");
    RUN_TEST(lexer_keywords);
    RUN_TEST(lexer_class_keywords);
    RUN_TEST(lexer_coro_keywords);
    RUN_TEST(lexer_other_keywords);

    RUN_TEST_SUITE("Integer Literals");
    RUN_TEST(lexer_int_literals);
    RUN_TEST(lexer_number_followed_by_name);
    RUN_TEST(lexer_duration_literals);
    RUN_TEST(lexer_hex_literals);

    RUN_TEST_SUITE("Float Literals");
    RUN_TEST(lexer_float_literals);

    RUN_TEST_SUITE("String Literals");
    RUN_TEST(lexer_string_literals);
    RUN_TEST(lexer_string_escapes);
    RUN_TEST(lexer_invalid_utf8_source_uses_shared_diagnostic_span);
    RUN_TEST(lexer_invalid_utf8_source_reports_original_line_and_column);

    RUN_TEST_SUITE("Char Literals");
    RUN_TEST(lexer_rune_literals);
    RUN_TEST(lexer_raw_single_quote_removed);

    RUN_TEST_SUITE("Identifiers");
    RUN_TEST(lexer_identifiers);

    RUN_TEST_SUITE("Special Tokens");
    RUN_TEST(lexer_special_tokens);

    RUN_TEST_SUITE("Whitespace and Comments");
    RUN_TEST(lexer_skip_whitespace);
    RUN_TEST(lexer_skip_line_comment);
    RUN_TEST(lexer_skip_block_comment);
    RUN_TEST(lexer_skip_nested_block_comment);

    RUN_TEST_SUITE("Token Sequences");
    RUN_TEST(lexer_token_sequence);
    RUN_TEST(lexer_function_def);

    RUN_TEST_SUITE("Line Numbers");
    RUN_TEST(lexer_line_numbers);

    RUN_TEST_SUITE("EOF Handling");
    RUN_TEST(lexer_empty_source);
    RUN_TEST(lexer_whitespace_only);

    RUN_TEST_SUITE("Characters That Are Taken for Others");
    RUN_TEST(lexer_lookalike_ends_a_name_and_says_what_was_meant);
    RUN_TEST(lexer_lookalike_full_width_forms);
    RUN_TEST(lexer_lookalike_leaves_letters_strings_and_comments);

    RUN_TEST_SUITE("Multi-line Token Position (L-02)");
    RUN_TEST(lexer_multiline_string_start_position);
    RUN_TEST(lexer_multiline_raw_string_start_position);
    RUN_TEST(lexer_multiline_block_comment_position);
    RUN_TEST(lexer_quoted_literal_prefix_metadata);
    RUN_TEST(lexer_variable_quote_blocks);
    RUN_TEST(lexer_empty_quote_runs_and_fixed_byte_dollar);
    RUN_TEST(lexer_variable_quote_rejections);

    RUN_TEST_SUITE("Keyword-Prefix Identifiers (L-01)");
    RUN_TEST(lexer_keyword_prefix_identifiers);
    RUN_TEST(lexer_keyword_table_completeness);
    RUN_TEST(lexer_lone_r_is_identifier);

    RUN_TEST_SUITE("Error Token Contract (L-03)");
    RUN_TEST(lexer_error_token_message_field);
    RUN_TEST(lexer_template_string_nested_same_quote);
    RUN_TEST(lexer_error_token_unterminated_block_comment);
    RUN_TEST(lexer_error_token_unterminated_nested_block_comment);
    RUN_TEST(lexer_normal_token_no_error_message);
}

TEST_MAIN_BEGIN()
lexer_fixture_open();
printf("=== xray Lexer Unit Tests ===\n");
run_all_tests();
lexer_fixture_close();
TEST_MAIN_END()
