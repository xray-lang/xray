/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_captures.c - What the functions of a script use of its bindings
 */
#include "tree_source.h"
#include "hir/xhir_captures.h"

typedef struct Reading {
    Source source;
    XrHirCaptures *captures;
} Reading;

static bool reading_open(Reading *reading, const char *text) {
    *reading = (Reading){0};
    Source *source = &reading->source;
    return source_parse(source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) &&
        source_build(source, NULL) == XR_COMPILE_RESOURCE_OK &&
        xr_hir_captures_build(source->view, source->resources, NULL, 0, &reading->captures) == XR_COMPILE_RESOURCE_OK;
}

static void reading_close(Reading *reading) {
    xr_hir_captures_free(reading->captures);
    source_close(&reading->source);
}

static const char *name_of(const Reading *reading, XrHirDefId definition) {
    const XrHirTreeView *view = reading->source.view;
    return xr_hir_tree_text(view, view->definitions[definition - 1].name, NULL);
}

static XrHirDefId named(const Reading *reading, const char *name) {
    const XrHirTreeView *view = reading->source.view;
    for (XrHirDefId d = 1; d <= view->definition_count; ++d)
        if (view->definitions[d - 1].module == 0 && view->definitions[d - 1].name && !strcmp(name_of(reading, d), name))
            return d;
    return 0;
}

static bool same(const char *text, const char *expected, const char *actual) {
    if (!strcmp(expected, actual))
        return true;
    printf("\n    %s\n    expected: %s\n    actual:   %s\n", text, expected, actual);
    return false;
}

/* The names that a function captures, in the order of their declarations. */
static bool captured(const char *text, const char *function, const char *expected) {
    Reading reading;
    char actual[TEXT_LIMIT] = "";
    if (reading_open(&reading, text)) {
        const XrHirDefId definition = named(&reading, function);
        const XrHirId node = definition ? reading.source.view->definitions[definition - 1].node : 0;
        for (XrHirDefId at = 0; node && (at = xr_hir_captures_next(reading.captures, node, at)) != 0;) {
            put(actual, actual[0] ? " " : "");
            put(actual, name_of(&reading, at));
        }
    } else {
        put(actual, "not built");
    }
    reading_close(&reading);
    return same(text, expected, actual);
}

/* Each refused use with its rule and line. */
static bool refused(const char *text, const char *constant, const char *expected) {
    static const char letters[] = {[XR_HIR_CAPTURE_EARLY] = 'e', [XR_HIR_CAPTURE_TYPE] = 't', [XR_HIR_CAPTURE_EXPORTED] = 'x'};
    Reading reading;
    char actual[TEXT_LIMIT] = "";
    bool read = reading_open(&reading, text);
    for (int question = 0; read && question < 2; ++question) {
        XrHirCaptureFaults faults = {0};
        if (question && constant)
            xr_hir_captures_exclude(reading.captures, named(&reading, constant));
        read = (question ? xr_hir_captures_boundaries : xr_hir_captures_order)(reading.captures, &faults) ==
            XR_COMPILE_RESOURCE_OK;
        for (uint32_t f = 0; read && f < faults.count; ++f) {
            char row[128];
            snprintf(row, sizeof(row), "%s%c%u:%s", actual[0] ? " " : "", letters[faults.rows[f].rule],
                reading.source.view->spans[faults.rows[f].node - 1].line, name_of(&reading, faults.rows[f].binding));
            put(actual, row);
        }
    }
    if (!read)
        put(actual, "not built");
    reading_close(&reading);
    return same(text, expected, actual);
}

TEST(a_function_captures_what_it_names) {
    ASSERT(captured("var a = 1\nvar b = 2\nfn f() { print(b) }", "f", "b"));
    ASSERT(captured("var a = 1\nvar b = 2\nfn f() { a = b }", "f", "a b"));
    ASSERT(captured("var a = 1\nfn f() { const a = 2\n print(a) }", "f", ""));
    ASSERT(captured("var a = 1\nfn f(b: i64) { print(b) }\nf(a)", "f", ""));
    ASSERT(captured("const (a, b) = (1, 2)\nfn f() { print(b) }", "f", "b"));
}

TEST(a_capture_passes_through_functions) {
    ASSERT(captured("var a = 1\nfn h() { a += 1 }\nfn g() { h() }\nfn f() { g() }", "f", "a"));
    ASSERT(captured("var a = 1\nfn g() { print(a) }\nfn f() { const later = g\n later() }", "f", "a"));
    ASSERT(captured("var a = 1\nfn f() { const g = () => a\n print(g()) }", "f", "a"));
    ASSERT(captured("var a = 1\nfn g() -> i64 { return a }\nfn f(n: i64 = g()) { print(n) }", "f", "a"));
    ASSERT(captured("var a = 1\nvar b = 2\nfn f(n: i64) { if (n > 0) { g(n - 1) }\n print(a) }\n"
        "fn g(n: i64) { f(n)\n print(b) }", "f", "a b"));
    ASSERT(captured("var a = 1\nvar b = 2\nfn f(n: i64) { if (n > 0) { g(n - 1) }\n print(a) }\n"
        "fn g(n: i64) { f(n)\n print(b) }", "g", "a b"));
}

TEST(a_statement_uses_what_has_a_value) {
    ASSERT(refused("const a = 1\nprint(a)", NULL, ""));
    ASSERT(refused("print(a)\nconst a = 1", NULL, "e1:a"));
    ASSERT(refused("fn f() { print(a) }\nconst a = 1\nf()", NULL, ""));
    ASSERT(refused("fn f() { print(a) }\nf()\nconst a = 1", NULL, "e2:a"));
    ASSERT(refused("fn f() -> i64 { return a }\nconst a = f()", NULL, "e2:a"));
    ASSERT(refused("fn f() { print(a) }\nconst g = f\nconst a = 1", NULL, "e2:a"));
    ASSERT(refused("const g = () => { print(a) }\nconst a = 1", NULL, "e1:a"));
    ASSERT(refused("const a = 1\nif (a > 0) { print(b) }\nconst b = 2\nprint(b)", NULL, "e2:b"));
}

TEST(what_outlives_the_script_uses_none_of_it) {
    ASSERT(refused("var a = 1\nclass C { m() -> i64 { return a } }", NULL, "t2:a"));
    ASSERT(refused("var a = 1\nfn f() -> i64 { return a }\nstruct S { x: i64 = f() }", NULL, "t3:a"));
    ASSERT(refused("var a = 1\nexport fn f() -> i64 { return a }\nfn g() -> i64 { return a }", NULL, "x2:a"));
    ASSERT(refused("const a = 1\nconst b = [2]\nexport fn f() -> i64 { return a + b[0] }", "a", "x3:b"));
}

TEST(each_binding_is_told_once) {
    ASSERT(refused("var a = 1\nvar b = 2\nexport fn f() -> i64 { a += 1\n b += a\n return a + b }", NULL, "x3:a x4:b"));
    ASSERT(refused("var a = 1\nfn g() { a += 1 }\nexport fn f() { g()\n g() }\nexport fn h() { g() }", NULL, "x3:a x5:a"));
}

TEST(a_way_leads_from_a_function_to_a_binding) {
    static const char text[] = "var a = 1\nfn h() { a += 1 }\nfn g() { h() }\nfn far() { g() }\nfn f() { far()\n g() }";
    Reading reading;
    char actual[TEXT_LIMIT] = "";
    if (reading_open(&reading, text)) {
        const XrHirTreeView *view = reading.source.view;
        const XrHirDefId a = named(&reading, "a");
        XrHirDefId at = named(&reading, "f");
        for (uint32_t steps = 0; at && at != a && steps < 8; ++steps) {
            const XrHirId step = xr_hir_captures_step(reading.captures, view->definitions[at - 1].node, a);
            at = step ? view->nodes[step - 1].data : 0;
            put(actual, at ? name_of(&reading, at) : "?");
            put(actual, " ");
        }
        ASSERT(!xr_hir_captures_step(reading.captures, view->definitions[named(&reading, "f") - 1].node, named(&reading, "g")));
    }
    reading_close(&reading);
    ASSERT(same(text, "g h a ", actual));
}

/* The bindings that need a place beyond the statements of the script. */
static bool held(const char *text, const char *expected) {
    Reading reading;
    char actual[TEXT_LIMIT] = "";
    if (reading_open(&reading, text)) {
        const XrHirTreeView *view = reading.source.view;
        for (XrHirDefId d = 1; d <= view->definition_count; ++d) {
            if (view->definitions[d - 1].module != 0 || !xr_hir_captures_held(reading.captures, d))
                continue;
            put(actual, actual[0] ? " " : "");
            put(actual, name_of(&reading, d));
        }
    } else {
        put(actual, "not built");
    }
    reading_close(&reading);
    return same(text, expected, actual);
}

TEST(a_binding_that_no_function_uses_is_not_held) {
    ASSERT(held("var a = 1\nvar b = 2\nprint(a + b)", ""));
    ASSERT(held("var a = 1\nvar b = 2\nfn f() { print(b) }\nprint(a)", "b"));
    ASSERT(held("var a = 1\nif (a > 0) { const g = () => a\n print(g()) }", "a"));
    ASSERT(held("const a = 1\nstruct S { x: i64 = a }", "a"));
    ASSERT(held("var a = 1\nfn f(a: i64) { print(a) }\nf(a)", ""));
}

TEST(a_type_reads_its_own_names) {
    static const char text[] = "var a = 1\nstruct S { x: i64 = a }\nprint(a)";
    Reading reading;
    uint32_t inside = 0, outside = 0;
    if (reading_open(&reading, text)) {
        const XrHirTreeView *view = reading.source.view;
        const XrHirDefId a = named(&reading, "a");
        for (XrHirId node = 1; node <= view->node_count; ++node) {
            if (view->nodes[node - 1].kind != XR_HIR_NODE_REFERENCE || view->nodes[node - 1].data != a)
                continue;
            const bool type = xr_hir_captures_from_type(reading.captures, node, a);
            ASSERT(type == (view->spans[node - 1].line == 2));
            inside += type;
            outside += !type;
        }
    }
    reading_close(&reading);
    ASSERT(inside == 1 && outside == 1);
}

int main(void) {
    RUN_TEST_SUITE("Captures of a script");
    RUN_TEST(a_function_captures_what_it_names);
    RUN_TEST(a_capture_passes_through_functions);
    RUN_TEST(a_statement_uses_what_has_a_value);
    RUN_TEST(what_outlives_the_script_uses_none_of_it);
    RUN_TEST(each_binding_is_told_once);
    RUN_TEST(a_way_leads_from_a_function_to_a_binding);
    RUN_TEST(a_binding_that_no_function_uses_is_not_held);
    RUN_TEST(a_type_reads_its_own_names);
    printf("\n%d of %d passed\n", xr_tests_passed, xr_tests_run);
    return xr_tests_failed || xr_tests_passed != xr_tests_run;
}
