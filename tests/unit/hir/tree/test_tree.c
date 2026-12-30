/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_tree.c - Shapes, names and failures of the program tree
 */
#include "tree_source.h"

/* `(kind detail children)`; a missing optional child is `-`. */
static void put_node(const XrHirTreeView *view, XrHirId id, char *out) {
    if (!id) {
        put(out, "-");
        return;
    }
    const XrHirNode *node = &view->nodes[id - 1];
    put(out, "(");
    put(out, xr_hir_node_kind_name(node->kind));
    const char *detail = "";
    switch (node->kind) {
    case XR_HIR_NODE_BINARY: case XR_HIR_NODE_LOGICAL: case XR_HIR_NODE_UNARY:
        detail = xr_hir_operator_name(node->data);
        break;
    case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_BIND: case XR_HIR_NODE_NAME:
        detail = xr_hir_tree_text(view, view->definitions[node->data - 1].name, NULL);
        break;
    case XR_HIR_NODE_FIELD:
        detail = xr_hir_tree_text(view, view->members[node->member - 1].name, NULL);
        break;
    case XR_HIR_NODE_POISON:
        detail = xr_hir_poison_name(xr_hir_poison_reason(node->data));
        break;
    default:
        break;
    }
    if (*detail) {
        put(out, " ");
        put(out, detail);
    }
    for (uint32_t i = 0; i < node->count; ++i) {
        put(out, " ");
        put_node(view, view->links[node->first + i], out);
    }
    put(out, ")");
}

/* The last statement of the module as text. */
static bool shape_is(const char *text, const char *expected) {
    Source source;
    char actual[TEXT_LIMIT] = "";
    bool built = source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) &&
        source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK;
    if (built) {
        const XrHirNode *root = &source.view->nodes[source.view->modules[0].root - 1];
        put_node(source.view, source.view->links[root->first + root->count - 1], actual);
    }
    source_close(&source);
    if (built && !strcmp(actual, expected))
        return true;
    printf("\n    source:   %s\n    expected: %s\n    actual:   %s\n", text, expected, actual);
    return false;
}

TEST(updates_prepare_their_place_once) {
    ASSERT(shape_is("var a = 1\na += 2", "(update (reference a) (binary + (held) (int)))"));
    ASSERT(shape_is("var a = 1\na++", "(update (reference a) (binary + (held) (int)))"));
    ASSERT(shape_is("var a = 1\na--", "(update (reference a) (binary - (held) (int)))"));
    ASSERT(shape_is("fn f() -> i64 { return 1 }\nf().x -= 2",
        "(update (field x (call (reference f))) (binary - (held) (int)))"));
    ASSERT(shape_is("var a = [1]\na[0] *= 2",
        "(update (index (reference a) (int)) (binary * (held) (int)))"));
    ASSERT(shape_is("fn f() -> i64 { return 1 }\nvar m = {1: 2}\nm[f()] += f()",
        "(update (index (reference m) (call (reference f))) (binary + (held) (call (reference f))))"));
}

TEST(assignment_names_a_place) {
    ASSERT(shape_is("var a = [1]\na[0] = 2", "(assign (index (reference a) (int)) (int))"));
    ASSERT(shape_is("var a = 1\na.b = 2", "(assign (field b (reference a)) (int))"));
    ASSERT(shape_is("var a = 1\na = 2", "(assign (reference a) (int))"));
}

TEST(optional_chain_has_one_scope) {
    ASSERT(shape_is("var a = 1\na?.b.c",
        "(evaluate (optional-scope (field c (field b (optional-bind (reference a))))))"));
    ASSERT(shape_is("var a = 1\na?.b?.c(1)",
        "(evaluate (optional-scope (call (field c (optional-bind (field b (optional-bind (reference a))))) (int))))"));
    ASSERT(shape_is("var a = 1\na?.b().c[2]",
        "(evaluate (optional-scope (index (field c (call (field b (optional-bind (reference a))))) (int))))"));
    ASSERT(shape_is("var a = 1\n(a?.b()).c",
        "(evaluate (field c (optional-scope (call (field b (optional-bind (reference a)))))))"));
    ASSERT(shape_is("var a = 1\na ?? 2", "(evaluate (optional-else (reference a) (int)))"));
}

TEST(short_circuit_is_not_arithmetic) {
    ASSERT(shape_is("const a = true && false || true", "(bind a (logical || (logical && (bool) (bool)) (bool)))"));
    ASSERT(shape_is("const a = 1 + 2 + 3", "(bind a (binary + (binary + (int) (int)) (int)))"));
}

TEST(parentheses_share_a_node) {
    ASSERT(shape_is("const a = ((1 + 2)) * 3", "(bind a (binary * (binary + (int) (int)) (int)))"));
}

TEST(templates_format_their_values) {
    ASSERT(shape_is("var n = 1\nconst a = \"a${n}b\"", "(bind a (concat (string) (format (reference n)) (string)))"));
}

TEST(counted_loop_owns_its_variable) {
    ASSERT(shape_is("fn f(n: i64) { }\nfor (var i = 0; i < 3; i++) { f(i) }",
        "(block (bind i (int)) (loop (binary < (reference i) (int)) "
        "(block (evaluate (call (reference f) (reference i)))) "
        "(update (reference i) (binary + (held) (int)))))"));
    ASSERT(shape_is("while (true) { break }", "(loop (bool) (block (break)) -)"));
}

TEST(branches_keep_their_order) {
    ASSERT(shape_is("var a = 1\nif (true) { a = 2 } else { a = 3.0 }",
        "(if (bool) (block (assign (reference a) (int))) "
        "(block (assign (reference a) (float))))"));
    ASSERT(shape_is("if (true) { print(1) }", "(if (bool) (block (evaluate (call (reference print) (int)))) -)"));
    ASSERT(shape_is("const a = true ? 1 : 2.0", "(bind a (conditional (bool) (int) (float)))"));
    ASSERT(shape_is("const a = match (1) { n if (n > 0) => 2.0, 3..5 => null, _ => 'c' }",
        "(bind a (match (int) (arm (name n) (binary > (reference n) (int)) (float)) "
        "(arm (interval (int) (int)) - (null)) (arm (any) - (rune))))"));
}

TEST(iteration_binds_then_reads_its_source) {
    ASSERT(shape_is("for (k, v in {1: 2.0}) { print(k, v) }",
        "(for-in (bind k -) (bind v -) (map (int) (float)) "
        "(block (evaluate (call (reference print) (reference k) (reference v)))))"));
    ASSERT(shape_is("for (v in [1]) { continue }", "(for-in (bind v -) - (array (int)) (block (continue)))"));
}

TEST(calls_keep_their_callee_first) {
    ASSERT(shape_is("fn f(a: i64, b: f64) { }\nf(b: 1.0, a: 2)", "(evaluate (call (reference f) (float) (int)))"));
    ASSERT(shape_is("const a = [1, ...[2.0]]", "(bind a (array (int) (spread (array (float)))))"));
    ASSERT(shape_is("const a = [1, 2]\nconst b = a[0..1]",
        "(bind b (index (reference a) (range (int) (int))))"));
}

/* The kind of callable the last call of the program runs and the parameter of
 * each argument, `?` while a spread leaves it open, or `no fit`. */
static bool fills(const char *text, const char *expected) {
    Source source;
    char actual[TEXT_LIMIT] = "not built";
    if (source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) &&
        source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK) {
        const XrHirNode *last = NULL;
        for (uint32_t i = 0; i < source.view->node_count; ++i)
            if (source.view->nodes[i].kind == XR_HIR_NODE_CALL)
                last = &source.view->nodes[i];
        const XrHirCall *call = last ? &source.view->calls[last->data - 1] : NULL;
        *actual = 0;
        put(actual, !call ? "no call" : !call->callable ? "unknown" :
            xr_hir_def_kind_name(source.view->definitions[call->callable - 1].kind));
        if (call && call->callable && !call->fits)
            put(actual, " no fit");
        for (uint32_t a = 0; call && a + 1 < last->count; ++a) {
            uint32_t parameter = source.view->arguments[call->first_argument + a].parameter;
            char digits[] = {' ', parameter ? (char)('0' + parameter) : '?', 0};
            if (call->fits)
                put(actual, digits);
            else if (parameter)
                put(actual, " kept");
        }
    }
    source_close(&source);
    if (!strcmp(actual, expected))
        return true;
    printf("\n    source:   %s\n    expected: %s\n    actual:   %s\n", text, expected, actual);
    return false;
}

#define PAIR "fn f(a: i64, b: f64 = 2.0) { }\n"
#define REST "fn g(a: i64, ...more: i64) { }\n"
#define BASE "class A { init(v: i64) { }\n run(x: i64, y: i64) { } }\nclass B extends A { }\n"
TEST(arguments_find_their_parameters) {
    ASSERT(fills(PAIR "f(1, 2.0)", "function 1 2"));
    ASSERT(fills(PAIR "f(b: 2.0, a: 1)", "function 2 1"));
    ASSERT(fills(PAIR "f(1)", "function 1"));
    ASSERT(fills("fn m() { f(b: 2.0, a: 1) }\n" PAIR, "function 2 1"));
    ASSERT(fills(REST "g(1)", "function 1"));
    ASSERT(fills(REST "g(1, 2, 3)", "function 1 2 2"));
    ASSERT(fills(PAIR "const t = (1, 2.0)\nf(...t)", "function 1"));
    ASSERT(fills(PAIR "const t = (1, 2)\nf(...t, 1)", "function no fit"));
    ASSERT(fills(REST "const t = (1, 2)\ng(1, ...t, 3)", "function 1 2 2"));
}

TEST(arguments_that_do_not_fit_fill_nothing) {
    ASSERT(fills(PAIR "f()", "function no fit"));
    ASSERT(fills(PAIR "f(1, 2.0, 3)", "function no fit"));
    ASSERT(fills(PAIR "f(1, c: 2.0)", "function no fit"));
    ASSERT(fills(PAIR "f(1, a: 2)", "function no fit"));
    ASSERT(fills(PAIR "f(a: 1, 2.0)", "function no fit"));
    ASSERT(fills(PAIR "f(b: 2.0)", "function no fit"));
    ASSERT(fills(REST "g(a: 1, more: 2)", "function no fit"));
}

TEST(construction_runs_the_nearest_init) {
    ASSERT(fills(BASE "A(v: 3)", "constructor 1"));
    ASSERT(fills(BASE "B(3)", "constructor 1"));
    ASSERT(fills(BASE "type C = B\nC(3)", "constructor 1"));
    ASSERT(fills("fn m() { C(3) }\n" BASE "type C = B", "constructor 1"));
    ASSERT(fills(BASE "class D extends B { init() { super(4) } }", "constructor 1"));
    ASSERT(fills(BASE "class D extends B { start() { super.run(y: 1, x: 2) } }", "method 2 1"));
    ASSERT(fills(BASE "class D extends B { start() { const f = fn() { super.run(1, 2) } } }", "method 1 2"));
    ASSERT(fills("class E { }\nE()", "unknown"));
    ASSERT(fills(BASE "fn h(a: A) { a.run(1, 2) }", "method 1 2"));
    ASSERT(fills(BASE "fn h(a: B) { a.run(y: 1, x: 2) }", "method 2 1"));
    ASSERT(fills(BASE "fn h(a: B) { a.walk(1) }", "unknown"));
}

TEST(effects_wrap_their_body) {
    ASSERT(shape_is("fn f() { defer { print(1) }\n throw null }",
        "(function (block (defer (block (evaluate (call (reference print) (int))))) (throw (null))) -)"));
    ASSERT(shape_is("try { print(1) } catch (e) { print(e) }",
        "(handle (block (evaluate (call (reference print) (int)))) "
        "(catch (bind e -) (block (evaluate (call (reference print) (reference e))))))"));
}

TEST(selection_reads_its_channel_first) {
    ASSERT(shape_is("const c = Channel<i64>(1)\nselect {\n 5 to c => { }\n v from c => { print(v) }\n _ => { }\n}",
        "(select (select-arm (reference c) (int) - (block)) "
        "(select-arm (reference c) - (bind v -) (block (evaluate (call (reference print) (reference v))))) "
        "(select-arm - - - (block)))"));
}

TEST(provide_begins_with_its_body) {
    ASSERT(shape_is("const k = ContextKey<i64>(1)\nprovide (k: 2) { print(3.0) }",
        "(provide (block (evaluate (call (reference print) (float)))) (reference k) (int))"));
}

TEST(declarations_hold_their_parts) {
    ASSERT(shape_is("fn f(a: i64 = 1, b: f64 = 2.0) -> i64 { return a }",
        "(function (block (return (reference a))) - (parameter (int) -) (parameter (float) -))"));
    ASSERT(shape_is("class A { init(v: i64) { } }\n"
        "class B extends A {\n x: i64 = 3\n init() { super(4)\n this.x = 5 }\n}",
        "(type (member (int)) (function (block (evaluate (call (super) (int))) "
        "(assign (field x (this)) (int))) -))"));
}

TEST(destructuring_evaluates_once) {
    ASSERT(shape_is("const (a, _, b) = (1, 2, 3)",
        "(destructure (tuple (int) (int) (int)) (bind a (project (held))) - (bind b (project (held))))"));
    ASSERT(shape_is("var a = 1\nvar b = 2\n(a, _, b) = (3, 4, 5)",
        "(destructure (tuple (int) (int) (int)) (assign (reference a) (project (held))) - "
        "(assign (reference b) (project (held))))"));
}

TEST(comparisons_have_no_receiver_and_cannot_suspend) {
    Source source;
    ASSERT(source_parse(&source, "struct V {\n"
        "    operator ==(a: V, b: V) -> bool { return true }\n"
        "    operator <(a: V, b: V) -> bool { return false }\n"
        "    static ordinary(a: V, b: V) -> bool { return true }\n"
        "}\n", (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    const XrHirTreeView *view = source.view;
    uint32_t methods = 0;
    for (uint32_t i = 0; i < view->definition_count; ++i) {
        const XrHirDefinition *member = &view->definitions[i];
        if (member->kind != XR_HIR_DEF_METHOD) continue;
        const char *name = xr_hir_tree_text(view, member->name, NULL);
        bool ordinary = !strcmp(name, "ordinary");
        ASSERT(ordinary || !strcmp(name, "==") || !strcmp(name, "<"));
        ASSERT(xr_hir_tree_find(source.tree, member->parent, name, strlen(name)) == (ordinary ? i + 1 : 0));
        ASSERT(member->operator_code == (ordinary ? 0 : !strcmp(name, "==") ? XR_HIR_EQUAL + 1 : XR_HIR_LESS + 1));
        ASSERT(member->flags & XR_HIR_DEF_STATIC);
        ASSERT(((member->flags & XR_HIR_DEF_NO_SUSPEND) != 0) == !ordinary);
        ASSERT(member->signature && !view->signatures[member->signature - 1].receiver);
        ASSERT(view->definitions[member->parent - 1].comparisons == (XR_HIR_HAS_EQUAL | XR_HIR_HAS_LESS));
        ASSERT(!member->operator_issue);
        ++methods;
    }
    ASSERT(methods == 3);
    source_close(&source);
}

TEST(written_order_can_use_derived_equality) {
    Source source;
    ASSERT(source_parse(&source, "@derive(Eq)\n"
        "struct V {\n    n: i64\n"
        "    operator <(a: V, b: V) -> bool { return a.n < b.n }\n"
        "}\n@derive(Eq, Ord)\nenum Tag { A, B }\n",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    const XrHirTreeView *view = source.view;
    XrHirDefId module = view->modules[0].definition;
    XrHirDefId record = xr_hir_tree_find(source.tree, module, "V", 1);
    XrHirDefId tag = xr_hir_tree_find(source.tree, module, "Tag", 3);
    ASSERT(record && tag);
    const XrHirDefinition *owner = &view->definitions[record - 1];
    ASSERT(owner->comparisons == (XR_HIR_DERIVES_EQUAL | XR_HIR_HAS_LESS));
    ASSERT(!xr_hir_comparison_owner_refusal(owner, false));
    ASSERT(owner->last && view->definitions[owner->last - 1].operator_code == XR_HIR_LESS + 1);
    ASSERT(!xr_hir_operator_refusal(&view->definitions[owner->last - 1]));
    ASSERT(view->definitions[tag - 1].comparisons == (XR_HIR_DERIVES_EQUAL | XR_HIR_DERIVES_LESS));
    source_close(&source);
}

TEST(comparison_calls_keep_source_order) {
    Source source;
    ASSERT(source_parse(&source, "struct V<T> {\n"
        "    operator ==(a: V<T>, b: V<T>) -> bool { return true }\n"
        "    operator <(a: V<T>, b: V<T>) -> bool { return false }\n"
        "}\nfn f(a: V<i64>, b: V<i64>) -> bool { return a <= b && a != b && a > b }\n",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    const XrHirTreeView *view = source.view;
    uint32_t comparisons = 0;
    for (uint32_t i = 0; i < view->node_count; ++i) {
        const XrHirNode *row = &view->nodes[i];
        if (row->kind != XR_HIR_NODE_BINARY) continue;
        ASSERT(row->count == 2 && row->operator_call && row->operator_call <= view->call_count);
        const XrHirCall *call = &view->calls[row->operator_call - 1];
        ASSERT(call->form == XR_HIR_CALL_DIRECT && call->target && call->target == call->callable && call->fits);
        ASSERT(call->type_count == 1 && view->call_types[call->first_type]);
        const bool equality = row->data == XR_HIR_UNEQUAL;
        ASSERT(view->definitions[call->callable - 1].operator_code == (equality ? XR_HIR_EQUAL : XR_HIR_LESS) + 1);
        ASSERT(view->arguments[call->first_argument].parameter == (equality ? 1u : 2u));
        ASSERT(view->arguments[call->first_argument + 1].parameter == (equality ? 2u : 1u));
        const XrHirNode *first = &view->nodes[view->links[row->first] - 1];
        const XrHirNode *second = &view->nodes[view->links[row->first + 1] - 1];
        ASSERT(!strcmp(xr_hir_tree_text(view, view->definitions[first->data - 1].name, NULL), "a"));
        ASSERT(!strcmp(xr_hir_tree_text(view, view->definitions[second->data - 1].name, NULL), "b"));
        ++comparisons;
    }
    ASSERT(comparisons == 3);
    source_close(&source);
}

TEST(alternatives_bind_one_name) {
    Source source;
    ASSERT(source_parse(&source, "const v = (1, 2)\nmatch (v) { (a, 1), (1, a) => a, _ => 0 }",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    uint32_t names = 0, bindings = 0;
    for (uint32_t i = 0; i < source.view->node_count; ++i)
        names += source.view->nodes[i].kind == XR_HIR_NODE_NAME;
    for (uint32_t i = 0; i < source.view->definition_count; ++i)
        bindings += !strcmp(xr_hir_tree_text(source.view, source.view->definitions[i].name, NULL), "a");
    ASSERT(names == 2 && bindings == 1);
    source_close(&source);
}

TEST(names_follow_their_scope) {
    /* The initial value still sees the outer name. */
    Source source;
    ASSERT(source_parse(&source, "const x = 1\nfn f() -> i64 { const x = x + 1\n return x }",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    XrHirDefId seen[2] = {0};
    uint32_t count = 0;
    for (uint32_t i = 0; i < source.view->node_count; ++i)
        if (source.view->nodes[i].kind == XR_HIR_NODE_REFERENCE && count < 2)
            seen[count++] = source.view->nodes[i].data;
    ASSERT(count == 2 && seen[0] != seen[1]);
    ASSERT(source.view->definitions[seen[0] - 1].flags & XR_HIR_DEF_MODULE_LEVEL);
    ASSERT(!(source.view->definitions[seen[1] - 1].flags & XR_HIR_DEF_MODULE_LEVEL));
    source_close(&source);
}

TEST(local_function_values_name_themselves) {
    ASSERT(shape_is("fn f() -> i64 { const g = fn() -> i64 { return g() }\n return g() }",
        "(function (block (bind g (closure (function (block (return (call (reference g)))) -))) "
        "(return (call (reference g)))) -)"));
}

TEST(alias_and_value_may_share_a_name) {
    ASSERT(shape_is("type size = i64\nconst size = 7\nconst a = size", "(bind a (reference size))"));
    Source source;
    ASSERT(source_parse(&source, "fn f(v: size) -> i64 { return v }\nconst size = 7\ntype size = i64",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    /* The parser replaces a known alias, so the use comes first. */
    for (uint32_t i = 0; i < source.view->definition_count; ++i)
        ASSERT(!(source.view->definitions[i].flags & XR_HIR_DEF_AMBIGUOUS));
    bool named = false;
    for (uint32_t i = 0; i < source.view->type_count; ++i)
        named |= source.view->types[i].target &&
            source.view->definitions[source.view->types[i].target - 1].kind == XR_HIR_DEF_ALIAS;
    ASSERT(named);
    source_close(&source);
}

/* What the call in the last statement of the entry module calls: a definition
 * kind, or the reason why there is none. */
static const char *entry_calls(const char *entry, const char *library, char *shape) {
    Source source;
    AstNode *imported = NULL;
    const char *result = "not built";
    *shape = 0;
    if (source_parse(&source, entry, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) &&
        xr_compile_parse_with_source(source.session, library, "lib.xr", &imported) == XR_PARSE_OK) {
        XrHirTreeModule modules[] = {{"main", source.program, NULL, NULL, 0}, {"lib", imported, NULL, NULL, 0}};
        XrHirTreeInput input = {.resources = source.resources, .modules = modules, .module_count = 2,
            .import = import_library};
        if (xr_hir_tree_build(&input, &source.tree) == XR_COMPILE_RESOURCE_OK) {
            const XrHirTreeView *view = xr_hir_tree_view(source.tree);
            const XrHirNode *root = &view->nodes[view->modules[0].root - 1];
            const XrHirNode *last = &view->nodes[view->links[root->first + root->count - 1] - 1];
            const XrHirNode *call = &view->nodes[view->links[last->first] - 1];
            const XrHirNode *callee = &view->nodes[view->links[call->first] - 1];
            put_node(view, view->links[root->first + root->count - 1], shape);
            XrHirDefId target = callee->kind == XR_HIR_NODE_REFERENCE ? callee->data : 0;
            while (target && view->definitions[target - 1].target)
                target = view->definitions[target - 1].target;
            result = target ? xr_hir_def_kind_name(view->definitions[target - 1].kind) :
                xr_hir_poison_name(xr_hir_poison_reason(callee->data));
        }
    }
    xr_program_destroy(imported);
    source_close(&source);
    return result;
}

TEST(imports_see_only_exports) {
    static const char library[] = "export fn shown() { }\nfn hidden() { }";
    char shape[TEXT_LIMIT];
    ASSERT(!strcmp(entry_calls("import { shown } from \"./lib\"\nshown()", library, shape), "function"));
    ASSERT(!strcmp(entry_calls("import { shown as other } from \"./lib\"\nother()", library, shape), "function"));
    ASSERT(!strcmp(entry_calls("import \"./lib\" as lib\nlib.shown()", library, shape), "function"));
    ASSERT(!strcmp(entry_calls("import \"./lib\" as lib\nlib.hidden()", library, shape), "unknown export"));
    ASSERT(!strcmp(entry_calls("import { hidden } from \"./lib\"\nhidden()", library, shape), "import"));
}

TEST(forwarded_exports_are_not_local_names) {
    static const char library[] = "export fn shown() { }";
    char shape[TEXT_LIMIT];
    ASSERT(!strcmp(entry_calls("export { shown } from \"./lib\"\nshown()", library, shape), "unknown name"));
}

/* A value may hide a type from expressions, never from a written type. */
TEST(types_look_past_values) {
    Source source;
    ASSERT(source_parse(&source, "class Box { }\nfn f(Box: i64) { const b: Box? = null }",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    uint32_t classes = 0;
    for (uint32_t i = 0; i < source.view->type_count; ++i)
        classes += source.view->types[i].target &&
            source.view->definitions[source.view->types[i].target - 1].kind == XR_HIR_DEF_CLASS;
    ASSERT(classes == 1 && !source.view->unresolved_count);
    source_close(&source);
}

static uint32_t typed_nodes(const XrHirTreeView *view) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < view->node_count; ++i)
        count += view->nodes[i].type != 0;
    return count;
}

/* A tree has its names before anything in it has a type. */
TEST(types_come_after_names) {
    Source source;
    ASSERT(source_parse(&source, "fn twice(n: i64) -> i64 { return n * 2 }\nconst a = twice(4)",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    XrHirTreeModule module = {"main", source.program, NULL, NULL, 0};
    XrHirTreeInput input = {.resources = source.resources, .modules = &module, .module_count = 1};
    ASSERT(xr_hir_tree_build(&input, &source.tree) == XR_COMPILE_RESOURCE_OK);
    const XrHirTreeView *view = xr_hir_tree_view(source.tree);
    const XrHirDefId owner = view->modules[0].definition;
    const XrHirDefId twice = xr_hir_tree_find(source.tree, owner, "twice", 5);
    ASSERT(twice && view->definitions[twice - 1].kind == XR_HIR_DEF_FUNCTION);
    ASSERT(xr_hir_tree_find(source.tree, owner, "a", 1) && !xr_hir_tree_find(source.tree, owner, "n", 1));
    ASSERT(!xr_hir_tree_find(source.tree, owner, "never written", 13));
    ASSERT(!typed_nodes(view));
    ASSERT(xr_hir_tree_infer(source.tree, NULL) == XR_COMPILE_RESOURCE_OK);
    ASSERT(typed_nodes(xr_hir_tree_view(source.tree)));
    source_close(&source);
}

typedef struct Library {
    XrHirTreeModule modules[2];
} Library;

static uint32_t give_library(void *owner, uint32_t module, const char *space, const char *name,
    const XrHirTreeModule **modules, uint32_t *count) {
    Library *library = owner;
    (void)module;
    if (space || (strcmp(name, "Recv") && strcmp(name, "Range")))
        return 0;
    *modules = library->modules;
    *count = 2;
    return 2;
}

/* The modules of a program once its types are known, times ten, and those that
 * it had when only its names were. */
static uint32_t modules_of(const char *text) {
    static const char declarations[] = "export enum Recv<T> { Value { value: T }, Closed }\nexport class Range { }";
    Source source;
    AstNode *imported = NULL;
    uint32_t count = 0;
    if (source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}) &&
        xr_compile_parse_with_source(source.session, declarations, "lib.xr", &imported) == XR_PARSE_OK) {
        Library library = {.modules = {{"main", source.program, NULL, NULL, 0}, {"lib", imported, "prelude", NULL, 0}}};
        XrHirTreeInput input = {.resources = source.resources, .modules = library.modules, .module_count = 1,
            .library = give_library, .owner = &library};
        if (xr_hir_tree_build(&input, &source.tree) == XR_COMPILE_RESOURCE_OK) {
            count = xr_hir_tree_view(source.tree)->module_count;
            if (xr_hir_tree_infer(source.tree, NULL) == XR_COMPILE_RESOURCE_OK)
                count += 10 * xr_hir_tree_view(source.tree)->module_count;
        }
    }
    xr_program_destroy(imported);
    source_close(&source);
    return count;
}

TEST(library_modules_come_when_they_are_needed) {
    ASSERT(modules_of("print(1)") == 11);
    ASSERT(modules_of("fn f(r: Recv<i64>) { }") == 22);
    ASSERT(modules_of("const r = 1..3") == 21); /* no name, but the value has the type */
    ASSERT(modules_of("fn f(rx: Receiver<i64>) { for (x in rx) { } }") == 21);
    ASSERT(modules_of("for (x in 1..3) { }") == 11); /* counts without a value of the type */
    ASSERT(modules_of("enum Recv { Closed }\nfn f(r: Recv) { }") == 11);
    ASSERT(modules_of("fn f(Range: i64) -> i64 { return Range }") == 11);
}

TEST(unknown_names_keep_their_operands) {
    ASSERT(shape_is("missing(1)", "(evaluate (call (poison unknown name) (int)))"));
    ASSERT(shape_is("const a = this", "(bind a (poison no receiver))"));
}

/* Every limit below the need fails cleanly and leaves nothing behind. */
TEST(memory_failures_release_everything) {
    static const char text[] = "enum E { A, B { x: i64 } }\nclass C { v: i64\n init(v: i64) { this.v = v } }\n"
        "struct Key<T> { operator ==(a: Key<T>, b: Key<T>) -> bool { return true } }\n"
        "fn same(a: Key<i64>, b: Key<i64>) -> bool { return a != b }\n"
        "fn f<T>(a: T, b: i64 = 2) -> i64 { var t = b\n for (n in [1, 2]) { t += n }\n return t }\n"
        "print(\"${f(1)}\", match (E.A) { E.B{x} => x, _ => 0 }, C(3)?.v)";
    XrCompileResourceStats parsed = {0}, built = {0};
    Source source;
    ASSERT(source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, 1u << 24, false}));
    ASSERT(xr_compile_resources_stats(source.resources, &parsed) == XR_COMPILE_RESOURCE_OK);
    ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK);
    ASSERT(xr_compile_resources_stats(source.resources, &built) == XR_COMPILE_RESOURCE_OK);
    uint64_t need = built.peak_bytes;
    source_close(&source);
    ASSERT(need > parsed.held_bytes);
    uint32_t failures = 0;
    for (uint64_t limit = parsed.peak_bytes; limit < need; limit += 64) {
        ASSERT(source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, limit, false}));
        XrCompileResourceStats before = {0}, after = {0};
        ASSERT(xr_compile_resources_stats(source.resources, &before) == XR_COMPILE_RESOURCE_OK);
        ASSERT(source_build(&source, NULL) == XR_COMPILE_RESOURCE_MEMORY_LIMIT);
        ASSERT(!source.tree);
        ASSERT(xr_compile_resources_stats(source.resources, &after) == XR_COMPILE_RESOURCE_OK);
        ASSERT(after.held_bytes == before.held_bytes);
        source_close(&source);
        ++failures;
    }
    ASSERT(failures > 0);
}

static bool always_cancel(const void *context) {
    (void)context;
    return true;
}

TEST(cancellation_stops_a_long_build) {
    size_t length = 0;
    char *text = malloc(1u << 20);
    ASSERT(text != NULL);
    for (int i = 0; i < 20000; ++i)
        length += (size_t)snprintf(text + length, (1u << 20) - length, "print(%d)\n", i);
    Source source;
    ASSERT(source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    free(text);
    XrCompileRequestOptions options = {.cancel_poll = always_cancel};
    XrCompileRequestControl control = {0};
    ASSERT(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    ASSERT(source_build(&source, &control) == XR_COMPILE_RESOURCE_CANCELLED);
    ASSERT(!source.tree);
    source_close(&source);
}

int main(void) {
    RUN_TEST_SUITE("Program tree");
    RUN_TEST(updates_prepare_their_place_once);
    RUN_TEST(assignment_names_a_place);
    RUN_TEST(optional_chain_has_one_scope);
    RUN_TEST(short_circuit_is_not_arithmetic);
    RUN_TEST(parentheses_share_a_node);
    RUN_TEST(templates_format_their_values);
    RUN_TEST(counted_loop_owns_its_variable);
    RUN_TEST(branches_keep_their_order);
    RUN_TEST(iteration_binds_then_reads_its_source);
    RUN_TEST(calls_keep_their_callee_first);
    RUN_TEST(arguments_find_their_parameters);
    RUN_TEST(arguments_that_do_not_fit_fill_nothing);
    RUN_TEST(construction_runs_the_nearest_init);
    RUN_TEST(effects_wrap_their_body);
    RUN_TEST(selection_reads_its_channel_first);
    RUN_TEST(provide_begins_with_its_body);
    RUN_TEST(declarations_hold_their_parts);
    RUN_TEST(destructuring_evaluates_once);
    RUN_TEST(comparisons_have_no_receiver_and_cannot_suspend);
    RUN_TEST(written_order_can_use_derived_equality);
    RUN_TEST(comparison_calls_keep_source_order);
    RUN_TEST(alternatives_bind_one_name);
    RUN_TEST(names_follow_their_scope);
    RUN_TEST(local_function_values_name_themselves);
    RUN_TEST(alias_and_value_may_share_a_name);
    RUN_TEST(imports_see_only_exports);
    RUN_TEST(forwarded_exports_are_not_local_names);
    RUN_TEST(types_look_past_values);
    RUN_TEST(types_come_after_names);
    RUN_TEST(library_modules_come_when_they_are_needed);
    RUN_TEST(unknown_names_keep_their_operands);
    RUN_TEST(memory_failures_release_everything);
    RUN_TEST(cancellation_stops_a_long_build);
    printf("\n%d of %d passed\n", xr_tests_passed, xr_tests_run);
    return xr_tests_failed || xr_tests_passed != xr_tests_run;
}
