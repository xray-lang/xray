/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_withdraw.c - What goes with a mistake that is taken out of a program
 */
#include "tree_source.h"

enum { LINES = 32 };

typedef struct Program {
    Source source;
    AstNode *imported;
    XrHirId at[LINES]; /* the statement where a line starts */
    uint32_t count;
} Program;

/* A node comes before the nodes under it, so the first one of a line is the
 * outermost. */
static void find_lines(Program *program, XrHirId node) {
    const XrHirTreeView *view = program->source.view;
    const XrHirNode *row = &view->nodes[node - 1];
    uint32_t line = view->spans[node - 1].line;
    if (line && line <= program->count && row->kind != XR_HIR_NODE_MODULE && row->kind != XR_HIR_NODE_BLOCK &&
        !program->at[line - 1])
        program->at[line - 1] = node;
    for (uint32_t i = 0; i < row->count; ++i)
        if (view->links[row->first + i])
            find_lines(program, view->links[row->first + i]);
}

static bool program_open(Program *program, const char *text, const char *library) {
    *program = (Program){0};
    Source *source = &program->source;
    if (!source_parse(source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) ||
        (library && xr_compile_parse_with_source(source->session, library, "lib.xr", &program->imported) != XR_PARSE_OK))
        return false;
    XrHirTreeModule modules[] = {{"main", source->program, NULL, NULL, 0}, {"lib", program->imported, NULL, NULL, 0}};
    XrHirTreeInput input = {.resources = source->resources, .modules = modules, .module_count = library ? 2 : 1,
        .import = library ? import_library : NULL};
    if (xr_hir_tree_build(&input, &source->tree) != XR_COMPILE_RESOURCE_OK ||
        xr_hir_tree_infer(source->tree, NULL) != XR_COMPILE_RESOURCE_OK)
        return false;
    source->view = xr_hir_tree_view(source->tree);
    program->count = 1;
    for (const char *at = text; (at = strchr(at, '\n')) && program->count < LINES; ++at)
        ++program->count;
    find_lines(program, source->view->modules[0].root);
    return true;
}

static void program_close(Program *program) {
    xr_program_destroy(program->imported);
    source_close(&program->source);
}

/* One letter for each line: gone, partly gone, `.` for what is left alone and
 * `-` for a line that only closes a block. */
static const char *marks(const Program *program, char *out) {
    for (uint32_t i = 0; i < program->count; ++i) {
        uint32_t flags = program->at[i] ? program->source.view->nodes[program->at[i] - 1].flags : 0;
        out[i] = !program->at[i] ? '-' : flags & XR_HIR_FLAG_GONE ? 'x' : flags & XR_HIR_FLAG_PARTIAL ? 'p' : '.';
    }
    out[program->count] = 0;
    return out;
}

static bool left_is(const char *text, uint32_t line, bool whole, const char *expected) {
    Program program;
    char actual[LINES + 1] = "not built";
    bool taken = false, again = true;
    if (program_open(&program, text, NULL)) {
        const XrHirMistake mistake = {.node = program.at[line - 1]};
        if (xr_hir_tree_withdraw(program.source.tree, &mistake, 1, whole, &taken) == XR_COMPILE_RESOURCE_OK)
            marks(&program, actual);
        /* What is gone cannot be taken out again. */
        if (xr_hir_tree_withdraw(program.source.tree, &mistake, 1, whole, &again) != XR_COMPILE_RESOURCE_OK)
            again = true;
    }
    program_close(&program);
    if (taken && !again && !strcmp(actual, expected))
        return true;
    printf("\n    %s\n    expected: %s\n    actual:   %s, taken %d, again %d\n", text, expected, actual, taken, again);
    return false;
}

TEST(what_uses_a_name_goes_with_it) {
    ASSERT(left_is("const a = 1\nconst b = a + 1\nprint(b)\nprint(2)", 1, false, "xxx."));
    ASSERT(left_is("const a = 1\nconst b = a + 1\nprint(b)\nprint(a)", 3, false, "..x."));
    ASSERT(left_is("fn f() { }\nfn g() { f() }\ng()\nprint(1)", 1, false, "xp.."));
}

TEST(the_rest_of_a_body_stays) {
    static const char text[] = "fn f(a: i64) -> i64 {\n    const b = a + 1\n    print(b)\n    print(a)\n    return a\n}\nprint(f(1))";
    ASSERT(left_is(text, 2, false, "pxx..-."));
    ASSERT(left_is(text, 2, true, "pxxxx-."));
}

TEST(a_closure_goes_as_a_value) {
    static const char text[] = "const f = () => {\n    print(1)\n    print(2)\n}\nf()\nprint(3)";
    ASSERT(left_is(text, 2, false, "px.-.."));
    ASSERT(left_is(text, 2, true, "xxx-x."));
}

TEST(what_names_a_type_goes_with_it) {
    ASSERT(left_is("struct P { x: i64 }\nfn g(p: P) { }\nconst q: Array<P> = []\nprint(q)\nprint(1)", 1, false, "xxxx."));
    ASSERT(left_is("struct P { x: i64 }\nstruct Q { p: P }\nstruct R { q: Q? }\nfn h(r: R) { }\nprint(1)", 1, false, "xxxx."));
}

TEST(a_method_goes_alone_unless_others_answer_for_it) {
    ASSERT(left_is("struct S {\n    x: i64\n    operator ==(a: S, b: S) -> bool { return true }\n"
        "    operator <(a: S, b: S) -> bool { return false }\n}\n"
        "const s = S{x: 1}\nprint(s <= s)\nprint(s != s)", 4, false, "p..x-.x."));
    ASSERT(left_is("struct S {\n    x: i64\n    bad() -> i64 { return 1 }\n    good() -> i64 { return 2 }\n}\n"
        "const s = S{x: 1}\nprint(s.bad())\nprint(s.good())", 3, false, "p.x.-.x."));
    ASSERT(left_is("class S {\n    x: i64 = 1\n    bad() -> i64 { return 1 }\n    good() -> i64 { return 2 }\n}\n"
        "const s = S()\nprint(s.bad())\nprint(s.good())", 3, false, "p.x.-.x."));
    ASSERT(left_is("export class S {\n    x: i64 = 1\n    bad() -> i64 { return 1 }\n    good() -> i64 { return 2 }\n}\n"
        "const s = S()\nprint(s.bad())\nprint(s.good())", 3, false, "p.x.-.x."));
    ASSERT(left_is("export open class S {\n    x: i64 = 1\n    bad() -> i64 { return 1 }\n    good() -> i64 { return 2 }\n}\n"
        "const s = S()\nprint(s.good())\nprint(1)", 3, false, "xxxx-xx."));
    ASSERT(left_is("class S {\n    x: i64 = 1\n    bad() -> i64 { return 1 }\n    good() -> i64 { return 2 }\n}\n"
        "class Child extends S {}\nconst s = S()\nprint(s.good())\nprint(1)", 3, false, "xxxx-xxx."));
    ASSERT(left_is("interface I {\n    f() -> i64\n}\nclass S implements I {\n    f() -> i64 { return 1 }\n}\n"
        "print(S().f())\nprint(1)", 5, false, "..-xx-x."));
}

TEST(a_test_that_is_gone_proves_nothing) {
    ASSERT(left_is("fn f(v: i64?) {\n    if (v == null) { return }\n    print(v + 1)\n    print(1)\n}", 2, false, "pxx.-"));
}

/* An imported name goes alone, and with it what uses it. */
static bool import_left_is(const char *text, const char *name, const char *expected) {
    Program program;
    char actual[LINES + 1] = "not built";
    bool taken = false;
    if (program_open(&program, text, "export fn shown() { }\nfn hidden() { }")) {
        const XrHirTreeView *view = program.source.view;
        XrHirMistake mistake = {0};
        for (uint32_t i = 0; i < view->definition_count; ++i)
            if (view->definitions[i].kind == XR_HIR_DEF_IMPORT &&
                !strcmp(xr_hir_tree_text(view, view->definitions[i].name, NULL), name))
                mistake.name = i + 1;
        if (xr_hir_tree_withdraw(program.source.tree, &mistake, 1, false, &taken) == XR_COMPILE_RESOURCE_OK)
            marks(&program, actual);
    }
    program_close(&program);
    if (taken && !strcmp(actual, expected))
        return true;
    printf("\n    %s\n    expected: %s\n    actual:   %s, taken %d\n", text, expected, actual, taken);
    return false;
}

TEST(a_name_goes_without_its_import) {
    ASSERT(import_left_is("import { shown, hidden } from \"./lib\"\nshown()\nhidden()\nprint(1)", "hidden", "..x."));
    ASSERT(import_left_is("import { shown, hidden as other } from \"./lib\"\nfn f() {\n    other()\n    shown()\n}\nf()",
        "other", ".px.-."));
}

/* A partial syntax tree can contain an import that never introduced names.
 * Build the tree directly so the parser cannot discard the item first. */
TEST(an_unbound_import_has_no_names_to_remove) {
    ImportMember members[] = {{.name = "abs"}, {.name = "min"}};
    for (int count = 0; count <= 2; count += 2) {
        AstNode item = {.type = AST_IMPORT_STMT, .node_id = 1,
            .as.import_stmt = {.module_name = "math", .members = members, .member_count = count}};
        AstNode *inside[] = {&item};
        AstNode block = {.type = AST_BLOCK, .node_id = 2, .as.block = {.statements = inside, .count = 1}};
        AstNode *top[] = {&block};
        AstNode program = {.type = AST_PROGRAM, .node_id = 3, .as.program = {.statements = top, .count = 1}};
        Source source = {.program = &program};
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
        ASSERT(xr_compile_resources_new(&limits, &source.resources) == XR_COMPILE_RESOURCE_OK);
        ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
        ASSERT(source.view->syntax_node_count && source.view->import_count == 1);
        ASSERT(!source.view->imports[0].first_definition);
        const XrHirId at = source.view->syntax_nodes[0];
        ASSERT(at && source.view->nodes[at - 1].kind == XR_HIR_NODE_IMPORT);
        const XrHirMistake mistake = {.node = at};
        bool taken = false;
        ASSERT(xr_hir_tree_withdraw(source.tree, &mistake, 1, false, &taken) == XR_COMPILE_RESOURCE_OK && taken);
        ASSERT(source.view->nodes[at - 1].kind == XR_HIR_NODE_POISON);
        ASSERT(source.view->nodes[at - 1].flags & XR_HIR_FLAG_GONE);
        ASSERT(xr_hir_tree_withdraw(source.tree, &mistake, 1, false, &taken) == XR_COMPILE_RESOURCE_OK && !taken);
        source_close(&source);
    }
}

int main(void) {
    RUN_TEST_SUITE("Mistakes taken out of the tree");
    RUN_TEST(what_uses_a_name_goes_with_it);
    RUN_TEST(the_rest_of_a_body_stays);
    RUN_TEST(a_closure_goes_as_a_value);
    RUN_TEST(what_names_a_type_goes_with_it);
    RUN_TEST(a_method_goes_alone_unless_others_answer_for_it);
    RUN_TEST(a_test_that_is_gone_proves_nothing);
    RUN_TEST(a_name_goes_without_its_import);
    RUN_TEST(an_unbound_import_has_no_names_to_remove);
    printf("\n%d of %d passed\n", xr_tests_passed, xr_tests_run);
    return xr_tests_failed || xr_tests_passed != xr_tests_run;
}
