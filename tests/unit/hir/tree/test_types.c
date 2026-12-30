/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_types.c - Types of expressions in the program tree
 *
 * KEY CONCEPT:
 *   A program gives values to names that are all called `r`. The test compares
 *   what those names hold, in the order they are written. `?` is a type the
 *   tree does not claim to know.
 */
#include "tree_source.h"
#include "types/xty_pool.h"

static void put_type(const XrHirTreeView *view, XrHirTypeId type, char *out) {
    static const char *const scalars[] = {"()", "bool", "i64", "string", "?", "i8", "i16", "i32", "u8", "u16", "u32",
        "u64", "f32", "f64", "Error", "?", "rune", "Never"};
    static const char *const kinds[] = {"?", "fn", "Array", "Cell", "?", "Optional", "Tuple", "Atomic", "Task", "Map",
        "Set", "Slice", "MutSlice", "Iterator", "Channel", "Errors", "Ptr", "MutPtr", "Fixed", "Union", "Sender",
        "Receiver"};
    const XrXirTypeNode *node = type ? xr_xir_type_node(view->pool, xr_hir_type_of(type)) : NULL;
    if (!node) {
        uint32_t plain = type - 1;
        put(out, !type ? "?" : plain < sizeof(scalars) / sizeof(*scalars) ? scalars[plain] : "T");
        return;
    }
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        XrHirDefId definition = view->nominals[node->nominal.declaration];
        put(out, xr_hir_tree_text(view, view->definitions[definition - 1].name, NULL));
        for (uint32_t i = 0; i < node->nominal.argument_count; ++i) {
            put(out, i ? "," : "<");
            put_type(view, xr_hir_type_id(node->nominal.arguments[i]), out);
        }
        put(out, node->nominal.argument_count ? ">" : "");
        return;
    }
    put(out, kinds[node->kind]);
    put(out, "[");
    for (uint32_t i = 0; i < xr_xir_type_parameter_slots(node); ++i) {
        put(out, i ? "," : "");
        put_type(view, xr_hir_type_id(node->parameters[i].type), out);
    }
    if (node->kind == XR_XIR_TYPE_FIXED_ARRAY) {
        char digits[16];
        snprintf(digits, sizeof(digits), "%u ", node->parameter_count);
        put(out, digits);
    }
    if (node->kind == XR_XIR_TYPE_CALLABLE) {
        put(out, "->");
        put_type(view, xr_hir_type_id(node->result), out);
        if (node->element != XR_XIR_NEVER) {
            put(out, " throws ");
            put_type(view, xr_hir_type_id(node->element), out);
        }
    } else if (node->kind != XR_XIR_TYPE_TUPLE && node->kind != XR_XIR_TYPE_UNION &&
        node->kind != XR_XIR_TYPE_DATA_UNION) {
        put_type(view, xr_hir_type_id(node->element), out);
        if (node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_ITERATOR) {
            put(out, ",");
            put_type(view, xr_hir_type_id(node->result), out);
        }
    }
    put(out, "]");
}

static bool holds_beside(const XrHirOutline *library, const char *text, const char *expected) {
    Source source;
    char actual[TEXT_LIMIT] = "";
    bool parsed = source_parse(&source, text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false});
    source.library = library;
    if (parsed && source_build(&source, NULL) == XR_COMPILE_RESOURCE_OK) {
        for (uint32_t i = 0; i < source.view->definition_count; ++i) {
            const XrHirDefinition *row = &source.view->definitions[i];
            if (row->kind != XR_HIR_DEF_BINDING || strcmp(xr_hir_tree_text(source.view, row->name, NULL), "r"))
                continue;
            put(actual, *actual ? " " : "");
            put_type(source.view, row->value, actual);
        }
    } else {
        put(actual, "no tree");
    }
    source_close(&source);
    if (!strcmp(actual, expected))
        return true;
    printf("\n    source:   %s\n    expected: %s\n    actual:   %s\n", text, expected, actual);
    return false;
}

static bool holds(const char *text, const char *expected) {
    return holds_beside(NULL, text, expected);
}

TEST(numbers_take_the_type_beside_them) {
    ASSERT(holds("const r = 1 + 2", "i64"));
    ASSERT(holds("const r = 1.5 * 2.0", "f64"));
    ASSERT(holds("const r = 1 < 2", "bool"));
    ASSERT(holds("const r = \"a\" + \"b\"", "string"));
    ASSERT(holds("fn f(a: u8) { const r = a + 1 }", "u8"));
    ASSERT(holds("fn f(a: u8, b: u32) { const r = a + b }", "u32"));
    ASSERT(holds("fn f(a: u8, b: i32) { const r = a + b }", "?"));
    ASSERT(holds("fn f(a: u8, b: i64) { const r = a << b }", "u8"));
    ASSERT(holds("const r: f32 = 2.5", "f32"));
    ASSERT(holds("fn f(c: bool, a: i32) { const r = c ? a : 4 }", "i64"));
}

TEST(collections_say_what_they_hold) {
    ASSERT(holds("const r = [1, 2]", "Array[i64]"));
    ASSERT(holds("fn f(a: Array<u8>) { const r = a[0] }", "u8"));
    ASSERT(holds("fn f(a: Map<string, i32>) { const r = a[\"k\"] }", "i32"));
    ASSERT(holds("const r: Array<i64?> = [1, null]", "Array[Optional[i64]]"));
    ASSERT(holds("const r = [1, null]", "?"));
    ASSERT(holds("const t = (1, \"a\")\nconst r = t[1]", "string"));
    ASSERT(holds("const n = 2\nfn f(a: [u8; n + 1]) { const r = a }", "Fixed[3 u8]"));
    ASSERT(holds("const t = (1, \"a\")\nconst r = (true, ...t)", "Tuple[bool,i64,string]"));
}

/* Only something the program would have to run decides which element it is. */
TEST(a_computed_place_stays_unknown) {
    ASSERT(holds("const t = (1, \"a\")\nconst r = t[comptime (true ? 1 : 0)]", "?"));
}

#define ANIMALS "interface Animal { name() -> string }\n" \
    "class Cat implements Animal { init() { }\n name() -> string { return \"c\" } }\n" \
    "class Dog implements Animal { init() { }\n name() -> string { return \"d\" } }\n"
TEST(objects_share_an_interface_in_an_array) {
    ASSERT(holds(ANIMALS "const r = [Cat(), Dog()]", "Array[Animal]"));
    ASSERT(holds(ANIMALS "const r = [Cat(), Cat()]", "Array[Cat]"));
    ASSERT(holds(ANIMALS "const a = [Cat(), Dog()]\nconst r = a[0].name()", "string"));
}

TEST(a_test_for_null_narrows_a_name) {
    ASSERT(holds("fn f(x: i64?) { const r = x }", "Optional[i64]"));
    ASSERT(holds("fn f(x: i64?) { if (x != null) { const r = x } }", "i64"));
    ASSERT(holds("fn f(x: i64?) { if (x == null) { return }\n const r = x }", "i64"));
    ASSERT(holds("fn f(x: i64?, b: bool) { if (b && x != null) { const r = x } }", "i64"));
    ASSERT(holds("fn f(x: i64?, b: bool) { if (b || x != null) { const r = x } }", "Optional[i64]"));
    ASSERT(holds("fn f(x: i64?) { const r = x ?? 1 }", "i64"));
    ASSERT(holds("fn f(x: i64?) { const r = x! }", "i64"));
    ASSERT(holds("fn f(x: i64 | string) { if (x is string) { const r = x } }", "string"));
}

TEST(a_write_ends_what_a_test_found) {
    ASSERT(holds("fn g(v: ref i64?) { v = null }\n"
        "fn f(a: i64?) { var x = a\n if (x != null) { g(ref x)\n const r = x } }", "Optional[i64]"));
    ASSERT(holds("fn f(a: i64?, b: i64?) { var x = a\n if (x != null) { x = b\n const r = x } }", "Optional[i64]"));
    ASSERT(holds("fn f(a: i64?) { var x = a\n if (x != null) { x = 3\n const r = x } }", "i64"));
}

/* The body may not have run, or another arm did. */
TEST(a_fact_stays_in_the_part_that_found_it) {
    ASSERT(holds("fn f(x: i64?) { for (i in [1]) { if (x == null) { return } }\n const r = x }", "Optional[i64]"));
    ASSERT(holds("fn f(x: i64?, b: bool) { while (b) { if (x == null) { return } }\n const r = x }", "Optional[i64]"));
    ASSERT(holds("fn f(x: i64?, k: i64) { match (k) { 1 => { if (x == null) { return } }, _ => { const r = x } } }",
        "Optional[i64]"));
    ASSERT(holds("fn f(x: i64?, k: i64) { match (k) { 1 => { }, _ => { if (x == null) { return } } }\n const r = x }",
        "Optional[i64]"));
}

TEST(loops_name_what_they_read) {
    ASSERT(holds("for (r in [1.5]) { }", "f64"));
    ASSERT(holds("for (r, v in [1.5]) { }", "i64"));
    ASSERT(holds("for (r, _ in [1.5]) { }", "i64"));
    ASSERT(holds("for (_, r in [1.5]) { }", "f64"));
    ASSERT(holds("for (r in \"ab\") { }", "rune"));
    ASSERT(holds("for (r, _ in \"ab\") { }", "i64"));
    ASSERT(holds("fn f(m: Map<string, i32>) { for (k, r in m) { } }", "i32"));
    ASSERT(holds("fn g() -> Iterator<i32, Never> { yield 1 }\nfor (r in g()) { }", "i32"));
}

TEST(a_call_solves_its_type_parameters) {
    ASSERT(holds("fn id<T>(v: T) -> T { return v }\nconst r = id(\"a\")", "string"));
    ASSERT(holds("fn id<T>(v: T) -> T { return v }\nconst r = id<i32>(4)", "i32"));
    ASSERT(holds("fn map<T, U>(v: T, f: fn(T) -> U) -> Array<U> { return [f(v)] }\n"
        "const r = map(1, fn(n) { return \"${n}\" })", "Array[string]"));
    ASSERT(holds("fn none<T>() -> T? { return null }\nconst r = none()", "?"));
    ASSERT(holds("struct Box<T> { value: T\n get() -> T { return this.value } }\n"
        "const r = Box<u8>{value: 1}.get()", "u8"));
    ASSERT(holds("struct Box<T> { value: T\n static of<K>(v: K) -> K { return v } }\n"
        "const r = Box<u8>.of<string>(\"a\")", "string"));
}

TEST(a_function_value_has_a_type) {
    ASSERT(holds("fn f(a: i64) -> string { return \"\" }\nconst r = f", "fn[i64->string]"));
    ASSERT(holds("const r = fn(a: i64) { return a > 1 }", "fn[i64->bool]"));
    ASSERT(holds("fn f() { const r = fn(n: i64) -> i64 { return n > 0 ? r(n - 1) : n } }", "fn[i64->i64]"));
    ASSERT(holds("struct S<T> { v: T\n static same(a: T) -> T { return a } }\nconst r = S<u8>.same", "fn[u8->u8]"));
}

#define FAULTS "enum A { X, Y { n: i64 } }\nenum B { Z }\n" \
    "fn a() throws(A) -> i64 { throw A.X }\nfn b() throws(B) -> i64 { throw B.Z }\n"
TEST(a_handler_holds_what_can_reach_it) {
    ASSERT(holds(FAULTS "try { a() } catch (r) { }", "A"));
    ASSERT(holds(FAULTS "try { a()\n b() } catch (r) { }", "Error"));
    ASSERT(holds(FAULTS "try { a()\n b() } catch (e: A) { } catch (r) { }", "B"));
    ASSERT(holds(FAULTS "try { a()\n b() } catch (A.X) { } catch (r) { }", "Error"));
    ASSERT(holds(FAULTS "try { a()\n b() } catch (A.X) { } catch (A.Y { n }) { } catch (r) { }", "B"));
    ASSERT(holds(FAULTS "try { a()\n b() } catch (A.X) { } catch (A.Y { n: 1 }) { } catch (r) { }", "?"));
    ASSERT(holds(FAULTS "try { try { a() } catch (e) { b() } } catch (r) { }", "B"));
    ASSERT(holds(FAULTS "fn f(x: i64?) { try { a() } catch (e) { if (x == null) { return } }\n const r = x }",
        "Optional[i64]"));
    ASSERT(holds(FAULTS "try { try! a()\n b() } catch (r) { }", "B"));
    ASSERT(holds(FAULTS "try { const t = go a()\n b() } catch (r) { }", "B"));
    ASSERT(holds(FAULTS "try { const t = go a()\n await t } catch (r) { }", "A"));
    ASSERT(holds(FAULTS "try { scope { go a() } } catch (r) { }", "A"));
    ASSERT(holds(FAULTS "try { const f = fn() throws(A) { a() }\n b() } catch (r) { }", "B"));
}

/* A default runs in each call that leaves the argument out. */
TEST(a_default_throws_where_it_is_used) {
    ASSERT(holds(FAULTS "fn d(x: i64 = a(), y: i64 = b()) {}\ntry { d(y: 2) } catch (r) { }", "A"));
    ASSERT(holds(FAULTS "fn d(x: i64 = a(), y: i64 = b()) {}\ntry { d(...(1, 2))\n b() } catch (r) { }", "B"));
    ASSERT(holds("fn m() { try { d() } catch (r) { } }\n" FAULTS "fn d(v: i64 = a()) -> i64 { return v }", "A"));
    ASSERT(holds("fn m() { try { d(1)\n b() } catch (r) { } }\n" FAULTS "fn d(v: i64 = a()) -> i64 { return v }", "B"));
    ASSERT(holds(FAULTS "class C { v: i64 = a() }\nfn m() { try { C() } catch (r) { } }", "A"));
}

TEST(tasks_and_errors_keep_their_types) {
    ASSERT(holds(FAULTS "const r = go a()", "Task[i64,A]"));
    ASSERT(holds(FAULTS "fn f() throws(A) { const r = await go a() }", "i64"));
    ASSERT(holds(FAULTS "const r = try? a()", "Optional[i64]"));
    ASSERT(holds(FAULTS "const r = try! a()", "i64"));
}

TEST(a_member_belongs_to_the_type_of_its_object) {
    ASSERT(holds("class A { v: i32\n init() { this.v = 1 } }\nclass B extends A { init() { super() } }\n"
        "const r = B().v", "i32"));
    ASSERT(holds("enum E { V { n: u16 } }\nfn f(e: E) { match (e) { E.V { n } => { const r = n } } }", "u16"));
    ASSERT(holds("class A { v: i32\n init() { this.v = 1 } }\nfn f(a: A?) { const r = a?.v }", "Optional[i32]"));
    ASSERT(holds("class A { init() { } }\nconst r = A().missing", "?"));
}

#define LITERAL(text) {text, sizeof(text) - 1}
/* export struct Box<T> { value: T; get() -> T }
 * export fn first<T>(values: Array<T>, otherwise: T? = null) -> T?
 * export fn wrap<T>(value: T) -> Box<T>
 * export interface Named { name() -> string }
 * export const limit: u16 */
TEST(a_module_without_source_has_names_and_types) {
    const XrXirType parameter = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    const XrXirType made = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    const XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_ARRAY, .element = parameter, .result = XR_XIR_UNIT},
        {.kind = XR_XIR_TYPE_NULLABLE, .element = parameter, .result = XR_XIR_UNIT},
        {.kind = XR_XIR_TYPE_NOMINAL, .nominal = {.arguments = &parameter, .argument_count = 1}},
    };
    const XrXirNominalField field = {.name = LITERAL("value"), .type = parameter};
    const XrXirNominalDeclaration box = {.module = LITERAL("lib"), .name = LITERAL("Box"), .exported = 1,
        .parameter_count = 1, .fields = &field, .field_count = 1, .kind = XR_XIR_NOMINAL_STRUCT};
    const XrXirInterfaceDeclaration named = {.module = LITERAL("lib"), .name = LITERAL("Named"), .exported = 1};
    const XrXirNominalTable nominals = {.declarations = &box, .count = 1};
    const XrXirInterfaceTable interfaces = {.declarations = &named, .count = 1};
    const XrXirTypes types = {nodes, 3, &nominals, &interfaces};
    const XrHirOutlineParameter values[] = {{.name = LITERAL("values"), .type = made},
        {.name = LITERAL("otherwise"), .type = (XrXirType)(made + 1), .optional = true}};
    const XrHirOutlineParameter value = {.name = LITERAL("value"), .type = parameter};
    const XrHirOutlineFunction functions[] = {
        {.name = LITERAL("first"), .flags = XR_HIR_DEF_EXPORTED, .type_parameters = 1, .parameters = values,
            .parameter_count = 2, .result = (XrXirType)(made + 1), .error = XR_XIR_NEVER},
        {.name = LITERAL("wrap"), .flags = XR_HIR_DEF_EXPORTED, .type_parameters = 1, .parameters = &value,
            .parameter_count = 1, .result = (XrXirType)(made + 2), .error = XR_XIR_NEVER},
        {.name = LITERAL("get"), .nominal_owner = 1, .receives = true, .result = parameter, .error = XR_XIR_NEVER},
        {.name = LITERAL("name"), .interface_owner = 1, .receives = true, .result = XR_XIR_STRING,
            .error = XR_XIR_NEVER},
        {.name = LITERAL("hidden"), .result = XR_XIR_I64, .error = XR_XIR_NEVER},
    };
    const XrHirOutlineValue limit = {LITERAL("limit"), XR_XIR_U16};
    const XrHirOutline library = {.types = &types, .module = LITERAL("lib"), .functions = functions,
        .function_count = 5, .values = &limit, .value_count = 1};
#define IMPORT "import { Box, Named, first, wrap, limit, hidden } from \"./lib\"\n"
    ASSERT(holds_beside(&library, IMPORT "const r = first([1.5])", "Optional[f64]"));
    ASSERT(holds_beside(&library, IMPORT "const r = first(otherwise: \"a\", values: [])", "Optional[string]"));
    ASSERT(holds_beside(&library, IMPORT "const r = wrap(\"a\")", "Box<string>"));
    ASSERT(holds_beside(&library, IMPORT "const r = wrap(true).get()", "bool"));
    ASSERT(holds_beside(&library, IMPORT "fn f(b: Box<rune>) { const r = b.value }", "rune"));
    ASSERT(holds_beside(&library, IMPORT "const r = Box<i64>{value: 2}", "Box<i64>"));
    ASSERT(holds_beside(&library, IMPORT "fn f<T: Named>(v: T) { const r = v.name() }", "string"));
    ASSERT(holds_beside(&library, IMPORT "const r = limit", "u16"));
    ASSERT(holds_beside(&library, IMPORT "const r = hidden()", "?"));
}

TEST(outer_values_are_private_to_the_reader) {
    Source source;
    ASSERT(source_parse(&source, "const own=true\nconst r=limit\nconst s=n\n",
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, false}));
    const XrHirOutlineValue limit = {LITERAL("limit"), XR_XIR_U16};
    const XrHirOutline library = {.module = LITERAL("lib"), .values = &limit, .value_count = 1};
    const XrHirTreeModule modules[] = {{"lib", NULL, NULL, &library, 0},
        {"other", NULL, NULL, NULL, 0}, {"main", source.program, NULL, NULL, 0}};
    XrHirOuterValue outer[] = {{LITERAL("limit"), 0, XR_XIR_U16, false},
        {LITERAL("own"), 0, XR_XIR_I64, false}, {LITERAL("n"), 0, XR_XIR_F64, true}};
    XrHirTreeInput input = {.resources = source.resources, .modules = modules, .module_count = 3,
        .outer = outer, .outer_count = 3, .reader = 2};
    outer[2].module = 3;
    ASSERT(xr_hir_tree_build(&input, &source.tree) == XR_COMPILE_RESOURCE_BAD_ARGUMENT && !source.tree);
    outer[2].module = 0;
    ASSERT(xr_hir_tree_build(&input, &source.tree) == XR_COMPILE_RESOURCE_OK);
    ASSERT(xr_hir_tree_infer(source.tree, NULL) == XR_COMPILE_RESOURCE_OK);
    const XrHirTreeView *view = xr_hir_tree_view(source.tree);
    const XrHirDefId reader = view->modules[2].definition;
    const XrHirDefId local = xr_hir_tree_find(source.tree, reader, "own", 3);
    const XrHirDefId inherited = xr_hir_tree_find(source.tree, reader, "n", 1);
    const XrHirDefId shared = xr_hir_tree_find(source.tree, reader, "limit", 5);
    const XrHirDefId r = xr_hir_tree_find(source.tree, reader, "r", 1);
    const XrHirDefId s = xr_hir_tree_find(source.tree, reader, "s", 1);
    ASSERT(local && inherited && shared && r && s);
    ASSERT(xr_hir_type_of(view->definitions[local - 1].value) == XR_XIR_BOOL);
    ASSERT(xr_hir_type_of(view->definitions[r - 1].value) == XR_XIR_U16);
    ASSERT(xr_hir_type_of(view->definitions[s - 1].value) == XR_XIR_F64);
    ASSERT(view->definitions[inherited - 1].module == 0);
    ASSERT(view->definitions[inherited - 1].flags & XR_HIR_DEF_MUTABLE);
    ASSERT(!(view->definitions[inherited - 1].flags & XR_HIR_DEF_EXPORTED));
    ASSERT(!(view->definitions[shared - 1].flags & XR_HIR_DEF_EXPORTED));
    ASSERT(!xr_hir_tree_find(source.tree, view->modules[1].definition, "n", 1));
    source_close(&source);
}

int main(void) {
    RUN_TEST_SUITE("Types of the program tree");
    RUN_TEST(numbers_take_the_type_beside_them);
    RUN_TEST(collections_say_what_they_hold);
    RUN_TEST(a_computed_place_stays_unknown);
    RUN_TEST(objects_share_an_interface_in_an_array);
    RUN_TEST(a_test_for_null_narrows_a_name);
    RUN_TEST(a_write_ends_what_a_test_found);
    RUN_TEST(a_fact_stays_in_the_part_that_found_it);
    RUN_TEST(loops_name_what_they_read);
    RUN_TEST(a_call_solves_its_type_parameters);
    RUN_TEST(a_function_value_has_a_type);
    RUN_TEST(a_handler_holds_what_can_reach_it);
    RUN_TEST(a_default_throws_where_it_is_used);
    RUN_TEST(tasks_and_errors_keep_their_types);
    RUN_TEST(a_member_belongs_to_the_type_of_its_object);
    RUN_TEST(a_module_without_source_has_names_and_types);
    RUN_TEST(outer_values_are_private_to_the_reader);
    printf("\n%d of %d passed\n", xr_tests_passed, xr_tests_run);
    return xr_tests_failed || xr_tests_passed != xr_tests_run;
}
