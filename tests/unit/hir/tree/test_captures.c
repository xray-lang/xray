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
        for (XrHirDefId at = 0; node &&
                (at = xr_hir_captures_next(reading.captures, node, at, XR_HIR_CAPTURE_DECLARATION)) != 0;) {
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

TEST(the_caller_uses_only_the_defaults_it_needs) {
    static const char text[] =
        "var a = 1\nvar b = 2\nvar c = 3\n"
        "fn pair(x: i64 = a, y: i64 = b) -> i64 { return x + y + c }\n"
        "fn first() { pair(y: 4) }\nfn second() { pair(4) }\n"
        "fn both() { pair() }\nfn spread() { pair(...(1, 2)) }\n"
        "fn value() { const f = pair\n f(1, 2) }";
    ASSERT(captured(text, "pair", "a b c"));
    ASSERT(captured(text, "first", "a c"));
    ASSERT(captured(text, "second", "b c"));
    ASSERT(captured(text, "both", "a b c"));
    ASSERT(captured(text, "spread", "c"));
    ASSERT(captured(text, "value", "c"));
    ASSERT(refused("fn f(x: i64 = a) {}\nf(42)\nconst g = f\nvar a = 1", NULL, ""));
    ASSERT(refused("fn f(x: i64 = a) {}\nf()\nvar a = 1", NULL, "e2:a"));
    ASSERT(refused("fn f(x: i64 = a) { print(a) }\nf()\nvar a = 1", NULL, "e2:a"));
    ASSERT(refused("var a = 1\nexport fn f(x: i64 = a) {}", NULL, "x2:a"));
    ASSERT(refused("const a = 1\nexport fn f(x: i64 = a) {}", "a", ""));
    ASSERT(refused("var a = 1\nclass C { m(x: i64 = a) {} }", NULL, "t2:a"));
    ASSERT(refused("var a = 1\nfn f(x: i64 = a) {}\nexport fn g() { f() }", NULL, "x3:a"));
    ASSERT(refused("var a = 1\nfn f(x: i64 = a) {}\nexport fn g() { f(1) }", NULL, ""));
    ASSERT(captured("var a = 1\nfn f(x: i64 = a) { g() }\nfn g() { f(2) }", "g", ""));
    ASSERT(captured("var a = 1\nfn f(x: i64 = a) { g() }\nfn g() { f() }", "g", "a"));
    ASSERT(captured("var a = 1\nfn f(x: i64 = a) {}\nfn g() { f(unknown: 2) }", "g", "a"));
}

TEST(reordered_names_leave_only_the_gaps) {
    static const char text[] =
        "var a = 1\nvar b = 2\nvar c = 3\nvar d = 4\n"
        "fn many(w: i64 = a, x: i64 = b, y: i64 = c, z: i64 = d) {}\n"
        "fn gaps() { many(z: 1, x: 2) }\nfn prefix() { many(1, z: 2, x: 3) }\n"
        "fn duplicate() { many(y: 1, y: 2) }\nfn unknown() { many(x: 3, missing: 4) }\n"
        "fn after() { many(y: 1, w: 2, z: 3, x: 4) }";
    ASSERT(captured(text, "gaps", "a c"));
    ASSERT(captured(text, "prefix", "c"));
    ASSERT(captured(text, "duplicate", "a b c d"));
    ASSERT(captured(text, "unknown", "a b c d"));
    ASSERT(captured(text, "after", ""));
}

TEST(default_dependencies_belong_to_the_selected_call) {
    const char text[] =
        "fn make() -> string { return \"abc\" }\n"
        "var state = make()\nconst other = make()\n"
        "fn inner(seed: string = state) -> string { return seed }\n"
        "fn outer(x: string = inner(), y: string = other) -> string { return x + y }\n"
        "fn supplied() -> string { return outer(y: \"b\", x: \"a\") }\n"
        "fn alias() -> string { const f = outer\n return f(\"a\", \"b\") }\n"
        "fn first() -> string { return outer(y: \"b\") }\n"
        "fn second() -> string { return outer(x: \"a\") }\n"
        "fn both() -> string { return outer() }";
    Reading reading;
    ASSERT(reading_open(&reading, text));
    const XrHirTreeView *view = reading.source.view;
    const XrHirDefId state = named(&reading, "state"), other = named(&reading, "other");
    ASSERT(state && other);
    const struct { const char *name; XrHirCaptureScope scope; XrHirDefId first, second; } cases[] = {
        {"inner", XR_HIR_CAPTURE_DECLARATION, state, 0},
        {"inner", XR_HIR_CAPTURE_BODY, 0, 0},
        {"outer", XR_HIR_CAPTURE_DECLARATION, state, other},
        {"outer", XR_HIR_CAPTURE_BODY, 0, 0},
        {"supplied", XR_HIR_CAPTURE_BODY, 0, 0},
        {"alias", XR_HIR_CAPTURE_BODY, 0, 0},
        {"first", XR_HIR_CAPTURE_BODY, state, 0},
        {"second", XR_HIR_CAPTURE_BODY, other, 0},
        {"both", XR_HIR_CAPTURE_BODY, state, other}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const XrHirDefId function = named(&reading, cases[i].name);
        ASSERT(function);
        const XrHirId node = view->definitions[function - 1].node;
        ASSERT(xr_hir_captures_next(reading.captures, node, 0, cases[i].scope) == cases[i].first);
        if (cases[i].first)
            ASSERT(xr_hir_captures_next(reading.captures, node, cases[i].first, cases[i].scope) == cases[i].second);
        if (cases[i].second)
            ASSERT(!xr_hir_captures_next(reading.captures, node, cases[i].second, cases[i].scope));
    }
    /* The path for an omitted argument crosses two default bodies. Neither
     * owning function needs the binding when it executes its own body. */
    XrHirId step = view->definitions[named(&reading, "first") - 1].node;
    XrHirId absent = step;
    ASSERT(xr_hir_captures_step(reading.captures, step, other, &absent) == XR_COMPILE_RESOURCE_OK && !absent);
    const char *parameters[] = {"x", "seed"};
    for (size_t i = 0; i < sizeof(parameters) / sizeof(*parameters); ++i) {
        ASSERT(xr_hir_captures_step(reading.captures, step, state, &step) == XR_COMPILE_RESOURCE_OK);
        ASSERT(step && view->nodes[step - 1].kind == XR_HIR_NODE_PARAMETER);
        ASSERT(!strcmp(name_of(&reading, view->nodes[step - 1].data), parameters[i]));
    }
    ASSERT(xr_hir_captures_step(reading.captures, step, state, &step) == XR_COMPILE_RESOURCE_OK);
    ASSERT(step && view->nodes[step - 1].kind == XR_HIR_NODE_REFERENCE && view->nodes[step - 1].data == state);
    reading_close(&reading);
}

TEST(a_nested_default_is_checked_at_its_use) {
    ASSERT(refused("fn inner(x: i64 = a) -> i64 { return x }\n"
        "fn outer(y: i64 = inner()) -> i64 { return y }\n"
        "print(outer(1))\nprint(outer())\nvar a = 1", NULL, "e4:a"));
    ASSERT(refused("fn inner(x: i64 = a) -> i64 { return x }\n"
        "fn outer(f: fn() -> i64 = () => inner()) -> i64 { return f() }\n"
        "print(outer(() => 1))\nprint(outer())\nvar a = 1", NULL, "e4:a"));
    ASSERT(refused("var a = 1\nfn inner(x: i64 = a) -> i64 { return x }\n"
        "export fn outer(y: i64 = inner()) -> i64 { return y }\nprint(outer(1))", NULL, "x3:a"));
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
            XrHirId step;
            ASSERT(xr_hir_captures_step(reading.captures, view->definitions[at - 1].node, a, &step) == XR_COMPILE_RESOURCE_OK);
            at = step ? view->nodes[step - 1].data : 0;
            put(actual, at ? name_of(&reading, at) : "?");
            put(actual, " ");
        }
        XrHirId absent;
        ASSERT(xr_hir_captures_step(reading.captures, view->definitions[named(&reading, "f") - 1].node,
            named(&reading, "g"), &absent) == XR_COMPILE_RESOURCE_OK && !absent);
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
    ASSERT(held("var a = 1\nfn f(x: i64 = a) {}\nf(42)", "a"));
}

TEST(exclusion_releases_only_the_named_capture) {
    const char text[] = "const a = 1\nconst b = 2\nconst c = 3\n"
        "fn add(x:i64 = b)->i64 { return a + x }\nfn relay()->i64 { return add() }\nprint(c)";
    Reading reading;
    ASSERT(reading_open(&reading, text));
    const XrHirDefId a = named(&reading, "a"), b = named(&reading, "b"), c = named(&reading, "c");
    const XrHirDefId relay = named(&reading, "relay");
    ASSERT(a && b && c && relay);
    const XrHirId caller = reading.source.view->definitions[relay - 1].node;
    ASSERT(xr_hir_captures_held(reading.captures, a));
    ASSERT(xr_hir_captures_held(reading.captures, b));
    ASSERT(!xr_hir_captures_held(reading.captures, c));
    ASSERT(xr_hir_captures_next(reading.captures, caller, 0, XR_HIR_CAPTURE_BODY) == a);
    xr_hir_captures_exclude(reading.captures, c);
    xr_hir_captures_exclude(reading.captures, a);
    xr_hir_captures_exclude(reading.captures, a);
    ASSERT(!xr_hir_captures_held(reading.captures, a));
    ASSERT(xr_hir_captures_held(reading.captures, b));
    ASSERT(xr_hir_captures_next(reading.captures, caller, 0, XR_HIR_CAPTURE_BODY) == b);
    xr_hir_captures_exclude(reading.captures, b);
    ASSERT(!xr_hir_captures_held(reading.captures, b));
    ASSERT(!xr_hir_captures_next(reading.captures, caller, 0, XR_HIR_CAPTURE_BODY));
    reading_close(&reading);
}

TEST(captures_skip_excluded_constants_across_words) {
    char text[4096];
    size_t used = 0;
    for (unsigned i = 0; i < 69; ++i) {
        int n = snprintf(text + used, sizeof(text) - used, "const item%u = %u\n", i, i);
        ASSERT(n > 0 && (size_t)n < sizeof(text) - used);
        used += (size_t)n;
    }
    const char body[] = "fn sum()->i64 { return item0 + item31 + item32 + item63 + item64 + item68 }";
    ASSERT(sizeof(body) <= sizeof(text) - used);
    memcpy(text + used, body, sizeof(body));
    Reading reading;
    ASSERT(reading_open(&reading, text));
    const XrHirDefId sum = named(&reading, "sum");
    ASSERT(sum);
    const XrHirId caller = reading.source.view->definitions[sum - 1].node;
    XrHirDefId after = 0;
    const char *names[] = {"item0", "item31", "item32", "item63", "item64", "item68"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const XrHirDefId next = named(&reading, names[i]);
        ASSERT(next && xr_hir_captures_next(reading.captures, caller, after, XR_HIR_CAPTURE_BODY) == next);
        ASSERT(xr_hir_captures_next(reading.captures, caller, 0, XR_HIR_CAPTURE_BODY) == next);
        XrHirId step;
        ASSERT(xr_hir_captures_step(reading.captures, caller, next, &step) == XR_COMPILE_RESOURCE_OK && step);
        xr_hir_captures_exclude(reading.captures, next);
        ASSERT(xr_hir_captures_step(reading.captures, caller, next, &step) == XR_COMPILE_RESOURCE_OK && !step);
        after = next;
    }
    ASSERT(!xr_hir_captures_next(reading.captures, caller, 0, XR_HIR_CAPTURE_BODY));
    reading_close(&reading);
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

/* The graph borrows its tree. Give its rows and the two diagnostic queries a
 * separate memory owner so every admission limit can be exercised cheaply. */
TEST(default_captures_release_their_rows_on_failure) {
    static const char text[] = "fn f(x: i64 = a, y: i64 = b) {}\n"
        "export fn g() { f(y: 1) }\ng()\nvar a = 1\nvar b = 2";
    Source source;
    ASSERT(source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    uint64_t peak = 0;
    uint32_t failures = 0;
    for (uint64_t limit = 0; !peak || limit <= peak; ++limit) {
        XrCompileResources *resources = NULL;
        XrCompileResourceLimits budget = {peak ? XR_COMPILE_MEMORY_FINITE : XR_COMPILE_MEMORY_ORDINARY, limit, true};
        ASSERT(xr_compile_resources_new(&budget, &resources) == XR_COMPILE_RESOURCE_OK);
        XrCompileResourceStats before, after;
        ASSERT(xr_compile_resources_stats(resources, &before) == XR_COMPILE_RESOURCE_OK);
        XrHirCaptures *captures = NULL;
        XrHirCaptureFaults faults = {0};
        XrCompileResourceStatus status = xr_hir_captures_build(source.view, resources, NULL, 0, &captures);
        ASSERT((status == XR_COMPILE_RESOURCE_OK) == (captures != NULL));
        if (captures)
            status = xr_hir_captures_order(captures, &faults);
        if (status == XR_COMPILE_RESOURCE_OK) {
            ASSERT(faults.count == 1 && faults.rows[0].rule == XR_HIR_CAPTURE_EARLY);
            status = xr_hir_captures_boundaries(captures, &faults);
        }
        if (peak && limit < peak) {
            ASSERT(status == XR_COMPILE_RESOURCE_MEMORY_LIMIT);
            ++failures;
        } else {
            ASSERT(status == XR_COMPILE_RESOURCE_OK);
            ASSERT(faults.count == 1 && faults.rows[0].rule == XR_HIR_CAPTURE_EXPORTED);
        }
        xr_hir_captures_free(captures);
        ASSERT(xr_compile_resources_stats(resources, &after) == XR_COMPILE_RESOURCE_OK);
        ASSERT(after.held_bytes == before.held_bytes);
        xr_compile_resources_release(resources);
        if (!peak) {
            peak = after.peak_bytes;
            ASSERT(peak > before.held_bytes && before.held_bytes > 0);
            limit = before.held_bytes - 1;
        }
    }
    source_close(&source);
    ASSERT(failures > 0);
}

static bool stop_query(const void *context) {
    return *(const bool *)context;
}

TEST(cancellation_between_capture_queries) {
    Source source;
    const char text[] = "fn f(x:i64=state){}\nexport fn g(){f()}\ng()\nvar state=42";
    ASSERT(source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    for (unsigned pass = 0; pass < 2; ++pass) {
        bool cancel = false;
        XrCompileRequestControl control = {0};
        XrCompileRequestOptions options = {.cancel_poll = stop_query, .cancel_context = &cancel};
        ASSERT(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XrHirCaptures *captures = NULL;
        ASSERT(xr_hir_captures_build(source.view, source.resources, &control, 0, &captures) == XR_COMPILE_RESOURCE_OK);
        XrHirCaptureFaults faults = {0};
        if (pass) {
            ASSERT(xr_hir_captures_order(captures, &faults) == XR_COMPILE_RESOURCE_OK);
            ASSERT(faults.count == 1);
        }
        cancel = true;
        XrCompileResourceStatus status = pass ? xr_hir_captures_boundaries(captures, &faults) :
            xr_hir_captures_order(captures, &faults);
        xr_hir_captures_free(captures);
        ASSERT(status == XR_COMPILE_RESOURCE_CANCELLED);
        ASSERT(!faults.count && !faults.rows);
    }
    source_close(&source);
}

int main(void) {
    RUN_TEST_SUITE("Captures of a script");
    RUN_TEST(a_function_captures_what_it_names);
    RUN_TEST(a_capture_passes_through_functions);
    RUN_TEST(a_statement_uses_what_has_a_value);
    RUN_TEST(the_caller_uses_only_the_defaults_it_needs);
    RUN_TEST(reordered_names_leave_only_the_gaps);
    RUN_TEST(default_dependencies_belong_to_the_selected_call);
    RUN_TEST(a_nested_default_is_checked_at_its_use);
    RUN_TEST(what_outlives_the_script_uses_none_of_it);
    RUN_TEST(each_binding_is_told_once);
    RUN_TEST(a_way_leads_from_a_function_to_a_binding);
    RUN_TEST(a_binding_that_no_function_uses_is_not_held);
    RUN_TEST(exclusion_releases_only_the_named_capture);
    RUN_TEST(captures_skip_excluded_constants_across_words);
    RUN_TEST(a_type_reads_its_own_names);
    RUN_TEST(default_captures_release_their_rows_on_failure);
    RUN_TEST(cancellation_between_capture_queries);
    printf("\n%d of %d passed\n", xr_tests_passed, xr_tests_run);
    return xr_tests_failed || xr_tests_passed != xr_tests_run;
}
