/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * comparison_checked_cases.inc.c - Generic comparisons across a Checked library
 */
#include "xir/xxir_ctfe.h"
#include "xir/xxir_constraint_proof.h"
#include "xir/xxir_source_corpus.h"
#include "../xir_lower_fixture.h"

/* A generated reader can access the type's fields, but its text belongs to
 * the generated module. Only the field and operator targets live in the script. */
static void reader_coordinates(const XrXirSourceSnapshot *snapshot, const char *name,
    const char *field, bool nested) {
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(snapshot);
    const XrXirSourceObserved *known = xr_xir_compile_source_snapshot_observed(snapshot);
    CHECK(view && known);
    uint32_t reader = 0, member = 0, parameters = 0;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *d = &view->declarations[i];
        if (d->kind == XR_XIR_SOURCE_FUNCTION && !strcmp(d->name, name)) {
            CHECK(!reader);
            reader = i + 1;
        }
        if (d->kind == XR_XIR_SOURCE_MEMBER && !strcmp(d->name, field)) {
            CHECK(!member);
            member = i + 1;
        }
    }
    CHECK(reader && member);
    const uint32_t module = view->declarations[reader - 1].range.module, script = view->declarations[member - 1].range.module;
    CHECK(module < view->module_count && !view->modules[module].path);
    CHECK(script < view->module_count && view->modules[script].path && module != script);
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *d = &view->declarations[i];
        if (d->kind != XR_XIR_SOURCE_PARAMETER || d->parent != reader) continue;
        CHECK(d->range.module == module);
        ++parameters;
    }

    uint32_t operands = 0, fields = 0, readers = 0, operators = 0;
    for (uint32_t i = 0; i < known->name_count; ++i) {
        const XrXirObservedName *use = &known->names[i];
        const XrXirSourceDeclaration *target = &view->declarations[use->target - 1];
        if (use->target == member) {
            if (use->at.module != module) continue;
            ++fields;
        } else if (target->kind == XR_XIR_SOURCE_PARAMETER && target->parent == reader) {
            ++operands;
        } else {
            continue;
        }
        CHECK(use->at.module == module);
        bool valued = false;
        for (uint32_t j = 0; j < known->value_count; ++j) {
            const XrXirSourceRange range = known->values[j].range;
            valued |= range.module == module && range.line == use->at.line && range.column <= use->at.column;
        }
        CHECK(valued);
    }
    CHECK(parameters == 2 && operands == 2 && fields == 2);
    for (uint32_t i = 0; i < known->call_count; ++i) {
        const XrXirObservedCall *call = &known->calls[i];
        if (call->target == reader) ++readers;
        else if (call->at.module == module && call->target && !strcmp(view->declarations[call->target - 1].name, "==")) {
            CHECK(view->declarations[call->target - 1].range.module == script);
            ++operators;
        } else continue;
        CHECK(call->at.module == module && call->argument_count == 2);
    }
    fprintf(stderr, "%s: readers %u operators %u\n", name, readers, operators);
    CHECK(readers == 1 && operators == (nested ? 1u : 0u));
}

static XrXirSourceResult checked_readers(const XrXirCompileContext *compile, const char *text) {
    const char path[] = HASHABLE_LIBRARY_ROOT "/reader.xr";
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, HASHABLE_LIBRARY_ROOT};
    XrModuleOverlayInput input = {authority, "reader.xr", path, text, strlen(text)};
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(compile->resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest entry = {session, path, &authority, compile, HASHABLE_STDLIB_ROOT, NULL,
        XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceCorpusRequest request = {.entry = &entry, .overlays = &input, .overlay_count = 1, .observe = true};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_corpus(&request, &result, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "reader.xr %d:%d %s\n", diagnostic.line, diagnostic.column, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    xr_compile_session_free(session);
    return result;
}

static void comparison_reader_ranges(const XrXirCompileContext *compile, bool nested) {
    const char *type = nested ? "Part" : "i64";
    char text[512];
    int length = snprintf(text, sizeof(text),
        "struct Part { n:i64\noperator ==(x:Part,y:Part)->bool{return x.n==y.n} }\n"
        "@derive(Eq)\nstruct Key implements Hashable { token:%s\nhash()->i64{return 0} }\n"
        "@derive(Eq)\nclass Hidden { private secret:%s\ninit(n:%s){this.secret=n} }\n"
        "fn same(k:Key,l:Key,m:Hidden,n:Hidden)->bool{return k==l && m==n}\n", type, type, type);
    CHECK(length > 0 && (size_t)length < sizeof(text));
    XrXirSourceResult result = checked_readers(compile, text);
    memset(text, 0xa5, sizeof(text));
    reader_coordinates(result.snapshot, "equalFields", "token", nested);
    reader_coordinates(result.snapshot, "compareFields", "secret", nested);
    xr_xir_compile_source_result_free(&result);
}

/* Comparing tuple literals must not turn the built-in array walk into a
 * generic call that allocates a frame or copies the members. */
static void tuple_array_equality(const XrXirCompileContext *compile) {
    const char text[] =
        "fn same(a:Array<string>,b:Array<string>,x:Array<Array<i64>>,y:Array<Array<i64>>)->bool {\n"
        "    return (a,x)==(b,y)\n"
        "}\n"
        "const ok=same([\"a\"],[\"a\"],[[1]],[[1]])\n";
    XrXirSourceResult result = {0};
    CHECK(source(compile, "tuple-arrays.xr", text, XR_XIR_PROGRAM, NULL, NULL, &result) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    uint32_t matches = 0;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunction *fn = &module->functions[i];
        if (fn->parameter_count != 4 || !xr_xir_type_is_array(module->types, fn->parameters[0]) ||
            !xr_xir_type_is_array(module->types, fn->parameters[2])) continue;
        uint32_t equal = 0;
        for (uint32_t j = 0; j < fn->instruction_count; ++j) {
            const XrXirInstruction *op = &fn->instructions[j];
            CHECK(op->op != XR_XIR_CALL);
            if (op->op == XR_XIR_EQUAL) ++equal;
        }
        CHECK(equal == 2);
        ++matches;
    }
    CHECK(matches == 1);
    xr_xir_compile_source_result_free(&result);
}

/* The first argument of Key must implement Valued with the *second*
 * argument. Check the selected row after the source and packet are gone. */
static void selected_comparison_failures(const XrXirCompileContext *compile) {
    const char text[] =
        "interface Valued<T> {get()->T}\n"
        "struct Score implements Valued<i64> { n:i64\nget()->i64 {return this.n} }\n"
        "struct Key<T,V> {id:i64\n data:T\n"
        "operator <(a:Key<T,V>,b:Key<T,V>)->bool where T:Sendable {return a.id<b.id}\n"
        "operator ==(a:Key<T,V>,b:Key<T,V>)->bool where T:Valued<V> {return a.id==b.id}\n}\n"
        "fn ordered<T:Comparable>(a:T,b:T)->bool{return a<b || a==b}\n"
        "fn same<T:Equal>(a:T,b:T)->bool{return a==b}\n"
        "fn use(a:Key<Score,i64>,b:Key<Score,string>)->bool{return ordered(a,a) && same(a,a)}\n"
        "const s=Score{n:0}\n"
        "const ok=use(Key<Score,i64>{id:1,data:s},Key<Score,string>{id:2,data:s})\n";
    XrXirSourceResult result = {0};
    CHECK(source(compile, "selected.xr", text, XR_XIR_PROGRAM, NULL, NULL, &result) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirArtifact *decoded = NULL;
    CHECK(xr_xir_compile_checked_read(compile, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    const XrXirModule *module = xr_xir_compile_artifact_module(decoded);
    const XrXirProofContext proof = {module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    uint32_t pairs = 0;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunction *fn = &module->functions[i];
        if (fn->parameter_count != 2 || fn->parameters[0] == fn->parameters[1]) continue;
        const XrXirTypeNode *left = xr_xir_type_node(module->types, fn->parameters[0]);
        const XrXirTypeNode *right = xr_xir_type_node(module->types, fn->parameters[1]);
        if (!left || !right || left->kind != XR_XIR_TYPE_NOMINAL || right->kind != XR_XIR_TYPE_NOMINAL ||
            left->nominal.declaration != right->nominal.declaration || left->nominal.argument_count != 2 ||
            right->nominal.argument_count != 2) continue;
        CHECK(left->nominal.arguments[1] == XR_XIR_I64 && right->nominal.arguments[1] == XR_XIR_STRING);
        uint32_t seen = 0;
        for (uint32_t j = 0; j < fn->instruction_count; ++j) {
            const XrXirInstruction *op = &fn->instructions[j];
            if (op->op != XR_XIR_CALL) continue;
            const uint32_t target = (uint32_t)op->immediate;
            CHECK(target < module->function_count && module->generics[target].parameter_count == 1);
            const uint32_t marker = module->generics[target].constraints[0].markers;
            seen |= marker;
            XrXirConstraintUse use = {module, {XR_XIR_CONTEXT_FUNCTION, target, 0}, 0, &fn->parameters[1], 1};
            const size_t live = source_fixture_compile_live, bytes = source_fixture_compile_bytes;
            CHECK(xr_xir_compile_constraints_prove(compile, &proof, &use) == XR_XIR_BAD_TYPE);
            use.arguments = &fn->parameters[0];
            source_fixture_compile_attempts = 0;
            CHECK(xr_xir_compile_constraints_prove(compile, &proof, &use) == XR_XIR_OK);
            const size_t sites = source_fixture_compile_attempts;
            CHECK(sites && source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
            for (size_t at = 0; at < sites; ++at) {
                source_fixture_compile_attempts = 0;
                source_fixture_compile_fail_at = at;
                source_fixture_compile_injected = false;
                CHECK(xr_xir_compile_constraints_prove(compile, &proof, &use) == XR_XIR_OUT_OF_MEMORY);
                CHECK(source_fixture_compile_injected);
                CHECK(source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
            }
            source_fixture_compile_fail_at = SIZE_MAX;
            CHECK(xr_xir_compile_constraints_prove(compile, &proof, &use) == XR_XIR_OK);
            CHECK(source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
            printf("Selected comparison marker=%u allocation failures=%zu\n", marker, sites);
        }
        CHECK(seen == (XR_XIR_CONSTRAINT_EQUAL | XR_XIR_CONSTRAINT_COMPARABLE));
        ++pairs;
    }
    CHECK(pairs == 1);
    xr_xir_compile_artifact_free(decoded);
}

/* The map loop calls one comparator of its value type. It may forward to a
 * shared function. Neither source spelling nor a generated name identifies it. */
static void checked_lookup(const XrXirArtifact *closed) {
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    uint32_t comparisons = 0;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunction *caller = &module->functions[i];
        if (caller->parameter_count != 2 || caller->parameters[1] != XR_XIR_F64) continue;
        const XrXirTypeNode *xs = xr_xir_type_node(module->types, caller->parameters[0]);
        if (!xs || xs->kind != XR_XIR_TYPE_MAP) continue;
        for (uint32_t j = 0; j < caller->instruction_count; ++j) {
            const XrXirInstruction *op = &caller->instructions[j];
            if (op->op != XR_XIR_CALL) continue;
            const XrXirFunction *callee = &module->functions[op->immediate];
            comparisons += callee->parameter_count == 2 && callee->parameters[0] == XR_XIR_F64 &&
                callee->parameters[1] == XR_XIR_F64 && callee->result == XR_XIR_BOOL;
        }
    }
    CHECK(comparisons == 1);
}

static void comparison_library(const XrXirCompileContext *compile) {
    const char text[] =
        "export fn found<T:Equal>(xs:Map<i64,T>,x:T)->bool{return xs.containsValue(x)}\n"
        "export fn same<T:Equal>(a:T,b:T)->bool{return a==b}\n";
    XrXirSourceResult result = {0};
    CHECK(source(compile, "library.xr", text, XR_XIR_LIBRARY, NULL, NULL, &result) == XR_XIR_OK);
    XrXirLibraryModuleInput bindings[] = {
        {{XR_MODULE_IDENTITY_SCRIPT, NULL, HASHABLE_LIBRARY_ROOT}, "library.xr"},
        {{XR_MODULE_IDENTITY_STDLIB, "prelude", HASHABLE_STDLIB_ROOT}, "prelude/map_search.xr"},
        {{XR_MODULE_IDENTITY_STDLIB, "prelude", HASHABLE_STDLIB_ROOT}, "prelude/equality.xr"}};
    const uint32_t count = xr_xir_compile_artifact_module(result.checked)->declarations->module_count;
    CHECK(count <= sizeof(bindings) / sizeof(*bindings));
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirLibraryInput input = {.packet = packet.bytes, .length = packet.length, .modules = bindings, .module_count = count};
    xr_sha256(packet.bytes, packet.length, input.sha256);
    XrXirLibraryCatalog *catalog = NULL;
    CHECK(xr_xir_compile_library_catalog_new_v2(compile, &input, 1, &catalog) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    const char lookup[] = "import {found} from \"./library\"\nconst nan=0.0/0.0\nconst hit=found({1:nan},nan)\n";
    const char nominal[] = "import {same,found} from \"./library\"\n@derive(Eq)\nstruct Score{n:i64}\n"
        "const a=Score{n:1}\nconst hit=same(a,a) && found({1:a},a)\n";
    for (uint32_t i = 0; i < 2; ++i) {
        CHECK(source(compile, "consumer.xr", i ? nominal : lookup, XR_XIR_PROGRAM, catalog, NULL, &result) == XR_XIR_OK);
        XrXirArtifact *closed = NULL;
        CHECK(xr_xir_compile_specialize(result.checked, &closed, NULL, NULL) == XR_XIR_OK);
        CHECK(xir_artifact_verify(closed, NULL, NULL) == XR_XIR_OK);
        if (!i) checked_lookup(closed);
        xr_xir_compile_artifact_free(closed);
        xr_xir_compile_source_result_free(&result);
    }
    xr_xir_compile_library_catalog_free(catalog);
}

/* Constructing an instance must not give it a witness when its field can
 * only be compared. A second instance in the same module does qualify. */
static void conditional_hashable_instance(const XrXirCompileContext *compile) {
    const char text[] =
        "@derive(Eq)\nstruct Label { n:i64 }\n"
        "@derive(Eq,Hash)\nstruct Box<T> { item:T }\n"
        "const a=Box<Label>{item:Label{n:42}}\n"
        "const b=Box<i64>{item:42}\n"
        "const result=a==a && b.hash()==b.hash()\n";
    XrXirSourceResult result = checked_readers(compile, text);
    const XrXirModule *source_module = xr_xir_compile_artifact_module(result.checked);
    CHECK(source_module->declarations->hashable_witness_count == 1);
    XrXirArtifact *closed = NULL;
    CHECK(xr_xir_compile_specialize(result.checked, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    CHECK(module->declarations->hashable_witness_count == 1);
    const XrXirHashableWitness *row = module->declarations->hashable_witnesses;
    const XrXirTypeNode *box = xr_xir_type_node(module->types, row->nominal_type);
    CHECK(box && box->nominal.argument_count == 1 && box->nominal.arguments[0] == XR_XIR_I64);
    CHECK(xir_hashable_witnesses_verify(compile, module, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
}
