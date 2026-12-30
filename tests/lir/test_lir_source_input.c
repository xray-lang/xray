/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_source_input.c - Real Checked inputs and specialization source mapping
 */
#include "base/xfileio.h"
#include "base/xmalloc.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_source.h"
#include "base/xsha256.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_class_cycles.h"
#include "types/xty_description.h"
#include "types/xty_pool.h"
#include "xir/xxir_type_arena_internal.h"
#include "xir/xxir_storage.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_module_interface.h"
#include "xir/xxir_comptime_pending_internal.h"
#include "xir/xxir_source_comptime_instances_internal.h"
#include "xir/xxir_source_builtin.h"
#include "xir/xxir_source_query_internal.h"
#include "shared/xr_core_intrinsic.h"
#include "../unit/xir/xir_comptime_construction_fixture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#define XIR_OK(call) CHECK((call) == XR_XIR_OK)

static XrXirSourceResult compile_text(const char *text) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {0};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    context.limits = xr_xir_compile_default_limits();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "lir-source-input", NULL};
    XrXirSourceRequest request = {.session = session,
                                  .authority = &authority,
                                  .context = &context,
                                  .linkage_kind = XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirSourceText input = {NULL, text, strlen(text)};
    XrXirStatus status =
        xr_xir_compile_source_check_text(&request, &input, &result, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "source %u:%d:%d: %s\n", (unsigned) status, diagnostic.line,
                diagnostic.column, diagnostic.message);
    CHECK(status == XR_XIR_OK && result.checked && result.snapshot);
    CHECK(xr_xir_target_is_host(xr_xir_compile_artifact_target(result.checked)));
    const XrXirTarget host = request.target;
    bool match = false;
    CHECK(xr_target_fact_matches(&host, (XrTargetFact){XR_TARGET_QUERY_OPERATING_SYSTEM,
        (uint16_t)host.os}, &match) && match);
    const uint16_t foreign_os = host.os == XR_TARGET_QUERY_VALUE_OS_WINDOWS ?
        XR_TARGET_QUERY_VALUE_OS_LINUX : XR_TARGET_QUERY_VALUE_OS_WINDOWS;
    CHECK(xr_target_fact_matches(&host, (XrTargetFact){XR_TARGET_QUERY_OPERATING_SYSTEM,
        foreign_os}, &match) && !match);
    match = true;
    CHECK(!xr_target_fact_matches(&host, (XrTargetFact){UINT16_MAX, foreign_os}, &match) && match);
    CHECK(result.checked->checked_effects);
#if !XR_XIR_PARANOID
    CHECK(!result.checked->source_facts&&!result.checked->checked_packet.bytes);
#endif
    XrXirDiagnostic verified={0};
    XrXirStatus verification=xr_xir_compile_artifact_verify(result.checked,&verified);
    if(verification!=XR_XIR_OK)
        fprintf(stderr,"source verification status=%u function=%u block=%u instruction=%u\n%s\n",
            (unsigned)verification,verified.function,verified.block,verified.instruction,text);
    XIR_OK(verification);
    xr_compile_session_free(session);
    xr_compile_resources_release(context.resources);
    return result;
}

static void source_target_admission(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {0};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    context.limits = xr_xir_compile_default_limits();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "lir-source-target", NULL};
    const XrXirSourceText invalid = {NULL, ":", 1};
    const XrXirTarget host = xr_xir_target_host();
    const uint32_t foreign_os = host.os == XR_TARGET_QUERY_VALUE_OS_WINDOWS ?
        XR_TARGET_QUERY_VALUE_OS_LINUX : XR_TARGET_QUERY_VALUE_OS_WINDOWS;
    const uint32_t foreign_machine = host.architecture == XR_TARGET_QUERY_VALUE_ARCH_X86_64 ?
        XR_TARGET_QUERY_VALUE_ARCH_AARCH64 : XR_TARGET_QUERY_VALUE_ARCH_X86_64;
    const XrXirTarget invalid_targets[] = {{0},
        {foreign_os, host.architecture, host.abi_version},
        {host.os, foreign_machine, host.abi_version},
        {host.os, host.architecture, host.abi_version + 1}};
    XrXirSourceRequest request = {.session = session, .authority = &authority,
        .context = &context, .linkage_kind = XR_XIR_PROGRAM,
    .target = XR_XIR_HOST_TARGET};
    for (size_t i = 0; i < sizeof(invalid_targets) / sizeof(invalid_targets[0]); ++i) {
        request.target = invalid_targets[i];
        XrXirSourceResult result = {0};
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xr_xir_compile_source_check_text(&request, &invalid, &result,
            &diagnostic, NULL) == XR_XIR_UNSUPPORTED);
        CHECK(!result.checked && !result.snapshot &&
            !strcmp(diagnostic.message, "unsupported source compilation target"));
    }
    xr_compile_session_free(session);
    xr_compile_resources_release(context.resources);
}

static unsigned count_op(const XrXirFunction *function, XrXirOp op) {
    unsigned count = 0;
    for (uint32_t i = 0; i < function->instruction_count; ++i)
        if (function->instructions[i].op == op)
            ++count;
    return count;
}

static void scalar_input_facts(void) {
    const char *text = "fn fib(n:i64)->i64 {\nif(n<2){return n}\nreturn fib(n-1)+fib(n-2)\n}\n"
                       "fn sum(n:i64)->i64 {\nvar i=0\nvar "
                       "total=0\nwhile(i<n){total=total+i;i=i+1}\nreturn total\n}\n"
                       "print(fib(10))\nprint(sum(20))\n";
    XrXirSourceResult result = compile_text(text);
    XrXirArtifact *closed = NULL;
    XrXirDiagnostic diagnostic = {0};
    XIR_OK(xr_xir_compile_specialize(result.checked, &closed, &diagnostic, NULL));
    CHECK(xr_xir_target_is_host(xr_xir_compile_artifact_target(closed)));
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    const XrXirDeclarations *declarations = module->declarations;
    CHECK(declarations && declarations->root_module < declarations->module_count);
    uint32_t init = declarations->modules[declarations->root_module].initializer;
    CHECK(init < module->function_count && declarations->entry_function < module->function_count &&
          init != declarations->entry_function);
    CHECK(count_op(&module->functions[init], XR_XIR_PRINT) == 2);
    CHECK(count_op(&module->functions[declarations->entry_function], XR_XIR_PRINT) == 0);
    bool sum = false;
    unsigned bindings = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        if (function->name_length != 3 || memcmp(function->name, "sum", 3))
            continue;
        CHECK(!sum);
        sum = true;
        bindings = count_op(function, XR_XIR_LOCAL_NEW);
        CHECK(bindings == 2 && count_op(function, XR_XIR_PLACE_READ) >= 3 &&
              count_op(function, XR_XIR_PLACE_WRITE) == 2);
    }
    CHECK(sum);
    printf("scalar Checked input: %u modules, %u functions, %u local bindings, initializer %u, entry "
           "%u\n",
           declarations->module_count, module->function_count, bindings, init,
           declarations->entry_function);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&result);
}

static void specialization_origins(void) {
    XrXirSourceResult result =
        compile_text("fn identity<T>(value:move T)->T{return value}\n"
                     "fn scalar()->i64{return identity(42)}\nprint(scalar())\n");
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(result.snapshot);
    CHECK(debug && debug->function_count && debug->functions);
    XrXirArtifact *closed = NULL;
    XIR_OK(xr_xir_compile_specialize(result.checked, &closed, NULL, NULL));
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    uint32_t *origins = xr_malloc((size_t) module->function_count * sizeof(*origins));
    CHECK(origins != NULL);
    bool reordered = false;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        XIR_OK(xr_xir_compile_specialization_origin(closed, f, &origins[f]));
        CHECK(origins[f] < debug->function_count);
        const XrXirSourceDebugFunction *source = &debug->functions[origins[f]];
        CHECK(source->parameter_count == module->functions[f].parameter_count &&
              source->instruction_count == module->functions[f].instruction_count);
        if (origins[f] != f)
            reordered = true;
    }
    CHECK(reordered);
    uint32_t untouched = UINT32_MAX;
    CHECK(xr_xir_compile_specialization_origin(NULL, 0, &untouched) == XR_XIR_BAD_STRUCTURE &&
          untouched == UINT32_MAX);
    CHECK(xr_xir_compile_specialization_origin(closed, 0, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xr_xir_compile_specialization_origin(closed, module->function_count, &untouched) ==
              XR_XIR_BAD_VALUE &&
          untouched == UINT32_MAX);
    xr_xir_compile_artifact_free(result.checked);
    result.checked = NULL;
    xr_xir_compile_source_snapshot_free(result.snapshot);
    result.snapshot = NULL;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        uint32_t origin = UINT32_MAX;
        XIR_OK(xr_xir_compile_specialization_origin(closed, f, &origin));
        CHECK(origin == origins[f]);
    }
    xr_free(origins);
    xr_xir_compile_artifact_free(closed);
    puts("specialized function origins survive producer and source snapshot destruction");
}

static void rejected_origin_stage(const XrXirArtifact *artifact) {
    uint32_t untouched = UINT32_MAX;
    CHECK(xr_xir_compile_specialization_origin(artifact, 0, &untouched) == XR_XIR_BAD_STAGE &&
          untouched == UINT32_MAX);
    CHECK(xr_xir_compile_specialization_origin(artifact, UINT32_MAX, &untouched) ==
              XR_XIR_BAD_STAGE &&
          untouched == UINT32_MAX);
}

static void lowered_origin_rejected(void) {
    XrXirSourceResult result = compile_text("fn scalar()->i64{return 42}\nprint(scalar())\n");
    XrXirArtifact *closed = NULL, *lowered = NULL;
    XrXirTarget target = XR_XIR_HOST_TARGET;
    XIR_OK(xr_xir_compile_specialize(result.checked, &closed, NULL, NULL));
    XIR_OK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL));
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&result);
    XIR_OK(xr_xir_compile_artifact_verify(lowered, NULL));
    CHECK(xr_xir_compile_artifact_module(lowered)->stage == XR_XIR_LOWERED);
    rejected_origin_stage(lowered);
    xr_xir_compile_artifact_free(lowered);
    puts("source origins reject a genuine Lowered artifact without changing output");
}

static void evaluation_origin_rejected(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {0};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    context.limits = xr_xir_compile_default_limits();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "lir-evaluation-input", NULL};
    XrXirSourceRequest source_request = {.session = session,
                                         .authority = &authority,
                                         .context = &context,
                                         .linkage_kind = XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
    const char *text = "fn make<T:Copyable>()->i64{return comptime {const v:Array<T>=[];len(v)+42}}\n"
                       "export fn run()->i64{return make<i8>()+make<string>()-42}\n";
    XrXirSourceText input = {NULL, text, strlen(text)};
    XirSourceComptimeRequest request = {
        &source_request,
        &input,
        NULL,
        0,
        XR_XIR_HOST_TARGET,
        {XR_XIR_CTFE_MAX_STEPS, XR_XIR_CTFE_MAX_FRAME_BYTES, XR_XIR_CTFE_MAX_OUTPUT_BYTES},
        XR_XIR_CTFE_MAX_CALL_DEPTH};
    XirSourceComptimeInstances instances = {0};
    XIR_OK(xr_xir_compile_source_comptime_instances(&request, &instances, NULL));
    CHECK(instances.count == 2);
    xr_compile_session_free(session);
    xr_compile_resources_release(context.resources);
    XirCtfeInstanceView views[2] = {0};
    XirSourceComptimeBinding bindings[2] = {0};
    CHECK(xr_xir_compile_source_comptime_instances_view(&instances, views, bindings, 2) ==
          XR_XIR_CTFE_OK);
    CHECK(views[0].definition == views[1].definition && views[0].checked == views[1].checked);
    CHECK(views[0].result_types == views[1].result_types);
    CHECK(views[0].result_target == views[1].result_target);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(views[i].result_target && xr_xir_target_equal(views[i].result_target, &request.target));
#if !XR_XIR_PARANOID
        CHECK(!views[i].checked->checked_packet.bytes && !views[i].checked->checked_packet.length);
        CHECK(!views[i].definition->checked_packet.bytes && !views[i].definition->checked_packet.length);
        CHECK(!views[i].checked->source_facts && !views[i].definition->source_facts);
#endif
        CHECK(views[i].value->type == XR_XIR_I64 && views[i].value->payload == 42);
    }

    const XrXirArtifact *closed = views[0].checked;
    XrXirArtifact *lowered = NULL;
    XIR_OK(xr_xir_compile_lower(closed, views[0].result_target, NULL, &lowered, NULL));
    CHECK(lowered->program_final);
    XIR_OK(xr_xir_compile_artifact_verify(lowered, NULL));
    xr_xir_compile_artifact_free(lowered);

    XirCtfeInstanceRequest single = {closed, views[1].instance_function, request.target,
        request.limits, request.call_depth};
    XirCtfeInstanceResult *single_owner = NULL;
    CHECK(xr_xir_compile_ctfe_instance(&single, NULL, &single_owner) == XR_XIR_CTFE_OK);
    XirCtfeInstanceView one = {0};
    CHECK(xr_xir_compile_ctfe_instance_view(single_owner, &one) == XR_XIR_CTFE_OK);
    CHECK(one.instance_function == single.function && one.definition_function == views[1].definition_function);
    CHECK(one.result_target && xr_xir_target_equal(one.result_target, &request.target));
    CHECK(one.value->type == XR_XIR_I64 && one.value->payload == 42);
    xr_xir_compile_ctfe_instance_free(single_owner);

    uint32_t roots[] = {views[1].instance_function, views[0].instance_function};
    XirCtfeInstanceBatchRequest batch = {closed, roots, 2, request.target, request.limits, request.call_depth};
    XirCtfeInstanceBatch *batch_owner = NULL;
    uint32_t failed = UINT32_MAX;
    CHECK(xr_xir_compile_ctfe_instance_batch_at(&batch, NULL, &batch_owner, &failed) == XR_XIR_CTFE_OK);
    CHECK(failed == UINT32_MAX && roots[0] != roots[1]);
    XirCtfeInstanceView reversed[2] = {0};
    reversed[1].result_target = &request.target;
    CHECK(xr_xir_compile_ctfe_instance_batch_views(batch_owner, reversed, 2, NULL) == XR_XIR_CTFE_BAD_ARGUMENT);
    CHECK(!reversed[0].checked && !reversed[0].result_target && reversed[1].result_target == &request.target);
    reversed[1].result_target = NULL;
    CHECK(xr_xir_compile_ctfe_instance_batch_views(batch_owner, reversed, 2, NULL) == XR_XIR_CTFE_OK);
    CHECK(reversed[0].instance_function == roots[0] && reversed[1].instance_function == roots[1]);
    xr_xir_compile_ctfe_instance_batch_free(batch_owner);

    XirCtfeFrameScope scope = {.roots = roots, .count = 1};
    XrXirArtifact *scoped = NULL;
    CHECK(xir_ctfe_lower_borrow(closed, &request.target, &scope, NULL, &scoped, NULL) != XR_XIR_OK);
    CHECK(!scoped && !scope.reachable);
    void *root_storage = NULL;
    CHECK(xr_compile_resources_alloc(closed->context.resources, sizeof(uint32_t), &root_storage) ==
          XR_COMPILE_RESOURCE_OK);
    uint32_t *owned_root = root_storage;
    *owned_root = roots[0];
    scope.roots = owned_root;
    XIR_OK(xir_ctfe_lower_borrow(closed, &request.target, &scope, NULL, &scoped, NULL));
    XIR_OK(xir_artifact_verify_ctfe(scoped, &scope, NULL));
    CHECK(xr_xir_compile_artifact_verify(scoped, NULL) != XR_XIR_OK);
    scope.reachable[roots[0]] = 0;
    CHECK(xir_artifact_verify_ctfe(scoped, &scope, NULL) != XR_XIR_OK);
#if !XR_XIR_PARANOID
    CHECK(!scoped->checked_packet.bytes && !scoped->checked_packet.length && !scoped->source_facts);
#endif
    xr_xir_compile_artifact_free(scoped);
    xr_compile_resources_free(scope.reachable);
    xr_compile_resources_free(owned_root);

    roots[1] = closed->module.function_count;
    batch_owner = NULL;
    CHECK(xr_xir_compile_ctfe_instance_batch_at(&batch, NULL, &batch_owner, &failed) ==
          XR_XIR_CTFE_BAD_ARTIFACT);
    CHECK(failed == 1 && !batch_owner);

    XrXirCallableParameter members[] = {{XR_XIR_STRING, 0, 0}, {XR_XIR_I32, 0, 0}};
    XrXirTypeNode data_union = {.kind = XR_XIR_TYPE_DATA_UNION, .parameters = members, .parameter_count = 2};
    XrXirTypes types = {.nodes = &data_union, .count = 1};
    XrXirType union_type = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirStorageLayout destination = {.value = {24, 8}};
    XrXirStorageLayout before;
    memcpy(&before, &destination, sizeof(before));
    CHECK(xr_xir_compile_storage_layouts(&closed->context, &types, &request.target, &destination, 2) ==
          XR_XIR_BAD_LAYOUT);
    CHECK(memcmp(&destination, &before, sizeof(before)) == 0);

    /* A union is stored as an enum with one variant for each member: a tag
     * byte, and after it the largest member at the largest alignment. */
    XrXirTypeArena *arena = NULL;
    CHECK(xr_xir_compile_type_arena_new(&closed->context, &types, &arena) == XR_XIR_VALUE_OK);
    const XrXirTypes *retained = xr_xir_compile_type_arena_types(arena);
    CHECK(retained->count == 1 && retained->nodes[0].kind == XR_XIR_TYPE_DATA_UNION);
    XrXirLayout layout = {0};
    const XrXirStorageLayout *stored = xr_xir_compile_type_arena_storage(arena, union_type);
    CHECK(stored && stored->tag_bytes == 1 && stored->owned_depth == 1);
    CHECK(xr_xir_compile_type_arena_layout(arena, union_type, &layout) && layout.size == 16 && layout.alignment == 8);
    CHECK(xr_xir_compile_layout(&closed->context, &types, union_type, &request.target, XR_XIR_LAYOUT_FRAME,
              &layout) == XR_XIR_BAD_LAYOUT);
    CHECK(xr_xir_compile_type_arena_layout(arena, XR_XIR_I32, &layout) && layout.size == 4);
    xr_xir_compile_type_arena_drop(arena);

    const XrXirArtifact *checked = views[0].definition;
    XrXirComptimeSite site = {bindings[0].source_function, bindings[0].source_instruction,
                              bindings[0].helper};
    CHECK(bindings[1].source_function == site.caller &&
          bindings[1].source_instruction == site.instruction && bindings[1].helper == site.helper);
    XrXirComptimeTable table = {&site, 1, NULL, 0};
    /* Recheck complete Source with a missing key so the ordinary compiler
     * producer, rather than a forged purpose bit, creates evaluation input. */
    XrXirConstruction *construction = NULL;
    XIR_OK(xir_fixture_comptime_construction(&checked->context, checked, &table, &construction));
    XrXirModule built = checked->module;
    built.stage = XR_XIR_BUILT;
    XrXirArtifact *source = NULL, *evaluation = NULL;
    XIR_OK(xr_xir_compile_check_v2(&checked->context, &built, construction, &source, NULL));
    xr_xir_compile_construction_free(construction);
    XirComptimePending *pending = NULL;
    XIR_OK(xr_xir_compile_comptime_pending(source, &pending, NULL, NULL));
    CHECK(pending != NULL);
    xr_xir_compile_artifact_free(source);
    xr_xir_compile_source_comptime_instances_free(&instances);
    XIR_OK(xr_xir_compile_comptime_pending_specialize(pending, &evaluation, NULL, NULL));
    xr_xir_compile_comptime_pending_free(pending);
    XIR_OK(xr_xir_compile_artifact_verify(evaluation, NULL));
    CHECK(evaluation->module.stage == XR_XIR_CHECKED && evaluation->evaluation_only == 1 &&
          evaluation->module.provenance->kind == XR_XIR_EVIDENCE_EVALUATION);
    rejected_origin_stage(evaluation);
    XrXirCheckedPacket packet = {0};
    XIR_OK(xir_evaluation_write(evaluation, &packet, NULL, NULL));
    XrXirArtifact *decoded = NULL;
    XIR_OK(xir_evaluation_read(&evaluation->context, packet.bytes, packet.length, &decoded, NULL, NULL));
    CHECK(xr_xir_target_is_host(xr_xir_compile_artifact_target(decoded)));
    CHECK(xr_xir_target_is_host(xr_xir_compile_artifact_target(decoded->module.provenance->source)));
    xr_xir_compile_artifact_free(decoded);
    decoded = NULL;
    memset(packet.bytes + 20, 0, 4);
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    xr_sha256_update(&hash, packet.bytes, 32);
    xr_sha256_update(&hash, packet.bytes + 64, packet.length - 64);
    xr_sha256_final(&hash, packet.bytes + 32);
    CHECK(xir_evaluation_read(&evaluation->context, packet.bytes, packet.length, &decoded,
        NULL, NULL) == XR_XIR_BAD_LAYOUT && !decoded);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(evaluation);
    puts("source origins reject genuine compiler-only evaluation input without changing output");
}

static void literal_output_source_facts(void) {
    XrXirSourceResult source = compile_text("print(\"A\\0\\u{e9}\")\nvar i=0\nwhile(i<3){print(i);i=i+1}\nprint(\"\")\n");
    XrXirArtifact *closed = NULL;
    XIR_OK(xr_xir_compile_specialize(source.checked, &closed, NULL, NULL));
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    const XrXirDeclarations *d = module->declarations;
    CHECK(!d->slot_count);
    const unsigned char expected[] = {'A', 0, 0xc3, 0xa9};
    bool bytes = false, empty = false;
    for (uint32_t i = 0; i < d->literal_count; ++i) {
        bytes |= d->literals[i].length == sizeof(expected) &&
            !memcmp(d->literals[i].bytes, expected, sizeof(expected));
        empty |= d->literals[i].length == 0;
    }
    CHECK(bytes && empty);
    xr_xir_compile_source_result_free(&source);
    CHECK(xr_xir_compile_artifact_verify(closed, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
}

/* Even a fresh digest cannot authorize an old schema or a swapped opcode.
 * Mutate one record at a time to exercise both rejection paths. */
static void reject_boolean_packet(const XrXirCompileContext *context, uint8_t *bytes, size_t length,
    XrXirStatus reason) {
    XrSHA256Context sha;
    xr_sha256_init(&sha);
    xr_sha256_update(&sha, bytes, 32);
    xr_sha256_update(&sha, bytes + 64, length - 64);
    xr_sha256_final(&sha, bytes + 32);
    XrXirArtifact *decoded = NULL;
    XrXirStatus status = xr_xir_compile_checked_read(context, bytes, length, &decoded, NULL);
    if (status != reason) fprintf(stderr, "boolean packet status %u expected %u\n", (unsigned)status, (unsigned)reason);
    CHECK(status == reason && !decoded);
}
static void checked_boolean_opcodes(void) {
    _Static_assert(XR_XIR_DATA_UNION_IS == 192 && XR_XIR_BOOL_TRY_PARSE == 193,
        "published Checked instruction ordinals must remain stable");
    XrXirSourceResult source = compile_text(
        "class A {}\nclass B {}\n"
        "fn isA(v: A | B) -> bool { return v is A }\n"
        "fn parse(s:string) -> bool? { return bool.tryParse(s) }\n");
    XrXirCheckedPacket canonical = {0}, restored = {0};
    XIR_OK(xr_xir_compile_checked_write(source.checked, &canonical, NULL));
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    uint8_t *legacy = xr_malloc(canonical.length);
    CHECK(legacy);
    memcpy(legacy, canonical.bytes, canonical.length);
    legacy[12] = 130; legacy[13] = legacy[14] = legacy[15] = 0;
    reject_boolean_packet(&source.checked->context, legacy, canonical.length, XR_XIR_BAD_STRUCTURE);
    unsigned changed = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *fn = &module->functions[f];
        for (uint32_t i = 0; i < fn->instruction_count; ++i) {
            const XrXirInstruction *op = &fn->instructions[i];
            if (op->op != XR_XIR_DATA_UNION_IS && op->op != XR_XIR_BOOL_TRY_PARSE) continue;
            uint8_t prefix[8] = {(uint8_t)op->op};
            for (unsigned b = 0; b < 4; ++b) prefix[4+b] = (uint8_t)((uint32_t)op->type >> (8*b));
            unsigned matches = 0;
            for (size_t pos = 64; pos + 40 <= canonical.length; ++pos) {
                if (memcmp(canonical.bytes + pos, prefix, sizeof(prefix))) continue;
                memcpy(legacy, canonical.bytes, canonical.length);
                legacy[pos] = op->op == XR_XIR_DATA_UNION_IS ? XR_XIR_BOOL_TRY_PARSE : XR_XIR_DATA_UNION_IS;
                reject_boolean_packet(&source.checked->context, legacy, canonical.length, XR_XIR_BAD_TYPE);
                ++matches;
            }
            CHECK(matches == 1);
            ++changed;
        }
    }
    CHECK(changed == 2);
    XrXirArtifact *decoded = NULL;
    XIR_OK(xr_xir_compile_checked_read(&source.checked->context, canonical.bytes, canonical.length, &decoded, NULL));
    XIR_OK(xr_xir_compile_checked_write(decoded, &restored, NULL));
    CHECK(restored.length == canonical.length && !memcmp(restored.bytes, canonical.bytes, canonical.length));
    xr_xir_compile_checked_packet_free(&restored);
    xr_xir_compile_artifact_free(decoded);
    xr_xir_compile_checked_packet_free(&canonical);
    xr_free(legacy);
    xr_xir_compile_source_result_free(&source);
}

static void integer_parse_checked_roundtrip(void) {
    XrXirSourceResult source = compile_text(
        "fn parse(text:string)->i64? { return i64.tryParse(text) }\n"
        "fn magnitude(value:i64)->i64 { return value.abs() }\n"
        "print(magnitude(parse(\"42\")!))\n");
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(source.snapshot);
    unsigned integer_types = 0;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *declaration = &view->declarations[i];
        integer_types += declaration->kind == XR_XIR_SOURCE_TYPE && declaration->type.type == XR_XIR_I64 &&
            declaration->native_identity != 0 && !strcmp(declaration->name,"i64");
    }
    CHECK(integer_types == 1);
    XrXirCheckedPacket packet = {0};
    XrXirArtifact *loaded = NULL, *closed = NULL;
    XIR_OK(xr_xir_compile_checked_write(source.checked, &packet, NULL));
    XIR_OK(xr_xir_compile_checked_read(&source.checked->context, packet.bytes, packet.length, &loaded, NULL));
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_source_result_free(&source);
    XIR_OK(xr_xir_compile_specialize(loaded, &closed, NULL, NULL));
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    unsigned parses = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *fn = &module->functions[f];
        for (uint32_t i = 0; i < fn->instruction_count; ++i) {
            const XrXirInstruction *op = &fn->instructions[i];
            if (op->op != XR_XIR_I64_TRY_PARSE) continue;
            CHECK(xr_xir_operand_type(fn, op->args[0]) == XR_XIR_STRING);
            CHECK(xr_xir_nullable_element(module->types, op->type) == XR_XIR_I64);
            ++parses;
        }
    }
    CHECK(parses == 1);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_artifact_free(loaded);
}

static void builtin_loader_identity(void) {
    XrXirSourceResult source=compile_text(
        "assert(true)\n"
        "try! expect(true)\n"
        "try! expectEqual(1,1)\n"
        "try! expectThrows(() => {})\n");
    const XrXirModule *checked=xr_xir_compile_artifact_module(source.checked);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(source.snapshot);
    const uint32_t expected[] = {
        XR_CORE_BUILTIN_ASSERT, XR_CORE_BUILTIN_EXPECT, XR_CORE_BUILTIN_EXPECT_EQUAL,
        XR_CORE_BUILTIN_EXPECT_THROWS
    };
    XrXirSourceBuiltinBinding bindings[sizeof(expected)/sizeof(expected[0])]={{0}};
    uint32_t count=0;
    for (uint32_t f=0;f<checked->function_count;++f) {
        XrXirSourceBuiltinBinding binding={0};
        if (!xr_xir_compile_source_builtin_binding(source.snapshot,f,&binding)) continue;
        CHECK(binding.function==f && binding.declaration && binding.declaration<=view->declaration_count);
        size_t index=0;
        while (index<sizeof(expected)/sizeof(expected[0]) && expected[index]!=binding.builtin) ++index;
        CHECK(index<sizeof(expected)/sizeof(expected[0]) && !bindings[index].builtin);
        CHECK(view->declarations[binding.declaration-1].native_identity==binding.builtin);
        bindings[index]=binding;
        ++count;
    }
    CHECK(count==sizeof(expected)/sizeof(expected[0]));
    const XrXirType failure=checked->functions[bindings[1].function].error_type;
    CHECK(xr_xir_type_is_enum(checked->types,failure));
    CHECK(checked->functions[bindings[0].function].error_type==XR_XIR_NEVER);
    uint32_t positions=0;
    for (uint32_t f=0;f<checked->function_count;++f) {
        const XrXirFunction *caller=&checked->functions[f];
        for (uint32_t i=0;i<caller->instruction_count;++i) {
            const XrXirInstruction *call=&caller->instructions[i];
            if (call->op!=XR_XIR_INVOKE && call->op!=XR_XIR_CALL) continue;
            for (uint32_t n=1;n<count;++n) {
                if (call->immediate!=bindings[n].function) continue;
                const XrXirFunction *callee=&checked->functions[bindings[n].function];
                CHECK(callee->error_type==failure && call->op==XR_XIR_INVOKE &&
                    call->args[1]==callee->parameter_count && call->args[1]==(n==2 ? 5u : 4u));
                const uint32_t *args=caller->operands+call->args[0];
                for (uint32_t p=0;p<2;++p) {
                    uint32_t id=args[call->args[1]-2+p];
                    CHECK(id>=caller->parameter_count && id-caller->parameter_count<i);
                    const XrXirInstruction *position=&caller->instructions[id-caller->parameter_count];
                    CHECK(position->op==XR_XIR_CONST_INT && position->type==XR_XIR_I64 &&
                        position->immediate==(p?6u:n+1));
                }
                CHECK(!(positions & (1u<<n)));
                positions|=1u<<n;
            }
        }
    }
    CHECK(positions==14);
    XrXirSourceSnapshot *observations=NULL;
    XIR_OK(xr_xir_compile_source_snapshot_copy_v2(&source.checked->context,view,
        xr_xir_compile_artifact_construction(source.checked),&observations));
    XrXirSourceBuiltinBinding untouched={UINT32_MAX,UINT32_MAX,UINT32_MAX};
    for (uint32_t f=0;f<checked->function_count;++f) {
        CHECK(!xr_xir_compile_source_builtin_binding(observations,f,&untouched));
        CHECK(untouched.builtin==UINT32_MAX && untouched.function==UINT32_MAX && untouched.declaration==UINT32_MAX);
    }
    xr_xir_compile_source_snapshot_free(observations);
    XrXirSourceSnapshot *owned=source.snapshot; source.snapshot=NULL;
    xr_xir_compile_source_result_free(&source);
    for (uint32_t n=0;n<count;++n) {
        XrXirSourceBuiltinBinding actual={0};
        CHECK(xr_xir_compile_source_builtin_binding(owned,bindings[n].function,&actual));
        CHECK(actual.builtin==bindings[n].builtin && actual.function==bindings[n].function &&
            actual.declaration==bindings[n].declaration);
    }
    CHECK(!xr_xir_compile_source_builtin_binding(owned,UINT32_MAX,&untouched) &&
        !xr_xir_compile_source_builtin_binding(NULL,0,&untouched) &&
        !xr_xir_compile_source_builtin_binding(owned,bindings[0].function,NULL));
    CHECK(untouched.builtin==UINT32_MAX && untouched.function==UINT32_MAX && untouched.declaration==UINT32_MAX);
    xr_xir_compile_source_snapshot_free(owned);
}

static XrXirType cycle_test_type(const XrXirArtifact *artifact, const char *name,
    XrXirType first, XrXirType second, bool callable) {
    const XrXirTypes *types = xr_xir_compile_artifact_module(artifact)->types;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    size_t length = strlen(name);
    uint32_t arguments = second != XR_XIR_UNIT ? 2 : first != XR_XIR_UNIT || callable ? 1 : 0;
    for (uint32_t i = 0; i < types->count; ++i) {
        XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + i);
        const XrXirTypeNode *node = &types->nodes[i];
        if (!xr_xir_type_is_class(types, type) || node->parameter_span || node->nominal.argument_count != arguments) continue;
        XrXirTypeDescription description = {0};
        XIR_OK(xr_xir_compile_type_description(context, types, type, &description));
        if (length != description.name.length || memcmp(name, description.name.bytes, length)) continue;
        const XrXirType *actual = node->nominal.arguments;
        if (arguments == 2 && actual[1] != second) continue;
        if (callable) {
            const XrXirTypeNode *signature = xr_xir_type_node(types, actual[0]);
            if (!signature || signature->kind != XR_XIR_TYPE_CALLABLE) continue;
        } else if (arguments && actual[0] != first) continue;
        return type;
    }
    CHECK(false);
    return XR_XIR_UNIT;
}

static void class_cycle_facts(void) {
    const char *text =
        "class Box<T> { value: T; init(v: move T) { this.value = move v } }\n"
        "class Pair<A, B> { first: A; second: B; init(a: move A, b: move B) { this.first = move a; this.second = move b } }\n"
        "class ArrayLoop { backing: Array<ArrayLink>; init() { this.backing = [] } }\n"
        "struct ArrayLink { next: ArrayLoop? }\n"
        "class MapLoop { backing: Map<string, MapLink>; init() { this.backing = {} } }\n"
        "struct MapLink { next: MapLoop? }\n"
        "class Holder { value: ArrayLoop; init(v: ArrayLoop) { this.value = v } }\n"
        /* A task keeps its result, so its handle is an edge to the class of that result. */
        "class TaskLoop implements Sendable { const next: Task<TaskLoop>?; init(next: Task<TaskLoop>?) { this.next = next } }\n"
        "class Waiter { job: Task<Label>?; init() { this.job = null } }\n"
        "class Label implements Sendable { const text: string; init(text: string) { this.text = text } }\n"
        "var task_circle = TaskLoop(null)\n"
        "var waiter = Waiter()\n"
        "var words = Box(\"text\")\n"
        "var number = Box(42)\n"
        "var pair = Pair(\"value\", 42)\n"
        "var callback = Box(fn(v: i64) -> i64 { return v })\n"
        "var circle = ArrayLoop()\n"
        "var map_circle = MapLoop()\n"
        "var incoming = Holder(circle)\n"
        /* A closure of its own object, directly and through another object. */
        "class Self { n: i64; run: fn() -> string; init(run: escaping fn() -> string) { this.n = 1; this.run = run } }\n"
        "class Tag { text: string; init(text: string) { this.text = text } }\n"
        "fn tie() { const own = Self(fn() -> string { return \"\" })\n"
        "    own.run = fn() -> string { return string(own.n) } }\n"
        "class Slot<T> { value: T; init(v: move T) { this.value = move v } }\n"
        "class Far { near: Slot<fn() -> f64>?; init() { this.near = null } }\n"
        "fn tie_far() { const far = Far()\n"
        "    far.near = Slot(fn() -> f64 { if (far.near == null) { return 1.0 }\n        return 2.0 }) }\n"
        /* What a kept closure captures is no way back, and a lent closure ends with its call. */
        "class Free { n: i64; run: fn() -> bool; init(run: escaping fn() -> bool) { this.n = 1; this.run = run } }\n"
        "fn twice(run: fn() -> bool) -> bool { return run() && run() }\n"
        "fn untied(tag: Tag) { const free = Free(fn() -> bool { return tag.text == \"\" })\n"
        "    print(twice(fn() -> bool { return free.n == 1 })) }\n"
        "tie()\ntie_far()\nuntied(Tag(\"\"))\n";
    XrXirSourceResult source = compile_text(text);
    XrXirClassCycles *cycles = NULL;
    CHECK(xr_xir_class_cycles_build(source.checked, &cycles, NULL) == XR_XIR_BAD_STAGE && !cycles);
    XrXirArtifact *closed = NULL;
    XIR_OK(xr_xir_compile_specialize(source.checked, &closed, NULL, NULL));
    XIR_OK(xr_xir_class_cycles_build(closed, &cycles, NULL));
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    const struct { const char *name; XrXirType first, second; bool callable; XrXirClassCycleKind kind; } cases[] = {
        {"Box", XR_XIR_STRING, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"Box", XR_XIR_I64, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"Pair", XR_XIR_STRING, XR_XIR_I64, false, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"Box", XR_XIR_UNIT, XR_XIR_UNIT, true, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"Self", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_POSSIBLE},
        {"Far", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_POSSIBLE},
        {"Free", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"ArrayLoop", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_POSSIBLE},
        {"MapLoop", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_POSSIBLE},
        {"Holder", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"TaskLoop", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_POSSIBLE},
        {"Waiter", XR_XIR_UNIT, XR_XIR_UNIT, false, XR_XIR_CLASS_CYCLE_ACYCLIC}
    };
    for (size_t n = 0; n < sizeof(cases) / sizeof(*cases); ++n) {
        XrXirType type = cycle_test_type(closed, cases[n].name, cases[n].first, cases[n].second, cases[n].callable);
        XrXirClassCycleKind kind = XR_XIR_CLASS_CYCLE_UNKNOWN;
        XIR_OK(xr_xir_class_cycles_query(cycles, closed, type, &kind));
        CHECK(kind == cases[n].kind);
    }
    XrXirType number = cycle_test_type(closed, "Box", XR_XIR_I64, XR_XIR_UNIT, false);
    XrXirType callback = cycle_test_type(closed, "Box", XR_XIR_UNIT, XR_XIR_UNIT, true);
    CHECK(number != callback && xr_xir_type_node(module->types, number)->nominal.declaration ==
        xr_xir_type_node(module->types, callback)->nominal.declaration);
    XrXirClassCycleKind preserved = XR_XIR_CLASS_CYCLE_POSSIBLE;
    CHECK(xr_xir_class_cycles_query(cycles, source.checked, number, &preserved) == XR_XIR_BAD_STRUCTURE);
    CHECK(xr_xir_class_cycles_query(cycles, closed, XR_XIR_I64, &preserved) == XR_XIR_BAD_TYPE);
    CHECK(preserved == XR_XIR_CLASS_CYCLE_POSSIBLE);
    xr_xir_class_cycles_free(cycles);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
}

/* A reference to a class holds an object of any class that extends it. Each
 * family stands alone, so one cycle says nothing about the other cases. */
static void class_family_cycle_facts(void) {
    const char *text =
        /* No class of this family leads back to a class that owns one. */
        "class Leaf { n: i64; init() { this.n = 1 } get() -> i64 { return this.n } }\n"
        "class LeafChild extends Leaf { text: string; init() { super(); this.text = \"\" } }\n"
        "class LeafGrand extends LeafChild { all: Array<string>; init() { super(); this.all = [] }\n"
        "    override get() -> i64 { return 2 } }\n"
        "class Direct { value: Leaf; init(v: Leaf) { this.value = v } }\n"
        "class Maybe { value: Leaf?; init() { this.value = null } }\n"
        "class Rows { value: Array<Leaf>; init() { this.value = [] } }\n"
        "class Table { value: Map<string, Leaf>; init() { this.value = {} } }\n"
        "class Pairs { value: (Leaf, i64); init(v: Leaf) { this.value = (v, 1) } }\n"
        "enum Pick { None, One { leaf: Leaf } }\n"
        "class Picks { value: Pick; init() { this.value = Pick.None } }\n"
        "struct Row { leaf: Leaf }\n"
        "class Sheet { value: Row; init(v: Leaf) { this.value = Row{leaf: v} } }\n"
        "class Slot<T> { value: T; init(v: move T) { this.value = move v } }\n"
        "class Nested { value: Slot<Leaf>; init(v: Leaf) { this.value = Slot<Leaf>(v) } }\n"
        "class Method { step: fn() -> i64; init(step: escaping fn() -> i64) { this.step = step } }\n"
        "class Closure { step: fn() -> f64; init(step: escaping fn() -> f64) { this.step = step } }\n"
        "fn stored(leaf: Leaf) { print(Method(leaf.get).step())\n"
        "    print(Closure(fn() -> f64 { return leaf.n as f64 }).step()) }\n"
        "fn owners(leaf: Leaf) { const direct = Direct(leaf)\n    const maybe = Maybe()\n"
        "    const rows = Rows()\n    const table = Table()\n    const pairs = Pairs(leaf)\n"
        "    const picks = Picks()\n    const sheet = Sheet(leaf)\n    const nested = Nested(leaf)\n"
        "    stored(leaf) }\n"
        /* A class that extends its own field type can own itself. */
        "class SelfBase { n: i64; init() { this.n = 1 } }\n"
        "class SelfChild extends SelfBase { next: SelfBase?; init() { super(); this.next = null } }\n"
        "class SelfOwner { value: SelfBase; init(v: SelfBase) { this.value = v } }\n"
        /* Two classes of one family name each other. */
        "class PeerBase { n: i64; init() { this.n = 1 } }\n"
        "class PeerLeft extends PeerBase { other: PeerRight?; init() { super(); this.other = null } }\n"
        "class PeerRight extends PeerBase { other: PeerLeft?; init() { super(); this.other = null } }\n"
        /* The way back starts two classes below the class that the field names. */
        "class FarBase { n: i64; init() { this.n = 1 } }\n"
        "class FarHolder { value: FarBase; init(v: FarBase) { this.value = v } }\n"
        "class FarChild extends FarBase { m: i64; init() { super(); this.m = 1 } }\n"
        "class FarGrand extends FarChild { all: Map<string, Array<FarHolder>>\n"
        "    init() { super(); this.all = {} } }\n"
        /* A bound method and a closure own a receiver of the family. */
        "class TurnBase { n: i64; init() { this.n = 1 } get() -> rune { return 'a' } }\n"
        "class TurnChild extends TurnBase { step: fn() -> rune\n"
        "    init(step: escaping fn() -> rune) { super(); this.step = step } }\n"
        "fn turn(base: TurnBase) -> TurnChild { return TurnChild(base.get) }\n"
        "class CatchBase { n: i64; init() { this.n = 1 } }\n"
        "class CatchChild extends CatchBase { step: fn() -> string\n"
        "    init(step: escaping fn() -> string) { super(); this.step = step } }\n"
        "fn caught(base: CatchBase) -> CatchChild { return CatchChild(fn() -> string { return string(base.n) }) }\n"
        "fn cycles() { const own = SelfOwner(SelfChild())\n    const left = PeerLeft()\n    const right = PeerRight()\n"
        "    const holder = FarHolder(FarGrand())\n    const again = turn(turn(TurnBase()))\n"
        "    const last = caught(caught(CatchBase())) }\n"
        "owners(LeafGrand())\ncycles()\n";
    XrXirSourceResult source = compile_text(text);
    XrXirArtifact *closed = NULL;
    XIR_OK(xr_xir_compile_specialize(source.checked, &closed, NULL, NULL));
    XrXirClassCycles *cycles = NULL;
    XIR_OK(xr_xir_class_cycles_build(closed, &cycles, NULL));
    const char *acyclic[] = {"Leaf", "LeafChild", "LeafGrand", "Direct", "Maybe", "Rows", "Table", "Pairs", "Picks",
        "Sheet", "Nested", "Method", "Closure", "SelfBase", "SelfOwner", "PeerBase", "FarBase", "FarChild",
        "TurnBase", "CatchBase"};
    const char *possible[] = {"SelfChild", "PeerLeft", "PeerRight", "FarHolder", "FarGrand", "TurnChild",
        "CatchChild"};
    const size_t split = sizeof(acyclic) / sizeof(*acyclic), count = split + sizeof(possible) / sizeof(*possible);
    for (size_t n = 0; n < count; ++n) {
        const char *name = n < split ? acyclic[n] : possible[n - split];
        XrXirClassCycleKind kind = XR_XIR_CLASS_CYCLE_UNKNOWN;
        XIR_OK(xr_xir_class_cycles_query(cycles, closed,
            cycle_test_type(closed, name, XR_XIR_UNIT, XR_XIR_UNIT, false), &kind));
        const XrXirClassCycleKind expected = n < split ? XR_XIR_CLASS_CYCLE_ACYCLIC : XR_XIR_CLASS_CYCLE_POSSIBLE;
        if (kind != expected) fprintf(stderr, "class %s: %d; expected %d\n", name, (int)kind, (int)expected);
        CHECK(kind == expected);
    }
    xr_xir_class_cycles_free(cycles);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
}

static void callback_cycle_facts(const char *stdlib_path) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    const struct { const char *path, *name; XrXirClassCycleKind expected; } cases[] = {
        {"../tests/lir/programs/class-callback-empty.xr", "Registry", XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"../tests/lir/programs/class-callback-captured.xr", "Registry", XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"../tests/fixtures/lir_cli/inline_class_array_push/scalar_route_snapshot.xr", "Routes",
            XR_XIR_CLASS_CYCLE_ACYCLIC},
        {"../tests/fixtures/lir_cli/inline_class_array_push/captured_class_route.xr", "Routes",
            XR_XIR_CLASS_CYCLE_ACYCLIC}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        char *path = NULL;
        CHECK(xr_path_join_owned(&policy, stdlib_path, cases[i].path, &path) == XR_OS_IO_OK);
        char *text = xr_file_read_all(path, "rb", NULL);
        CHECK(text);
        XrXirSourceResult source = compile_text(text);
        xr_free(text);
        xr_compile_resources_free(path);
        XrXirArtifact *closed = NULL;
        XIR_OK(xr_xir_compile_specialize(source.checked, &closed, NULL, NULL));
        xr_xir_compile_source_result_free(&source);
        XrXirClassCycles *cycles = NULL;
        XIR_OK(xr_xir_class_cycles_build(closed, &cycles, NULL));
        XrXirType type = cycle_test_type(closed, cases[i].name, XR_XIR_UNIT, XR_XIR_UNIT, false);
        XrXirClassCycleKind kind;
        XIR_OK(xr_xir_class_cycles_query(cycles, closed, type, &kind));
        CHECK(kind == cases[i].expected);
        if (!i) {
            type = cycle_test_type(closed, "WithoutProducer", XR_XIR_UNIT, XR_XIR_UNIT, false);
            XIR_OK(xr_xir_class_cycles_query(cycles, closed, type, &kind));
            CHECK(kind == XR_XIR_CLASS_CYCLE_ACYCLIC);
        }
        xr_xir_class_cycles_free(cycles);
        xr_xir_compile_artifact_free(closed);
    }
    xr_compile_resources_release(resources);
}

typedef struct InputCancel {
    size_t polls, stop;
} InputCancel;

static bool input_cancel_poll(const void *opaque) {
    InputCancel *state = (InputCancel *)opaque;
    return ++state->polls == state->stop;
}

static XrXirStatus one_module_input(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, const char *canonical, XirModuleInputs *output,
    XrXirSourceDiagnostic *diagnostic) {
    return xir_source_module_inputs(request, overlays, count, &canonical, 1, output, diagnostic);
}

static void module_input_cancellation(XrXirSourceRequest request, const char *const *names,
    const XirModuleInputs *expected, const XrModuleOverlayInput *overlay) {
    XrCompileResources *resources = request.context->resources;
    XrCompileResourceStats before, after;
    CHECK(xr_compile_resources_stats(resources, &before) == XR_COMPILE_RESOURCE_OK);
    size_t last = 0;
    for (unsigned pass = 0; pass < 4; ++pass) {
        InputCancel state = {.stop = pass == 1 ? 1 : pass == 2 ? last : 0};
        XrCompileRequestControl control = {0};
        XrCompileRequestOptions options = {.cancel_poll = input_cancel_poll, .cancel_context = &state};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        request.session = NULL;
        CHECK(xr_compile_session_new(resources, &request.session) == XR_COMPILE_RESOURCE_OK);
        CHECK(xr_compile_session_bind_request(request.session, &control) == XR_COMPILE_RESOURCE_OK);
        XirModuleInputs output[3], sentinel[3];
        memset(sentinel, 0xa5, sizeof(sentinel));
        memcpy(output, sentinel, sizeof(output));
        XrXirStatus status = xir_source_module_inputs(&request, overlay, overlay != NULL, names, 3, output, NULL);
        if (state.stop) {
            CHECK(status == XR_XIR_CANCELLED && state.polls == state.stop);
            CHECK(!memcmp(sentinel, output, sizeof(output)));
        } else {
            XIR_OK(status);
            CHECK(!memcmp(expected, output, sizeof(output)));
            CHECK(state.polls > 1);
            last = state.polls;
        }
        xr_compile_session_free(request.session);
        CHECK(xr_compile_resources_stats(resources, &after) == XR_COMPILE_RESOURCE_OK);
        CHECK(after.held_bytes == before.held_bytes);
    }
}

static void module_scalar_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *leaf_id, const char *adapter_id, XirModuleInputs original) {
    static const struct { const char *type, *literal; } scalars[] = {
        {"i8", "1"}, {"i16", "1"}, {"i32", "1"}, {"i64", "1"},
        {"u8", "1"}, {"u16", "1"}, {"u32", "1"}, {"u64", "1"},
        {"f32", "1.5"}, {"f64", "1.5"}, {"rune", "'a'"}, {"bool", "true"},
        {"string", "\"text\""}
    };
    enum { SCALARS = sizeof(scalars) / sizeof(scalars[0]) };
    /* The adapter does not use probe. Its input observes parameter and
     * result types, while a private slot type changes only the leaf input. */
    const char *names[] = {leaf_id, adapter_id};
    for (unsigned family = 0; family < 3; ++family) {
        XirModuleInputs seen[SCALARS][2];
        for (size_t i = 0; i < SCALARS; ++i) {
            char source[512];
            const char *type = scalars[i].type, *value = scalars[i].literal;
            int n = snprintf(source, sizeof(source),
                "var state: %s = %s\n"
                "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
                "export fn probe(arg:%s)->%s{return %s}\n",
                family == 2 ? type : "bool", family == 2 ? value : "true",
                family == 0 ? type : "bool", family == 1 ? type : "bool",
                family == 2 ? "state == state" : family == 1 ? value : "true");
            CHECK(n > 0 && (size_t)n < sizeof(source));
            leaf.text = source;
            leaf.length = (size_t)n;
            XrXirSourceDiagnostic diagnostic = {0};
            XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, names, 2, seen[i], &diagnostic);
            if (status != XR_XIR_OK)
                fprintf(stderr, "scalar interface %u/%s: %u: %s\n", family, type, status, diagnostic.message);
            XIR_OK(status);
            CHECK(!memcmp(&original.surface, &seen[i][1].surface, sizeof(XrFingerprint)));
            for (size_t j = 0; j < i; ++j) {
                bool private_edit = family == 2;
                CHECK(memcmp(&seen[j][0].input, &seen[i][0].input, sizeof(XrFingerprint)));
                CHECK((!memcmp(&seen[j][0].surface, &seen[i][0].surface, sizeof(XrFingerprint))) == private_edit);
                CHECK((!memcmp(&seen[j][1].input, &seen[i][1].input, sizeof(XrFingerprint))) == private_edit);
            }
        }
    }
}

static void module_container_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *leaf_id, const char *adapter_id) {
    /* A private type can shift the constructed type index. Only the exported
     * shape and element should affect a direct importer. */
    const char *probes[] = {
        "export fn probe(arg:Array<i64>)->bool{return true}",
        ("fn extra(arg:Array<u8>)->bool{return false}\n"
         "export fn probe(arg:Array<i64>)->bool{return false}"),
        "export fn probe(arg:i64)->bool{return true}",
        "export fn probe(arg:Array<u8>)->bool{return true}",
        "export fn probe(...arg:i64)->bool{return true}",
        "export fn probe(...arg:u8)->bool{return true}",
        "export fn probe(arg:Array<u32>)->bool{return true}",
        "export fn probe(arg:Array<u64>)->bool{return true}",
        "export fn probe(arg:Array<i8>)->bool{return true}",
        "export fn probe(arg:Array<i16>)->bool{return true}",
        "export fn probe(arg:Array<i32>)->bool{return true}",
        "export fn probe(arg:Array<u16>)->bool{return true}",
        "export fn probe(arg:Array<f32>)->bool{return true}",
        "export fn probe(arg:Array<f64>)->bool{return true}",
        "export fn probe(arg:Array<rune>)->bool{return true}",
        "export fn probe(arg:Array<bool>)->bool{return true}",
        "export fn probe(arg:Array<string>)->bool{return true}",
        "export fn probe(arg:bool)->Array<i64>{return [1]}",
        "export fn probe(arg:bool)->Array<u8>{return [1]}",
        "export fn probe(arg:bool)->Array<string>{return [\"x\"]}",
        "export fn probe(arg:Array<Array<i64>>)->bool{return true}",
        "export fn probe(arg:Array<Array<string>>)->bool{return true}",
        "export fn probe(arg:bool)->Array<Array<string>>{return [[\"x\"]]}",
        "export fn probe(arg:[i64; 2])->bool{return true}",
        "export fn probe(arg:[i64; 3])->bool{return true}",
        "export fn probe(arg:[u8; 2])->bool{return true}",
        "export fn probe(arg:i64?)->bool{return true}",
        "export fn probe(arg:Array<i64?>)->bool{return true}",
        "export fn probe(arg:Array<i64>?)->bool{return true}",
        "export fn probe(arg:Set<i64>)->bool{return true}",
        "export fn probe(arg:Map<i64,string>)->bool{return true}",
        "export fn probe(arg:Map<string,i64>)->bool{return true}",
        "export fn probe(arg:Map<string,Array<i64>>)->bool{return true}",
        "export fn probe(arg:(i64,string))->bool{return true}",
        "export fn probe(arg:(string,i64))->bool{return true}",
        "export fn probe(arg:fn()->i64)->bool{return arg()>0}",
        "export fn probe(arg:nosuspend fn()->i64)->bool{return arg()>0}",
        "export fn probe(arg:fn()->bool)->bool{return arg()}",
        /* A callback's thread requirement is public even when no call runs. */
        "export fn probe(arg:fn()->string)->bool{return true}",
        "export fn probe(arg:main fn()->string)->bool{return true}",
        "export fn probe(arg:pinned fn()->string)->bool{return true}",
        "export fn probe(arg:escaping fn()->string)->bool{return true}",
        "export fn probe(arg:escaping sendable fn()->string)->bool{return true}",
        "export fn probe(arg:fn(i64)->bool)->bool{return arg(1)}",
        "export fn probe(arg:fn(string)->bool)->bool{return arg(\"x\")}",
        "export fn probe(arg:fn(Array<string>)->bool)->bool{return arg([\"x\"])}",
        "export fn probe(arg:fn(...string)->bool)->bool{return arg(\"x\")}",
        "export fn probe(arg:fn(i64,Array<string>)->bool)->bool{return true}",
        "export fn probe(arg:fn(i64,...string)->bool)->bool{return true}",
        "export fn probe(arg:fn(i64,...string) throws(Error)->bool)->bool{return true}",
        "export fn probe(arg:fn(i64,i64)->bool)->bool{return arg(1,2)}",
        "export fn probe(arg:fn(string,i64)->bool)->bool{return arg(\"x\",1)}",
        "export fn probe(arg:fn(i64,string)->bool)->bool{return arg(1,\"x\")}",
        "export fn probe(arg:escaping fn()->bool)->bool{return arg()}",
        "export fn probe(arg:escaping nosuspend fn()->i64)->bool{return arg()>0}",
        "export fn probe(arg:fn(fn()->bool)->bool)->bool{return true}",
        "export fn probe(arg:fn(main fn()->bool)->bool)->bool{return true}",
        "export fn probe(arg:fn(pinned fn()->bool)->bool)->bool{return true}",
        "export fn probe(arg:fn()->fn()->bool)->bool{return true}",
        "export fn probe(arg:fn()->main fn()->bool)->bool{return true}",
        "export fn probe(arg:fn()->pinned fn()->bool)->bool{return true}",
        "export fn probe(arg:fn(fn() throws(Error)->bool)->bool)->bool{return true}",
        "export fn probe(arg:fn(fn()->bool) throws(Error)->bool)->bool{return true}",
        "export fn probe(arg:Sender<i64>)->bool{return true}",
        "export fn probe(arg:Sender<string>)->bool{return true}",
        "export fn probe(arg:Receiver<i64>)->bool{return true}",
        "export fn probe(arg:Receiver<string>)->bool{return true}",
        "export fn probe(arg:Atomic<i64>)->bool{return true}",
        "export fn probe(arg:Atomic<bool>)->bool{return true}",
        "export fn probe(arg:Task<i64>)->bool{return true}",
        "export fn probe(arg:Task<string>)->bool{return true}",
        "export fn probe(arg:Thread<i64>)->bool{return true}",
        "export fn probe(arg:Thread<string>)->bool{return true}",
        "export fn probe(arg:Iterator<i64>)->bool{return true}",
        "export fn probe(arg:Iterator<string>)->bool{return true}",
        "export fn probe(arg:ref i64)->bool{return true}",
        "export fn probe(arg:move i64)->bool{return true}",
        "export fn probe(arg:ref string)->bool{return true}",
        "export fn probe(arg:move string)->bool{return true}",
        "export fn probe(arg:ref Array<i64>)->bool{return true}",
        "export fn probe(arg:move Array<i64>)->bool{return true}",
        "export fn probe(arg:ref Array<string>)->bool{return true}",
        "export fn probe(arg:move Array<string>)->bool{return true}",
        "export fn probe(arg:ref Array<i64>, b:Array<i64>)->bool{return true}",
        "export fn probe(arg:Array<i64>, b:ref Array<i64>)->bool{return true}",
        "export fn probe(arg:move Array<i64>, b:Array<i64>)->bool{return true}",
        "export fn probe(arg:Array<i64>, b:move Array<i64>)->bool{return true}",
        "export fn probe(arg:Slice<i64>)->bool{return true}",
        "export fn probe(arg:Slice<u8>)->bool{return true}",
        "export fn probe(arg:Slice<i64>, b:Slice<u8>)->bool{return true}",
        "export fn probe(arg:Slice<u8>, b:Slice<i64>)->bool{return true}",
        "export fn probe(arg:fn(Slice<i64>)->bool)->bool{return true}",
        "export fn probe(arg:fn(Slice<u8>)->bool)->bool{return true}",
        "export fn probe(arg:fn(Slice<u8>)->(bool,i64))->bool{return true}",
        "export fn probe(arg:fn(ref i64)->bool)->bool{return true}",
        "export fn probe(arg:fn(move i64)->bool)->bool{return true}",
        "export fn probe(arg:fn(ref Array<string>)->bool)->bool{return true}",
        "export fn probe(arg:fn(move Array<string>)->bool)->bool{return true}",
        "export fn probe(arg:(Array<i64>,Array<i64>))->bool{return true}",
        ("fn extra(arg:Map<string,bool>)->bool{return false}\n"
         "export fn probe(arg:(Array<i64>,Array<i64>))->bool{return false}"),
    };
    enum { COUNT = sizeof(probes) / sizeof(*probes) };
    const char *names[] = {leaf_id, adapter_id};
    XirModuleInputs seen[COUNT][2];
    for (size_t i = 0; i < COUNT; ++i) {
        char source[512];
        int n = snprintf(source, sizeof(source),
            "export fn combine(left:i64,right:i64)->i64{return left+right}\n%s\n", probes[i]);
        CHECK(n > 0 && (size_t)n < sizeof(source));
        leaf.text = source;
        leaf.length = (size_t)n;
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, names, 2, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "container interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        for (size_t j = 0; j < i; ++j) {
            bool same = (i == 1 && j == 0) || (i + 1 == COUNT && j + 1 == i);
            CHECK(memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint)));
            bool equal = !memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint));
            if (equal != same) fprintf(stderr, "unexpected interface comparison\n%s\n%s\n", probes[j], probes[i]);
            CHECK(equal == same);
            CHECK((!memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint)));
        }
    }
}

static void module_interface_revisions(XrXirSourceRequest request, const char *leaf,
    const char *const *order, const XirModuleInputs *expected) {
    const char *main_id = order[0], *leaf_id = order[1], *adapter_id = order[2];
    const XirModuleInputs main_inputs = expected[0], leaf_inputs = expected[1], adapter_inputs = expected[2];
    const XrFingerprint original = leaf_inputs.surface, adapter = adapter_inputs.surface;
    const XrModuleIdentityAuthority authority = *request.authority;
    const char *entry = request.entry_path;
    XirModuleInputs group[3];
    /* Introducing another direct edge changes graph ordinals, not the
     * selected adapter. Its newly adjacent dependency is measured separately. */
    const char diamond[] = "import {identity} from \"./leaf\"\nimport {apply} from \"./adapter\"\n"
        "print(identity(apply(40)==42))\n";
    XrModuleOverlayInput fork[] = {
        {authority, "main.xr", entry, diamond, sizeof(diamond) - 1},
        {authority, "leaf.xr", leaf, NULL, 0}
    };
    XirModuleInputs same, both;
    XIR_OK(one_module_input(&request, fork, 1, adapter_id, &same, NULL));
    CHECK(!memcmp(&same, &adapter_inputs, sizeof(same)));
    XIR_OK(one_module_input(&request, fork, 1, main_id, &both, NULL));
    CHECK(memcmp(&both.input, &main_inputs.input, sizeof(both.input)));
    const char *reverse[] = {adapter_id, leaf_id, main_id};
    const XirModuleInputs shared[] = {adapter_inputs, leaf_inputs, both};
    XIR_OK(xir_source_module_inputs(&request, fork, 1, reverse, 3, group, NULL));
    CHECK(!memcmp(group, shared, sizeof(group)));
    request.entry_path = leaf;
    XrFingerprint direct = {0};
    XIR_OK(xir_source_module_interface(&request, NULL, 0, leaf_id, &direct, NULL));
    CHECK(!memcmp(original.bytes, direct.bytes, sizeof(original.bytes)));
    XirModuleInputs changed;
    XIR_OK(one_module_input(&request, NULL, 0, leaf_id, &changed, NULL));
    CHECK(!memcmp(&leaf_inputs, &changed, sizeof(changed)));
    request.entry_path = entry;

    enum { BODY_EDIT, EXPORT_ORDER, LABEL_ORDER, RESULT_TYPE, UNSAFE_MARK, PRIVATE_CFN, SLOT_READ, OTHER_SLOT_READ,
        TEXT_SLOT, OTHER_TEXT_SLOT, SLOT_WRITE, ARRAY_SLOT, SPAWN_ONLY, DIRECT_WAIT, SYNC_MARK, REST_TAIL };
    const struct { const char *source; bool same; } revisions[] = {
        [BODY_EDIT] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + right + 1 }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [EXPORT_ORDER] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn identity(value: bool) -> bool { return value }\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + right }\n", true},
        [LABEL_ORDER] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(right: i64, left: i64) -> i64 { return left + right }\n"
         "export fn identity(value: bool) -> bool { return value }\n", false},
        [RESULT_TYPE] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + right }\n"
         "export fn identity(value: bool) -> i64 { if (value) { return 1 }; return 0 }\n", false},
        [UNSAFE_MARK] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + right }\n"
         "export unsafe fn identity(value: bool) -> bool { return value }\n", false},
        [PRIVATE_CFN] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + right }\n"
         "export fn identity(value: bool) -> bool { return value }\n"
         "fn helper() { const ptr: CFn<fn(i64, i64) -> i64> = combine }\n", true},
        [SLOT_READ] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + bias }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [OTHER_SLOT_READ] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + offset }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [TEXT_SLOT] = {"var bias: string = \"ab\"\nvar offset: string = \"ab\"\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + len(bias) }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [OTHER_TEXT_SLOT] = {"var bias: string = \"ab\"\nvar offset: string = \"ab\"\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + len(offset) }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [SLOT_WRITE] = {"var bias: i64 = 2\nvar offset: i64 = 2\n"
         "export fn combine(left: i64, right: i64) -> i64 { bias = left\nreturn left + right }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [ARRAY_SLOT] = {"var data: Array<i64> = [2]\n"
         "export fn combine(left: i64, right: i64) -> i64 { return left + data[0] }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        /* The same private wait runs in the child or on the caller's path. */
        [SPAWN_ONLY] = {"fn pause() { Task.yieldNow() }\n"
         "export fn combine(left: i64, right: i64) -> i64 { go pause()\nreturn left + right }\n"
         "export fn identity(value: bool) -> bool { return value }\n", true},
        [DIRECT_WAIT] = {"fn pause() { Task.yieldNow() }\n"
         "export fn combine(left: i64, right: i64) -> i64 { pause()\nreturn left + right }\n"
         "export fn identity(value: bool) -> bool { return value }\n", false},
        [SYNC_MARK] = {"export fn combine(left: i64, right: i64) -> i64 { return left + right }\n"
         "export nosuspend fn identity(value: bool) -> bool { return value }\n", false},
        [REST_TAIL] = {"export fn combine(left: i64, ...right: i64) -> i64 { return left + right[0] }\n"
         "export fn identity(value: bool) -> bool { return value }\n", false},
    };
    for (size_t i = 0; i < sizeof(revisions) / sizeof(*revisions); ++i) {
        XrModuleOverlayInput edit = {authority, "leaf.xr", leaf, revisions[i].source, strlen(revisions[i].source)};
        XrFingerprint digest = {0};
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_interface(&request, &edit, 1, leaf_id, &digest, &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "module revision %zu: %u:%d:%d: %s\n", i, status,
                diagnostic.line, diagnostic.column, diagnostic.message);
        XIR_OK(status);
        bool same_leaf = !memcmp(original.bytes, digest.bytes, sizeof(original.bytes));
        if (same_leaf != revisions[i].same) fprintf(stderr, "Unexpected interface for revision %zu\n", i);
        CHECK(same_leaf == revisions[i].same);
        XIR_OK(one_module_input(&request, &edit, 1, leaf_id, &changed, NULL));
        CHECK(!memcmp(&digest, &changed.surface, sizeof(digest)));
        CHECK(memcmp(&leaf_inputs.input, &changed.input, sizeof(digest)));
        XIR_OK(one_module_input(&request, &edit, 1, adapter_id, &changed, NULL));
        CHECK((memcmp(&adapter_inputs.input, &changed.input, sizeof(digest)) == 0) == revisions[i].same);
        /* A grandchild's body or signature cannot invalidate the entry
         * unless the intermediary's checked interface actually changes. */
        bool same_adapter = !memcmp(&adapter_inputs.surface, &changed.surface, sizeof(digest));
        CHECK(same_adapter == (i != DIRECT_WAIT));
        XIR_OK(one_module_input(&request, &edit, 1, main_id, &changed, NULL));
        CHECK((memcmp(&main_inputs.input, &changed.input, sizeof(digest)) == 0) == same_adapter);
        if (i == BODY_EDIT || i == LABEL_ORDER) {
            fork[1] = edit;
            XIR_OK(one_module_input(&request, fork, 2, main_id, &changed, NULL));
            CHECK((memcmp(&both.input, &changed.input, sizeof(digest)) == 0) == (i == BODY_EDIT));
        }
        if (i == BODY_EDIT) {
            XIR_OK(xir_source_module_interface(&request, &edit, 1, adapter_id, &digest, NULL));
            CHECK(!memcmp(adapter.bytes, digest.bytes, sizeof(adapter.bytes)));
        }
    }
}

static void module_interface_unsupported(XrXirSourceRequest request, const char *unsupported,
    const char *unsupported_id, const char *leaf, XrFingerprint original) {
    const XrModuleIdentityAuthority authority = *request.authority;
    XrFingerprint direct = {0}, preserved = original;
    XirModuleInputs changed;
    request.entry_path = unsupported;
    XrXirSourceResult accepted = {0};
    XIR_OK(xr_xir_compile_source_check(&request, &accepted, NULL, NULL));
    xr_xir_compile_source_result_free(&accepted);
    CHECK(xir_source_module_interface(&request, NULL, 0, unsupported_id, &preserved, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));

    const char *supported_exports[] = {"export fn value() -> string { return \"text\" }\n",
        "export enum Failure { Bad { code:i64 } }\n",
        "export enum Failure { Bad { children:Array<Failure> } }\n",
        "export struct Box { next:Array<Box> }\n",
        "export struct Box { next:Array<Item> }\nexport struct Item { prev:Array<Box> }\n",
        "export struct Box { next:Array<Box?> }\n",
        "export struct Box { next:Array<Box>? }\n",
        "export struct Box { next:Array<Item> }\nexport struct Item { prev:Box? }\n",
        "export struct Box { next:Array<Item> }\nexport enum Item { Tail { children:Array<Box> } }\n",
        "export enum Failure { Bad\ncode()->i64{return 1} }\n",
        "export struct Box { value:i64=3 }\n",
        "export struct Box { private value:i64=3 }\n",
        "export struct Box { protected value:i64=3 }\n",
        "export struct Box { value:i64=3\ninit(n:i64){this.value=n} }\n",
        "export struct Box { value:i64\ninit(n:i64=3){this.value=n} }\n",
        "export struct Box { value:i64\nread(n:i64=3)->i64{return n} }\n",
        "export struct Box { value:i64\nstatic read(n:i64=3)->i64{return n} }\n",
        "export enum Failure { Bad\ncode(n:i64=1)->i64{return n} }\n",
        "export fn value(initial:i64=0,...items:i64)->i64{return initial}\n",
        "export fn value(input: i64=42) -> i64 { return input }\n",
        "fn f()->i64{return 1}\nexport fn value(cb:fn()->i64=f)->i64{return cb()}\n",
        "nosuspend fn f()->i64{return 1}\nexport fn value(cb:nosuspend fn()->i64=f)->i64{return cb()}\n",
        "fn f()->i64{return 1}\nexport fn value(cb:fn() throws(Error)->i64=f) throws(Error)->i64{return cb()}\n",
        "export fn value(input:ref Array<string>)->bool{return true}\n",
        "export fn value(input:ref Array<i64>)->bool{return true}\n",
        "export fn value(input:move Array<i64>)->bool{return true}\n",
        "export fn value(input:Array<string>)->bool{return true}\n",
        "export fn value()->Array<string>{return [\"x\"]}\n",
        "export fn value(input:Array<Array<i64>>)->bool{return true}\n",
        "export fn value(input:Array<Array<string>>)->bool{return true}\n",
        "export fn value()->Array<Array<string>>{return [[\"x\"]]}\n",
        "var data:Array<i64>=[1]\nexport fn value(input:Array<i64>)->i64{return data[0]}\n"};
    for (size_t i = 0; i < sizeof(supported_exports) / sizeof(*supported_exports); ++i) {
        const char *text = supported_exports[i];
        XrModuleOverlayInput edit = {authority, "unsupported.xr", unsupported, text, strlen(text)};
        XIR_OK(xr_xir_compile_source_check_overlay(&request, &edit, 1, &accepted, NULL, NULL));
        xr_xir_compile_source_result_free(&accepted);
        XIR_OK(xir_source_module_interface(&request, &edit, 1, unsupported_id, &direct, NULL));
        XIR_OK(one_module_input(&request, &edit, 1, unsupported_id, &changed, NULL));
        CHECK(!memcmp(&direct, &changed.surface, sizeof(direct)));
    }
    const char *unsupported_exports[] = {
        /* The first body has no returning path and thus no proven lender. */
        "enum Failure { Empty }\nexport fn tail(part:Slice<i64>) throws(Error)->Slice<i64>{throw Failure.Empty}\n",
        "export fn tail(part:Slice<i64>,cb:fn()->i64)->Slice<i64>{print(cb());return part}\n",
        "enum Failure { Bad }\nexport fn tail(part:Slice<i64>) throws(Failure)->Slice<i64>{return part}\n",
        "export fn consume(input:ref fn()->i64)->i64{return input()}\n",
        "export fn consume(input:move fn(Slice<i64>)->Slice<i64>)->bool{return true}\n",
        "export fn probe(input:move Ptr<u8>)->bool{return true}\n",
        "export fn probe(input:ref Ptr<u8>)->bool{return true}\n",
        "export fn probe(input:Ptr<u8>?)->bool{return true}\n",
        "export fn probe(input:fn(Ptr<u8>)->bool)->bool{return true}\n",
        "export fn probe(input:fn()->Ptr<u8>)->bool{return true}\n",
        "export fn probe(input:Ptr<u8>)->Ptr<u8>{return input}\n",
        "export fn probe(input:Ptr<u8>)->Ptr<u8>?{return input}\n",
        "export fn probe(input:MutPtr<u8>)->MutPtr<u8>{return input}\n",
        "export fn probe(input:fn(MutSlice<u8>)->bool)->bool{return true}\n",
        "export fn apply(input:fn(ref fn()->i64)->bool)->bool{return true}\n",
        "export fn apply(input:fn(Slice<i64>)->Slice<i64>)->bool{return true}\n",
        "export fn apply(input:fn(Slice<i64>)->Slice<i64>?)->bool{return true}\n",
        "export fn apply(input:fn(Slice<i64>)->(Slice<i64>,i64))->bool{return true}\n",
        "export fn invoke(part:Slice<i64>,callback:fn()->i64)->i64{return callback()+part[0]}\n",
        "struct Box { n: i64 }\nexport fn value(input:ref Array<Box>)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:i64 | Box)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:Array<i64> | Array<Box>)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:Array<Array<Box>>)->bool{return true}\n",
        "struct Cell { n: i64 }\nexport fn value(input:(string,Cell))->bool{return true}\n",
        "enum Local { Hidden }\nexport enum Failure { Bad { code:Local } }\n",
        "struct Local { code:i64 }\nexport enum Failure { Bad { details:Array<Local> } }\n",
        "struct Local { n:i64 }\nexport struct Box { item:Local }\n",
        "struct Local { n:i64 }\nexport struct Box { private item:Array<Local> }\n",
        "struct Local { n:i64 }\n@derive(JSON)\nexport struct Box { private item:Local }\n",
        "struct Local { code:i64 }\nexport struct Box { next:Array<Box>; private detail:Local }\n",
        "struct Local { prev:Array<Box> }\nexport struct Box { next:Array<Local> }\n",
        "export struct Box<T> { value:T }\n",
        "enum Failure { Bad }\nfn other() throws(Failure)->i64{throw Failure.Bad}\n"
            "export struct Box { private value:i64=other() }\n",
        "enum Failure { Bad }\nfn other() throws(Failure)->i64{throw Failure.Bad}\n"
            "export struct Box { value:i64=other() }\n",
        "enum Secret { Bad }\nexport enum Failure { Bad { children:Array<Failure>, reason:Secret } }\n",
        "export enum Failure { Bad\ncode<T>(value:T)->i64{return 1} }\n",
        "struct Local { code:i64 }\nexport enum Failure { Bad\nstatic code(input:Local)->i64{return input.code} }\n",
        "export enum Failure { Bad\ncode(input:ref fn()->i64)->i64{return input()} }\n",
        "export enum Failure { Bad\ncode(part:Slice<i64>,cb:fn()->i64)->i64{return cb()+part[0]} }\n",
        "export enum Failure<T> { Bad { code:T } }\n",
        "enum Failure { Bad }\nexport fn value(input:Task<i64, Failure>)->bool{return true}\n",
        "enum Failure { Bad }\nexport fn value() throws(Failure)->bool{return true}\n",
        "enum Failure { Bad }\nexport fn value() throws(Failure | Never)->bool{return true}\n",
        "enum A { Bad }\nenum B { Bad }\nexport fn value() throws(A | B)->bool{return true}\n",
        "enum Failure { Bad }\nexport fn value(input:fn() throws(Failure)->bool)->bool{return true}\n",
        "enum Failure { Bad }\nexport fn value(input:Iterator<i64, Failure>)->bool{return true}\n",
        "export fn value(input:fn(Slice<i64>) throws(Error)->Slice<i64>)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:fn(Box)->bool)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:Iterator<Box>)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:move Array<Box>)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(...input:Box)->bool{return true}\n",
        "struct Box { n: i64 }\nexport fn value(input:fn(...Box)->bool)->bool{return true}\n",
        "enum Failure { Bad }\nfn fail() throws(Failure)->i64{throw Failure.Bad}\n"
            "export fn value(input:i64=fail())->i64{return input}\n",
        "enum Hidden { Bad }\nfn f()->i64{return 1}\n"
            "export fn value(cb:fn() throws(Hidden)->i64=f) throws(Hidden)->i64{return cb()}\n",
        "export const value: i64 = 42\n"};
    for (size_t i = 0; i < sizeof(unsupported_exports) / sizeof(*unsupported_exports); ++i) {
        const char *text = unsupported_exports[i];
        XrModuleOverlayInput edit = {authority, "unsupported.xr", unsupported, text, strlen(text)};
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xr_xir_compile_source_check_overlay(&request, &edit, 1, &accepted, &diagnostic, NULL);
        if (status != XR_XIR_OK)
            fprintf(stderr, "source check %zu: %u: %s\n%s", i, status, diagnostic.message, text);
        XIR_OK(status);
        xr_xir_compile_source_result_free(&accepted);
        status = xir_source_module_interface(&request, &edit, 1, unsupported_id, &preserved, NULL);
        if (status != XR_XIR_UNSUPPORTED) fprintf(stderr, "unsupported interface %zu: %u\n%s", i, status, text);
        CHECK(status == XR_XIR_UNSUPPORTED);
        CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));
        XirModuleInputs sentinel;
        memset(&sentinel, 0xa5, sizeof(sentinel));
        changed = sentinel;
        CHECK(one_module_input(&request, &edit, 1, unsupported_id, &changed, NULL) == XR_XIR_UNSUPPORTED);
        CHECK(!memcmp(&changed, &sentinel, sizeof(sentinel)));
    }
    const struct {
        const char *text;
        XrXirStatus status;
        const char *message;
    } reexports[] = {
        {"export { combine as add } from \"./leaf\"\n", XR_XIR_BAD_STRUCTURE,
            "E0503: only a type that the other module exports can be exported again, and `combine` is not one"},
        {"export * from \"./leaf\"\n", XR_XIR_UNSUPPORTED,
            "only `export { name } from` can export the names of another module"},
    };
    for (size_t i = 0; i < sizeof(reexports) / sizeof(*reexports); ++i) {
        const char *text = reexports[i].text;
        const XrModuleOverlayInput edit = {authority, "unsupported.xr", unsupported, text, strlen(text)};
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xir_source_module_interface(&request, &edit, 1, unsupported_id, &preserved, &diagnostic) ==
            reexports[i].status);
        CHECK(diagnostic.status == reexports[i].status && diagnostic.line == 1 &&
            !strcmp(diagnostic.message, reexports[i].message));
        CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));
    }
    /* A valid type re-export passes Source but cannot publish a scalar digest. */
    const char owner[] = "export struct Box { value:i64 }\n";
    const char facade[] = "export { Box as Public } from \"./leaf\"\n";
    const XrModuleOverlayInput edits[] = {
        {authority, "leaf.xr", leaf, owner, sizeof(owner) - 1},
        {authority, "unsupported.xr", unsupported, facade, sizeof(facade) - 1},
    };
    XIR_OK(xr_xir_compile_source_check_overlay(&request, edits, 2, &accepted, NULL, NULL));
    xr_xir_compile_source_result_free(&accepted);
    CHECK(xir_source_module_interface(&request, edits, 2, unsupported_id, &preserved, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));
}

/* A returned view keeps the caller's storage borrowed through its last use. */
static void module_returned_slice_inputs(const XrXirSourceRequest *request, const char *leaf,
    const char *leaf_id, const char *main_id) {
    const char source[] = "export fn tail(part:Slice<i64>)->Slice<i64>{return part[1:]}\n";
    const char valid[] = "import {tail} from \"./leaf\"\nfn test(){\nvar data=[1,2]\n"
        "const part:Slice<i64>=tail(data[:])\nprint(part[0])\ndata[0]=0\n}\ntest()\n";
    const char conflict[] = "import {tail} from \"./leaf\"\nfn test(){\nvar data=[1,2]\n"
        "const part:Slice<i64>=tail(data[:])\ndata[0]=0\nprint(part[0])\n}\ntest()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, source, sizeof(source) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    const char *names[] = {leaf_id, main_id};
    XirModuleInputs before[2], after[2];
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xir_source_module_inputs(request, edits, 2, names, 2, before, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "returned Slice: %u: %s\n", status, diagnostic.message);
    XIR_OK(status);
    memcpy(after, before, sizeof(before));
    edits[1].text = conflict;
    edits[1].length = sizeof(conflict) - 1;
    CHECK(xir_source_module_inputs(request, edits, 2, names, 2, after, &diagnostic) == XR_XIR_BAD_VALUE);
    CHECK(diagnostic.line == 5 && !strncmp(diagnostic.message, "E0382:", 6));
    CHECK(!memcmp(before, after, sizeof(before)));
    edits[1].text = valid;
    edits[1].length = sizeof(valid) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 2, names, 2, after, NULL));
    CHECK(!memcmp(before, after, sizeof(before)));
}

/* The adapter calls combine. Moving its wait into a private helper changes
 * the witness path, whereas removing the wait changes both interfaces. */
static void module_suspend_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *adapter_id, const char *main_id) {
    const char *bodies[] = {
        "import time\nexport fn combine(left:i64,right:i64)->i64 { time.sleep(1)\nreturn left+right }\n",
        "import time\nfn pause(){ time.sleep(2) }\n"
        "export fn combine(left:i64,right:i64)->i64 { pause()\nreturn left+right }\n",
        "import time\nfn pause(){ time.sleep(2) }\n"
        "export fn combine(left:i64,right:i64)->i64 { return left+right }\n",
    };
    const char *names[] = {adapter_id, main_id};
    XirModuleInputs seen[3][2] = {0};
    for (size_t i = 0; i < 3; ++i) {
        leaf.text = bodies[i];
        leaf.length = strlen(leaf.text);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, names, 2, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "suspension interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
    }
    CHECK(!memcmp(&seen[0], &seen[1], sizeof(seen[0])));
    CHECK(memcmp(&seen[0][0].input, &seen[2][0].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&seen[0][0].surface, &seen[2][0].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&seen[0][1].input, &seen[2][1].input, sizeof(XrFingerprint)));
}

/* A conditional wait and an independent wait both set may_suspend. Only
 * the former can become synchronous by substituting a synchronous callback. */
static void module_callback_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *leaf_id, const char *adapter_id) {
    const char *bodies[] = {
        "return action()",
        "return relay(action)",
        "Task.yieldNow()\nreturn action()",
        "pause()\nreturn relay(action)",
    };
    const char *names[] = {leaf_id, adapter_id};
    XirModuleInputs seen[4][2] = {0};
    for (size_t i = 0; i < 4; ++i) {
        char source[512];
        int n = snprintf(source, sizeof(source),
            "fn pause(){Task.yieldNow()}\nfn relay(f:fn()->bool)->bool{return f()}\n"
            "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
            "export fn probe(action:fn()->bool)->bool{%s}\n", bodies[i]);
        CHECK(n > 0 && (size_t)n < sizeof(source));
        leaf.text = source;
        leaf.length = (size_t)n;
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, names, 2, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "callback interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        for (size_t j = 0; j < i; ++j) {
            bool same = i / 2 == j / 2;
            CHECK((!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint)));
        }
    }
}

/* A wait in a private helper changes the diagnostic path, but the caller
 * receives only the same unconditional wait. A callback stays conditional
 * through the middle module and is bound by the entry's actual argument. */
static void module_forwarded_waits(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char bridge[] = "import {apply} from \"./leaf\"\n"
        "export fn bridge(f:fn(i64)->i64,x:i64)->i64{return apply(f,x)}\n";
    const char *providers[] = {
        "export fn apply(cb:fn(i64)->i64,x:i64)->i64{return cb(x)}\n",
        "fn relay(cb:fn(i64)->i64,x:i64)->i64{return cb(x)}\n"
        "export fn apply(cb:fn(i64)->i64,x:i64)->i64{return relay(cb,x)}\n",
        "export fn apply(cb:fn(i64)->i64,x:i64)->i64{Task.yieldNow();return cb(x)}\n",
        "fn pause(){Task.yieldNow()}\n"
        "export fn apply(cb:fn(i64)->i64,x:i64)->i64{pause();return cb(x)}\n",
    };
    const char start[] = "import {bridge} from \"./adapter\"\n"
        "fn work(x:i64)->i64{return x+2}\nfn start()->i64{return bridge(work,40)}\nprint(start())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, bridge, sizeof(bridge) - 1},
        {*request->authority, "main.xr", request->entry_path, start, sizeof(start) - 1},
    };
    XirModuleInputs seen[4][3];
    for (size_t i = 0; i < 4; ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, seen[i], NULL));
        for (size_t j = 0; j < i; ++j) {
            bool same = i / 2 == j / 2;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint))) == same);
        }
    }
}

/* Moving a callback transfers its value. The caller still substitutes the
 * callback's suspension term, including through another consuming call. */
static void module_moved_callback_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char client[] = "import {consume} from \"./leaf\"\n"
        "export fn apply(value:i64)->i64{const action=fn()->i64{return value+2}\n"
        "return consume(move action)}\n";
    const char *providers[] = {
        "export fn consume(input:move fn()->i64)->i64{return input()}\n",
        "fn relay(f:move fn()->i64)->i64{return f()}\n"
        "export fn consume(input:move fn()->i64)->i64{return relay(move input)}\n",
        "export fn consume(input:move fn()->i64)->i64{Task.yieldNow()\nreturn input()}\n",
        "fn relay(f:move fn()->i64)->i64{Task.yieldNow()\nreturn f()}\n"
        "export fn consume(input:move fn()->i64)->i64{return relay(move input)}\n",
    };
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, client, sizeof(client) - 1},
    };
    enum { COUNT = sizeof(providers) / sizeof(*providers) };
    XirModuleInputs seen[COUNT][3];
    for (size_t i = 0; i < COUNT; ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 2, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "moved callback interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        for (size_t j = 0; j < i; ++j) {
            bool same = i / 2 == j / 2;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
        }
    }
    /* An explicit ordinary function type already allows a wait, so adding
     * one to consume changes the adapter's inputs but not its own contract. */
    const char stored[] = "import {consume} from \"./leaf\"\n"
        "export fn apply(value:i64)->i64{const action:fn()->i64=fn()->i64{return value+2}\n"
        "return consume(move action)}\n";
    edits[1].text = stored;
    edits[1].length = sizeof(stored) - 1;
    XirModuleInputs before[3], after[3];
    edits[0].text = providers[0];
    edits[0].length = strlen(providers[0]);
    XIR_OK(xir_source_module_inputs(request, edits, 2, order, 3, before, NULL));
    edits[0].text = providers[2];
    edits[0].length = strlen(providers[2]);
    XIR_OK(xir_source_module_inputs(request, edits, 2, order, 3, after, NULL));
    CHECK(memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[0], &after[0], sizeof(XirModuleInputs)));

    const char by_ref[] = "export fn consume(input:ref fn()->i64)->i64{return input()}\n";
    const char borrowed[] = "import {consume} from \"./leaf\"\n"
        "export fn apply(value:i64)->i64{var action:fn()->i64=fn()->i64{return value+2}\n"
        "return consume(ref action)}\n";
    edits[0].text = by_ref;
    edits[0].length = sizeof(by_ref) - 1;
    edits[1].text = borrowed;
    edits[1].length = sizeof(borrowed) - 1;
    memcpy(after, before, sizeof(before));
    CHECK(xir_source_module_inputs(request, edits, 2, order, 3, after, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(after, before, sizeof(before)));
}

/* Compare caller-visible declarations, including changes that preserve
 * the representation of every value passed to the function. */
typedef struct SignatureProbe {
    enum { PROBE_NEVER, PROBE_FUNCTION, PROBE_CALLBACK, PROBE_ITERATOR, PROBE_REST, PROBE_LABEL, PROBE_ARRAY,
        ERROR_VALUE, ERROR_OPTIONAL, ERROR_RESULT, ERROR_RAISED, ERROR_CALLBACK, ERROR_STRING,
        POINTER_READ, POINTER_WRITE, POINTER_UNSAFE, POINTER_WRITE_FIRST, POINTER_WRITE_SECOND,
        WINDOW_READ, WINDOW_WRITE, WINDOW_U32, WINDOW_U64, WINDOW_PTR_READ, WINDOW_PTR_WRITE,
        SLICE_ONLY, SLICE_FIRST, SLICE_SECOND, SLICE_BYTES, SLICE_THROWING,
        CALLBACK_READ, CALLBACK_MOVE, CALLBACK_MOVE_SYNC, CALLBACK_MOVE_ESCAPE, CALLBACK_MOVE_ESCAPE_SYNC,
        UNION_INPUT, UNION_NUMERIC, UNION_OPTIONAL_MEMBER, UNION_OPTIONAL, UNION_RESULT, UNION_RESULT_NUMERIC,
        UNION_ARRAYS, UNION_ARRAYS_CHANGED, UNION_CALLBACK,
        TAGS, TAGS_ORDER, TAGS_MORE, TAGS_LABEL, TAGS_MOVE, TAGS_NAME, TAGS_BOTH, TAGS_LEFT, TAGS_RIGHT,
        TAGS_VALUE, TAGS_NESTED, TAGS_THROWS, TAGS_CALLBACK, TAGS_ITERATOR, TAGS_TASK, TAGS_NEVER, TAGS_UNION,
        PAYLOAD, PAYLOAD_NAME, PAYLOAD_TYPE, PAYLOAD_ORDER, PAYLOAD_SWAP, PAYLOAD_SPLIT, PAYLOAD_SHIFT,
        PAYLOAD_ARRAY, PAYLOAD_ARRAY_CHANGED, PAYLOAD_CALLBACK, PAYLOAD_CALLBACK_SYNC, PAYLOAD_CALLBACK_MOVE,
        PAYLOAD_CALLBACK_SEND, PAYLOAD_CALLBACK_REF,
        PAYLOAD_DECLARATION, PAYLOAD_MEMBER, PAYLOAD_THROW, PAYLOAD_TASK, PAYLOAD_NESTED_CALLBACK,
        METHOD_READ, METHOD_STATIC, METHOD_REF, METHOD_RENAME, METHOD_MOVE, METHOD_PARAMETER, METHOD_LABEL,
        METHOD_THROWS, METHOD_SELF, METHOD_OWNER_A, METHOD_OWNER_B, METHOD_CALLBACK, METHOD_WAIT,
        METHOD_LOAN, METHOD_NO_LOAN, METHOD_LENDER_A, METHOD_LENDER_B, METHOD_UNSAFE, METHOD_REST,
        METHOD_CALLBACK_LEFT, METHOD_CALLBACK_RIGHT, METHOD_INSTANCE_A, METHOD_INSTANCE_B,
        METHOD_CALLBACK_PAIR, METHOD_LOAN_LEFT, METHOD_LOAN_RIGHT,
        RECORD, RECORD_CONST, RECORD_PRIVATE, RECORD_PROTECTED, RECORD_MOVE, RECORD_ALIGN, RECORD_TYPE,
        RECORD_FIELDS, RECORD_ORDER, RECORD_LABEL, RECORD_READ, RECORD_REF, RECORD_STATIC, RECORD_WAIT,
        RECORD_INIT, RECORD_INIT_LABEL, RECORD_INIT_PRIVATE, RECORD_INIT_WAIT, RECORD_INIT_EMPTY,
        RECORD_INIT_THROW, RECORD_NESTED, RECORD_PAYLOAD, RECORD_UNION, RECORD_CALLBACK,
        RECORD_INIT_MOVE, RECORD_INIT_READ, RECORD_PRIVATE_ARRAY, RECORD_PROTECTED_ARRAY,
        RECORD_DERIVE, RECORD_DERIVE_PRIVATE, RECORD_DERIVE_PROTECTED,
        FIELD_DEFAULT, FIELD_WAIT, FIELD_ERROR, FIELD_BOTH, FIELD_FIRST, FIELD_SECOND, FIELD_BOTH_LEFT,
        FIELD_BOTH_RIGHT, FIELD_OWNER_A, FIELD_OWNER_B, FIELD_CONTAINER, FIELD_NOT_DEFAULTABLE,
        FIELD_ERROR_A, FIELD_ERROR_B, FIELD_WAIT_BOTH, FIELD_ZERO,
        LOAN_NONE, LOAN_X, LOAN_Y, LOAN_A, LOAN_B, LOAN_ALL } signature;
    const char *source;
} SignatureProbe;

static const SignatureProbe signature_probes[] = {
        /* Same signature and calls. Only the set of loans live at each call changes. */
#define LOAN_PROBE(expr) "export fn probe(x:Slice<i64>,y:Slice<i64>,a:nosuspend fn()->i64," \
                         "b:nosuspend fn()->i64)->i64{return " expr "}"
        {LOAN_NONE, LOAN_PROBE("x[0]+y[0]+a()+b()")},
        {LOAN_X, LOAN_PROBE("y[0]+a()+b()+x[0]")},
        {LOAN_X, LOAN_PROBE("y[0]+b()+a()+x[0]")},
        {LOAN_Y, LOAN_PROBE("x[0]+a()+b()+y[0]")},
        {LOAN_A, LOAN_PROBE("a()+x[0]+y[0]+b()")},
        {LOAN_B, LOAN_PROBE("b()+x[0]+y[0]+a()")},
        {LOAN_ALL, LOAN_PROBE("a()+b()+x[0]+y[0]")},
        {LOAN_ALL, LOAN_PROBE("b()+a()+y[0]+x[0]")},
        {LOAN_X, "fn relay(p:nosuspend fn()->i64,q:nosuspend fn()->i64,s:Slice<i64>)->i64{return p()+q()+s[0]}\n"
            LOAN_PROBE("y[0]+relay(a,b,x)")},
#undef LOAN_PROBE
        /* Every public tag has an ordinal, even without a function mentioning the enum. */
        {TAGS, "export enum Failure { Bad, Empty }"},
        {TAGS, "enum Private { Empty }\nexport enum Failure { Bad, Empty }"},
        {TAGS_ORDER, "export enum Failure { Empty, Bad }"},
        {TAGS_MORE, "export enum Failure { Bad, Empty, Full }"},
        {TAGS_LABEL, "export enum Failure { Bad, Full }"},
        {TAGS_MOVE, "export move enum Failure { Bad, Empty }"},
        {TAGS_NAME, "export enum Other { Bad, Empty }"},
        {TAGS_BOTH, "export enum A { Bad }\nexport enum B { Bad }"},
        {TAGS_BOTH, "export enum B { Bad }\nexport enum A { Bad }"},
        {TAGS_LEFT, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(A){}"},
        {TAGS_LEFT, "export enum B { Bad }\nexport enum A { Bad }\nexport fn probe() throws(A|Never){throw A.Bad}"},
        {TAGS_RIGHT, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(B){}"},
        {TAGS_UNION, "export enum A { Bad }\nexport enum B { Bad }\nexport fn probe() throws(A|B){}"},
        {TAGS_UNION, "export enum B { Bad }\nexport enum A { Bad }\nexport fn probe() throws(B|A){}"},
        {TAGS_VALUE, "export enum Failure { Bad }\nexport fn probe(arg:Failure)->Failure{return arg}"},
        {TAGS_NESTED, "export enum Failure { Bad }\nexport fn probe(arg:Array<Failure>)->Failure{return arg[0]}"},
        {TAGS_THROWS, "export enum Failure { Bad }\nexport fn probe() throws(Failure){}"},
        {TAGS_CALLBACK, "export enum Failure { Bad }\nexport fn probe(arg:fn() throws(Failure)->i64){}"},
        {TAGS_ITERATOR, "export enum Failure { Bad }\nexport fn probe(arg:Iterator<i64,Failure>){}"},
        {TAGS_TASK, "export enum Failure { Bad }\nexport fn probe(arg:Task<i64,Failure>){}"},
        {TAGS_NEVER, "export enum Failure { Bad }\nexport fn probe(arg:Task<i64>){}"},
        {PAYLOAD, "export enum Failure { Bad { code:i64 } }"},
        {PAYLOAD, "enum Private { Empty }\nexport enum Failure { Bad { code:i64 } }"},
        {PAYLOAD_NAME, "export enum Failure { Bad { id:i64 } }"},
        {PAYLOAD_TYPE, "export enum Failure { Bad { code:string } }"},
        {PAYLOAD_ORDER, "export enum Failure { Bad { code:i64, note:string }, Empty }"},
        {PAYLOAD_SWAP, "export enum Failure { Bad { note:string, code:i64 }, Empty }"},
        {PAYLOAD_SPLIT, "export enum Failure { Bad { code:i64 }, Empty { note:string } }"},
        {PAYLOAD_SHIFT, "export enum Failure { Bad, Empty { code:i64, note:string } }"},
        {PAYLOAD_ARRAY, "export enum Failure { Bad { codes:Array<(i64,string)> } }"},
        {PAYLOAD_ARRAY, "fn local(data:Array<string>){}\nexport enum Failure { Bad { codes:Array<(i64,string)> } }"},
        {PAYLOAD_ARRAY_CHANGED, "export enum Failure { Bad { codes:Array<(i64,bool)> } }"},
        {PAYLOAD_CALLBACK, "export enum Failure { Bad { check:fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_SYNC, "export enum Failure { Bad { check:nosuspend fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_MOVE, "export enum Failure { Bad { check:fn(move string)->bool } }"},
        {PAYLOAD_CALLBACK_SEND, "export enum Failure { Bad { check:sendable fn(string)->bool } }"},
        {PAYLOAD_CALLBACK_REF, "export enum Failure { Bad { check:fn(ref string)->bool } }"},
        {PAYLOAD_DECLARATION, "export enum Failure { Bad { kind:Kind } }\nexport enum Kind { Wrong }"},
        {PAYLOAD_DECLARATION, "export enum Kind { Wrong }\nexport enum Failure { Bad { kind:Kind } }"},
        {PAYLOAD_MEMBER, "export enum Kind { Wrong, Missing }\nexport enum Failure { Bad { kind:Kind } }"},
        {PAYLOAD_THROW, "export enum Failure { Bad { code:i64 } }\nexport fn probe() throws(Failure){}"},
        {PAYLOAD_THROW, "export enum Failure { Bad { code:i64 } }\nexport fn probe() throws(Failure){throw Failure.Bad{code:2}}"},
        {PAYLOAD_TASK, "export enum Failure { Bad { code:i64 } }\nexport fn probe(arg:Task<i64,Failure>){}"},
        {PAYLOAD_NESTED_CALLBACK, "export enum Failure { Bad { code:i64 } }\nexport fn probe(arg:fn() throws(Failure)->i64){}"},
        {METHOD_READ, "export enum Failure { Bad\ncode()->i64{return 1} }"},
        {METHOD_READ, "export enum Failure { Bad\ncode()->i64{return 2} }"},
        {METHOD_READ, "fn hidden()->i64{return 3}\nexport enum Failure { Bad\ncode()->i64{return hidden()} }"},
        {METHOD_STATIC, "export enum Failure { Bad\nstatic code()->i64{return 1} }"},
        {METHOD_REF, "export enum Failure { Bad\nref code()->i64{return 1} }"},
        {METHOD_UNSAFE, "export enum Failure { Bad\nunsafe fn code()->i64{return 1} }"},
        {METHOD_RENAME, "export enum Failure { Bad\nnumber()->i64{return 1} }"},
        {METHOD_PARAMETER, "export enum Failure { Bad\ncode(text:string)->i64{return len(text)} }"},
        {METHOD_LABEL, "export enum Failure { Bad\ncode(name:string)->i64{return len(name)} }"},
        {METHOD_MOVE, "export enum Failure { Bad\ncode(text:move string)->i64{return len(text)} }"},
        {METHOD_REST, "export enum Failure { Bad\ncode(...text:string)->i64{return len(text)} }"},
        {METHOD_REST, "export enum Failure { Bad\ncode(...other:string)->i64{return len(other)} }"},
        {METHOD_THROWS, "export enum Failure { Bad\ncode() throws(Failure)->i64{throw Failure.Bad} }"},
        {METHOD_SELF, "export enum Failure { Bad\nstatic make()->Failure{return Failure.Bad}\ncode()->i64{return 1} }"},
        {METHOD_SELF, "export enum Failure { Bad\ncode()->i64{return 2}\nstatic make()->Failure{return Failure.Bad} }"},
        {METHOD_OWNER_A, "export enum A { Empty\nstatic code()->i64{return 1} }\nexport enum B { Empty }"},
        {METHOD_OWNER_B, "export enum A { Empty }\nexport enum B { Empty\nstatic code()->i64{return 1} }"},
        {METHOD_INSTANCE_A, "export enum A { Empty\ncode()->i64{return 1} }\nexport enum B { Empty }"},
        {METHOD_INSTANCE_B, "export enum A { Empty }\nexport enum B { Empty\ncode()->i64{return 1} }"},
        {METHOD_CALLBACK, "export enum A { Empty\ncall(cb:fn()->i64)->i64{return cb()} }"},
        {METHOD_CALLBACK_LEFT, "export enum A { Empty\ncall(x:nosuspend fn()->i64,y:fn()->i64)->i64{return x()+y()} }"},
        {METHOD_CALLBACK_RIGHT, "export enum A { Empty\ncall(x:fn()->i64,y:nosuspend fn()->i64)->i64{return x()+y()} }"},
        {METHOD_CALLBACK_PAIR, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return x()+y()} }"},
        {METHOD_CALLBACK_PAIR, "export enum A { Empty\ncall(x:fn()->i64,y:fn()->i64)->i64{return y()+x()} }"},
        {METHOD_WAIT, "export enum A { Empty\ncall(cb:fn()->i64)->i64{Task.yieldNow()\nreturn cb()} }"},
        {METHOD_LOAN, "export enum A { Empty\nuse(x:Slice<i64>,cb:nosuspend fn()->i64)->i64{return cb()+x[0]} }"},
        {METHOD_NO_LOAN, "export enum A { Empty\nuse(x:Slice<i64>,cb:nosuspend fn()->i64)->i64{return x[0]+cb()} }"},
        {METHOD_LOAN_LEFT, "export enum A { Empty\nuse(x:Slice<i64>,a:nosuspend fn()->i64,b:nosuspend fn()->i64)"
            "->i64{return a()+x[0]+b()} }"},
        {METHOD_LOAN_RIGHT, "export enum A { Empty\nuse(x:Slice<i64>,a:nosuspend fn()->i64,b:nosuspend fn()->i64)"
            "->i64{return b()+x[0]+a()} }"},
        {METHOD_LENDER_A, "export enum A { Empty\ntail(x:Slice<i64>)->Slice<i64>{return x[1:]} }"},
        {METHOD_LENDER_B, "export enum A { Empty\nstatic tail(x:Slice<i64>)->Slice<i64>{return x[1:]} }"},
        {RECORD, "export struct Box { value:i64 }"},
        {RECORD, "export struct Box { value:i64\nprivate helper()->i64{return this.value} }"},
        {RECORD_CONST, "export struct Box { const value:i64 }"},
        {RECORD_PRIVATE, "export struct Box { private value:i64 }"},
        {RECORD_PROTECTED, "export struct Box { protected value:i64 }"},
        {RECORD_PRIVATE, "export struct Box { private value:i64=3 }"},
        {RECORD_PROTECTED, "export struct Box { protected value:i64=3 }"},
        {RECORD_DERIVE, "@derive(JSON)\nexport struct Box { value:i64 }"},
        {RECORD_DERIVE_PRIVATE, "@derive(JSON)\nexport struct Box { private value:i64 }"},
        {RECORD_DERIVE_PRIVATE, "@derive(JSON)\nexport struct Box { private value:i64=3 }"},
        {RECORD_DERIVE_PROTECTED, "@derive(JSON)\nexport struct Box { protected value:i64 }"},
        {RECORD_MOVE, "export move struct Box { value:i64 }"},
        {RECORD_ALIGN, "export struct Box align(16) { value:i64 }"},
        {RECORD_TYPE, "export struct Box { value:string }"},
        {RECORD_FIELDS, "export struct Box { value:i64; other:i64 }"},
        {RECORD_ORDER, "export struct Box { other:i64; value:i64 }"},
        {RECORD_LABEL, "export struct Box { count:i64 }"},
        {RECORD_READ, "export struct Box { value:i64\nread()->i64{return this.value} }"},
        {RECORD_READ, "export struct Box { value:i64\nprivate inner()->i64{return 7}\nread()->i64{return this.inner()} }"},
        {RECORD_REF, "export struct Box { value:i64\nref read()->i64{return this.value} }"},
        {RECORD_STATIC, "export struct Box { value:i64\nstatic read()->i64{return 7} }"},
        {RECORD_WAIT, "export struct Box { value:i64\nread()->i64{Task.yieldNow()\nreturn this.value} }"},
        {RECORD_INIT, "export struct Box { value:i64\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT, "export struct Box { value:i64\ninit(n:i64){this.value=n+1} }"},
        {RECORD_INIT, "export struct Box { value:i64=3\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT_LABEL, "export struct Box { value:i64\ninit(value:i64){this.value=value} }"},
        {RECORD_INIT_LABEL, "export struct Box { value:i64\ninit(value){this.value=value} }"},
        {RECORD_INIT_READ, "export struct Box { value:i64\ninit(text:string){this.value=len(text)} }"},
        {RECORD_INIT_MOVE, "export struct Box { value:i64\ninit(text:move string){this.value=len(text)} }"},
        {RECORD_INIT_PRIVATE, "export struct Box { value:i64\nprivate init(n:i64){this.value=n} }"},
        {RECORD_INIT_PRIVATE, "fn pause()->i64{Task.yieldNow()\nreturn 3}\n"
            "export struct Box { value:i64=pause()\nprivate init(n:i64){this.value=n} }"},
        {RECORD_INIT_WAIT, "export struct Box { value:i64\ninit(n:i64){Task.yieldNow()\nthis.value=n} }"},
        {RECORD_INIT_WAIT, "fn pause()->i64{Task.yieldNow()\nreturn 3}\n"
            "export struct Box { value:i64=pause()\ninit(n:i64){this.value=n} }"},
        {RECORD_INIT_EMPTY, "export struct Box { value:i64\ninit(){this.value=0} }"},
        {RECORD_INIT_THROW, "export struct Box { value:i64\ninit(n:i64) throws(Error){this.value=n} }"},
        {RECORD_INIT_THROW, "enum Failure { Bad }\nfn fail() throws(Failure)->i64{throw Failure.Bad}\n"
            "export struct Box { value:i64=fail()\ninit(n:i64) throws(Error){this.value=n} }"},
        {RECORD_NESTED, "export struct Box { item:Item }\nexport struct Item { value:i64 }"},
        {RECORD_NESTED, "export struct Item { value:i64 }\nexport struct Box { item:Item }"},
        {RECORD_PAYLOAD, "export enum Failure { Bad { item:Item } }\nexport struct Item { value:i64 }"},
        {RECORD_UNION, "export struct Item { value:i64 }\nexport fn f(arg:Array<Item>|i64){}"},
        {RECORD_CALLBACK, "export struct Item { value:i64 }\nexport fn f(arg:fn(Item)->Item){}"},
        {RECORD_PRIVATE_ARRAY, "export struct Item { private value:Array<i64> }"},
        {RECORD_PROTECTED_ARRAY, "export struct Item { protected value:Array<i64> }"},
        {FIELD_DEFAULT, "export struct Box { value:i64=3 }"},
        {FIELD_DEFAULT, "export struct Box { value:i64=4 }"},
        {FIELD_DEFAULT, "fn other()->i64{return 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_WAIT, "fn other()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_ERROR, "fn other() throws(Error)->i64{return 9}\nexport struct Box { value:i64=other() }"},
        {FIELD_BOTH, "export struct Box { x:i64=1; y:i64=2 }"},
        {FIELD_BOTH, "export struct Box { x:i64=2; y:i64=1 }"},
        {FIELD_FIRST, "export struct Box { x:i64=1; y:i64 }"},
        {FIELD_SECOND, "export struct Box { x:i64; y:i64=2 }"},
        {FIELD_BOTH_LEFT, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=pause(); y:i64=1 }"},
        {FIELD_BOTH_RIGHT, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=1; y:i64=pause() }"},
        {FIELD_OWNER_A, "export struct A { x:i64=1 }\nexport struct B { x:i64 }"},
        {FIELD_OWNER_A, "export struct B { x:i64 }\nexport struct A { x:i64=9 }"},
        {FIELD_OWNER_B, "export struct A { x:i64 }\nexport struct B { x:i64=1 }"},
        {FIELD_CONTAINER, "export struct Item { values:Array<i64>=[1] }"},
        {FIELD_NOT_DEFAULTABLE, "export struct Item { value:i64=1; data:Mode }\nexport enum Mode { Ready }"},
        {FIELD_ERROR_A, "export enum A { Bad }\nexport enum B { Bad }\nfn fail() throws(A)->i64{throw A.Bad}\n"
            "export struct Box { value:i64=fail() }"},
        {FIELD_ERROR_B, "export enum A { Bad }\nexport enum B { Bad }\nfn fail() throws(B)->i64{throw B.Bad}\n"
            "export struct Box { value:i64=fail() }"},
        {FIELD_WAIT_BOTH, "fn pause()->i64{Task.yieldNow()\nreturn 9}\nexport struct Box { x:i64=pause(); y:i64=pause() }"},
        {FIELD_ZERO, "export struct Box { value:i64=0; other:i64 }"},
        {CALLBACK_READ, "export fn consume(input:fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE, "export fn consume(input:move fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE_SYNC, "export fn consume(input:move nosuspend fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE_ESCAPE, "export fn consume(input:move escaping fn()->i64)->i64{return input()}"},
        {CALLBACK_MOVE_ESCAPE_SYNC, "export fn consume(input:move escaping nosuspend fn()->i64)->i64{return input()}"},
        /* Moving the error to a callback or iterator changes the interface even if the body never throws. */
        {PROBE_NEVER, "export fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_NEVER, "export fn probe(cb:fn() throws(Never)->i64,it:Iterator<i64,Never>) throws(Never)->i64{return 1}"},
        {PROBE_FUNCTION, "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Error)->i64{return 1}"},
        {PROBE_FUNCTION, "enum Failure { Bad }\n"
            "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Error)->i64{throw Failure.Bad}"},
        {PROBE_FUNCTION, "export fn probe(cb:fn()->i64,it:Iterator<i64>) throws(Never | Error)->i64{return 1}"},
        /* The private function value needs the root. The declared callback does not change. */
        {PROBE_NEVER, "var bias:i64=1\nfn read()->i64{return bias}\n"
            "export fn probe(cb:fn()->i64,it:Iterator<i64>)->i64{const local=read\nreturn bias}"},
        {PROBE_CALLBACK, "export fn probe(cb:fn() throws(Error)->i64,it:Iterator<i64>)->i64{return 1}"},
        {PROBE_ITERATOR, "export fn probe(cb:fn()->i64,it:Iterator<i64,Error>)->i64{return 1}"},
        /* Which payload an implementation erases is private. The value type,
         * callback signature and thrown bound are independent declarations. */
        {ERROR_VALUE, "export fn probe(input:Error)->Error{return input}"},
        {ERROR_VALUE, "enum Local { Bad }\nexport fn probe(input:Error)->Error{return Local.Bad}"},
        {ERROR_OPTIONAL, "export fn probe(input:Error?)->Error?{return input}"},
        {ERROR_RESULT, "export fn probe(input:Error)->Error?{return input}"},
        {ERROR_RAISED, "export fn probe(input:Error) throws(Error)->Error{throw input}"},
        {ERROR_CALLBACK, "export fn probe(input:fn(Error)->Error)->bool{return true}"},
        {ERROR_STRING, "export fn probe(input:string)->string{return input}"},
        /* Only the fixed prefix accepts argument labels. */
        {PROBE_REST, "export fn probe(head:i64,...tail:i64)->i64{return head}"},
        {PROBE_REST, "export fn probe(head:i64,...items:i64)->i64{return head}"},
        {PROBE_LABEL, "export fn probe(first:i64,...tail:i64)->i64{return first}"},
        {PROBE_ARRAY, "export fn probe(head:i64,tail:Array<i64>)->i64{return head}"},
        /* The byte pointer's access and the exported function's unsafe promise are independent. */
        {POINTER_READ, "export fn probe(input:Ptr<u8>)->bool{return true}"},
        {POINTER_READ, "fn local(input:MutPtr<u8>)->bool{return true}\n"
            "export fn probe(input:Ptr<u8>)->bool{return false}"},
        {POINTER_WRITE, "export fn probe(input:MutPtr<u8>)->bool{return true}"},
        {POINTER_WRITE, "export fn probe(input:MutPtr<u8>)->bool{unsafe{input[0]=1}\nreturn true}"},
        {POINTER_UNSAFE, "export unsafe fn probe(input:Ptr<u8>)->bool{return true}"},
        {POINTER_WRITE_FIRST, "export unsafe fn probe(a:MutPtr<u8>,b:Ptr<u8>){unsafe{a[0]=b[0]}}"},
        {POINTER_WRITE_SECOND, "export unsafe fn probe(a:Ptr<u8>,b:MutPtr<u8>){unsafe{b[0]=a[0]}}"},
        /* Access and element width belong to the signature, actual stores do not. */
        {WINDOW_READ, "export fn probe(part:Slice<u8>)->bool{return true}"},
        {WINDOW_WRITE, "export fn probe(part:MutSlice<u8>)->bool{return true}"},
        {WINDOW_WRITE, "fn local(part:MutSlice<u32>){}\n"
            "export fn probe(part:MutSlice<u8>)->bool{part[0]=42\nreturn true}"},
        {WINDOW_U32, "export fn probe(part:MutSlice<u32>)->bool{return true}"},
        {WINDOW_U64, "export fn probe(part:MutSlice<u64>)->bool{return true}"},
        {WINDOW_PTR_READ, "export fn probe(input:Ptr<u8>,part:Slice<u8>)->bool{return true}"},
        {WINDOW_PTR_WRITE, "export fn probe(input:Ptr<u8>,part:MutSlice<u8>)->bool{return true}"},
        /* Bounds and private helpers can vary with the same lending parameter. */
        {SLICE_ONLY, "export fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_ONLY, "export fn tail(part:Slice<i64>)->Slice<i64>{return part[1:]}"},
        {SLICE_ONLY, "fn helper(part:Slice<i64>)->Slice<i64>{return part[2:]}\n"
            "export fn tail(part:Slice<i64>)->Slice<i64>{return helper(part)}"},
        {SLICE_ONLY, "fn privateValue()->i64{return 1}\nexport fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_ONLY, "fn privateValue()->i64{return 2}\nexport fn tail(part:Slice<i64>)->Slice<i64>{return part}"},
        {SLICE_FIRST, "export fn tail(part:Slice<i64>,n:i64)->Slice<i64>{return part[n:]}"},
        {SLICE_SECOND, "export fn tail(n:i64,part:Slice<i64>)->Slice<i64>{return part[n:]}"},
        {SLICE_BYTES, "export fn tail(part:Slice<u8>)->Slice<u8>{return part}"},
        {SLICE_THROWING, "export fn tail(part:Slice<i64>) throws(Error)->Slice<i64>{return part}"},
        {SLICE_THROWING, "enum Failure { Empty }\n"
            "export fn tail(part:Slice<i64>) throws(Error)->Slice<i64>{"
            "if(len(part)==0){throw Failure.Empty}\nreturn part[1:]}"},
        {UNION_INPUT, "export fn probe(arg:i64 | string)->bool{return true}"},
        {UNION_INPUT, "export fn probe(arg:string | i64)->bool{return true}"},
        {UNION_INPUT, "export fn probe(arg:i64 | string | i64)->bool{return false}"},
        {UNION_NUMERIC, "export fn probe(arg:i32 | string)->bool{return true}"},
        {UNION_OPTIONAL_MEMBER, "export fn probe(arg:i64? | string)->bool{return true}"},
        {UNION_OPTIONAL, "export fn probe(arg:(i64 | string)?)->bool{return true}"},
        {UNION_RESULT, "export fn probe()->i64 | string{return 1}"},
        {UNION_RESULT, "export fn probe()->string | i64{return \"ok\"}"},
        {UNION_RESULT_NUMERIC, "export fn probe()->i32 | string{return 1}"},
        {UNION_ARRAYS, "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS, "export fn probe(arg:Array<string> | Array<i64>)->bool{return true}"},
        {UNION_ARRAYS, "fn unused(arg:Array<string>)->bool{return false}\n"
            "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS, "struct Box { n: i64 }\nfn unused(arg:i64 | Box)->bool{return true}\n"
            "export fn probe(arg:Array<i64> | Array<string>)->bool{return true}"},
        {UNION_ARRAYS_CHANGED, "export fn probe(arg:Array<bool> | Array<string>)->bool{return true}"},
        {UNION_CALLBACK, "export fn probe(arg:fn(i64 | string)->bool)->bool{return true}"},
        {UNION_CALLBACK, "export fn probe(arg:fn(string | i64)->bool)->bool{return false}"},
};

static void module_signature_inputs(const XrXirSourceRequest *request, XrModuleOverlayInput leaf,
    const char *const *order) {
    enum { COUNT = sizeof(signature_probes) / sizeof(*signature_probes) };
    const SignatureProbe *probes = signature_probes;
    XirModuleInputs seen[COUNT][3];
    for (size_t i = 0; i < COUNT; ++i) {
        char source[512];
        int n = snprintf(source, sizeof(source),
            "export fn combine(left:i64,right:i64)->i64{return left+right}\n%s\n", probes[i].source);
        CHECK(n > 0 && (size_t)n < sizeof(source));
        leaf.text = source;
        leaf.length = (size_t)n;
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, &leaf, 1, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK)
            fprintf(stderr, "signature interface %zu: %u: %s\n%s\n", i, status, diagnostic.message, source);
        XIR_OK(status);
        XrFingerprint direct = {0};
        XIR_OK(xir_source_module_interface(request, &leaf, 1, order[1], &direct, NULL));
        CHECK(!memcmp(&seen[i][1].surface, &direct, sizeof(direct)));
        if (probes[i].signature == UNION_ARRAYS_CHANGED || probes[i].signature == TAGS_UNION ||
            probes[i].signature == PAYLOAD_ARRAY || probes[i].signature == PAYLOAD_DECLARATION ||
            probes[i].signature == METHOD_LOAN || probes[i].signature == METHOD_SELF ||
            probes[i].signature == RECORD_NESTED || probes[i].signature == RECORD_INIT ||
            probes[i].signature == RECORD_INIT_WAIT || probes[i].signature == RECORD_DERIVE_PRIVATE ||
            probes[i].signature == RECORD_PRIVATE ||
            probes[i].signature == FIELD_WAIT_BOTH || probes[i].signature == FIELD_ERROR_A ||
            probes[i].signature == LOAN_ALL)
            module_input_cancellation(*request, order, seen[i], &leaf);
        for (size_t j = 0; j < i; ++j) {
            bool same = probes[i].signature == probes[j].signature;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)));
            CHECK(!memcmp(&seen[i][0], &seen[j][0], sizeof(XirModuleInputs)));
        }
    }
}

/* A checked importer must still respect pointer access and unsafe calls.
 * A rejected edit preserves the last published inputs. */
static void module_pointer_inputs(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char client[] = "import {probe} from \"./leaf\"\nfn read(input:Ptr<u8>)->bool{return probe(input)}\n";
    const char provider[] = "export fn probe(input:Ptr<u8>)->bool{return true}\n";
    const struct { const char *source; int line; const char *message; } rejected[] = {
        {"export fn probe(input:MutPtr<u8>)->bool{return true}\n", 2,
            "E0352: this value has another type than this place needs: `Ptr<u8>` instead of `MutPtr<u8>`"},
        {"export unsafe fn probe(input:Ptr<u8>)->bool{return true}\n", 2,
            "call to unsafe function 'probe' requires an unsafe block"},
        {"export fn probe(input:Ptr<u8>)->bool{unsafe{input[0]=1}\nreturn true}\n", 1,
            "readonly pointer cannot write memory"},
        {"export fn probe(input:Ptr<u8>)->bool{return input[0]==1}\n", 1,
            "raw pointer access requires unsafe"},
    };
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].source;
        edits[0].length = strlen(rejected[i].source);
        XirModuleInputs unchanged = original;
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
        CHECK(diagnostic.line == rejected[i].line && !strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(&original, &unchanged, sizeof(original)));
    }
}

static void module_mutable_slice_inputs(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char provider[] = "export fn probe(part:MutSlice<u8>)->bool{part[0]=42\nreturn true}\n";
    const char valid[] = "import {probe} from \"./leaf\"\nfn test(){\nvar data:Array<u8>=[3,7]\n"
        "var window:MutSlice<u8>=data[:]\nprint(probe(window))\nprint(data[0])\n}\ntest()\n";
    const char readonly[] = "import {probe} from \"./leaf\"\nfn test(){\nvar data:Array<u8>=[3,7]\n"
        "var window:Slice<u8>=data[:]\nprint(probe(window))\nprint(data[0])\n}\ntest()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    edits[1].text = readonly;
    edits[1].length = sizeof(readonly) - 1;
    XirModuleInputs unchanged = original;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 5 && diagnostic.column == 13 && !strcmp(diagnostic.message,
        "E0352: this value has another type than this place needs: `Slice<u8>` instead of `MutSlice<u8>`"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));
}

/* A direct importer can name a fixed parameter or supply the tail by
 * position. Spelling out the tail's local name must fail before publication. */
static void module_rest_labels(const XrXirSourceRequest *request, const char *leaf, const char *main_id) {
    const char source[] = "export fn probe(head:i64,...tail:i64)->i64{return head+len(tail)}\n";
    const char valid[] = "import {probe} from \"./leaf\"\nprint(probe(head:1))\nprint(probe(1,2))\n";
    const char invalid[] = "import {probe} from \"./leaf\"\nprint(probe(head:1,tail:2))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, source, sizeof(source) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs original;
    XIR_OK(one_module_input(request, edits, 2, main_id, &original, NULL));
    edits[1].text = invalid;
    edits[1].length = sizeof(invalid) - 1;
    XirModuleInputs unchanged = original;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && !strcmp(diagnostic.message, "E0327: rest arguments must be positional"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));

    /* A successful import can keep its inputs across this rename. An
     * invalid call still needs the current declaration for its diagnostic. */
    const char renamed[] = "export fn probe(head:i64,...items:i64)->i64{return head+len(items)}\n";
    edits[0].text = renamed;
    edits[0].length = sizeof(renamed) - 1;
    diagnostic = (XrXirSourceDiagnostic){0};
    CHECK(one_module_input(request, edits, 2, main_id, &unchanged, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && !strcmp(diagnostic.message, "E0327: unknown named argument"));
    CHECK(!memcmp(&original, &unchanged, sizeof(original)));
    edits[1].text = valid;
    edits[1].length = sizeof(valid) - 1;
    XirModuleInputs revised;
    XIR_OK(one_module_input(request, edits, 2, main_id, &revised, NULL));
    CHECK(!memcmp(&original, &revised, sizeof(original)));
}

/* A private callback can introduce a borrowed result into the type pool
 * without changing what the module's clients see. */
static void module_parameter_revisions(XrXirSourceRequest request, XrModuleOverlayInput leaf,
    const char *const *order) {
    const char aggregate[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn inspect(input:(Map<string,Array<i64>>,Map<string,Array<i64>>))->bool{return true}\n"
        "export fn count(part:Slice<u8>,next:move string,out:ref i64)->bool{return true}\n";
    const char private_edit[] =
        "fn helper(input:fn(Slice<i64>)->Slice<i64>)->bool{return true}\n"
        "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn inspect(input:(Map<string,Array<i64>>,Map<string,Array<i64>>))->bool{return true}\n"
        "export fn count(part:Slice<u8>,next:move string,out:ref i64)->bool{return false}\n";
    XirModuleInputs original[3], revised[3];
    leaf.text = aggregate;
    leaf.length = sizeof(aggregate) - 1;
    XIR_OK(xir_source_module_inputs(&request, &leaf, 1, order, 3, original, NULL));
    module_input_cancellation(request, order, original, &leaf);
    leaf.text = private_edit;
    leaf.length = sizeof(private_edit) - 1;
    XIR_OK(xir_source_module_inputs(&request, &leaf, 1, order, 3, revised, NULL));
    CHECK(memcmp(&original[1].input, &revised[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&original[1].surface, &revised[1].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&original[2], &revised[2], sizeof(XirModuleInputs)));
}

/* Evaluating an imported function needs its implementation. The adapter's
 * direct interface inputs stay equal, but its exported array length changes
 * and the next importer must observe that new signature. */
static void module_comptime_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char two[] = "export fn width()->i64{return 2}\n";
    const char three[] = "export fn width()->i64{return 3}\n";
    const char library[] = "import {width} from \"./leaf\"\n"
        "export fn pack()->[u8; comptime width()]{return [7; comptime width()]}\n"
        "export fn head(bytes:[u8; comptime width()])->u8{return bytes[0]}\n";
    const char valid[] = "import {pack, head} from \"./adapter\"\nprint(len(pack()))\nprint(head(pack()))\n";
    const char fixed[] = "import {head} from \"./adapter\"\nprint(head([7, 8]))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, two, sizeof(two) - 1},
        {*request->authority, "adapter.xr", adapter, library, sizeof(library) - 1},
        {*request->authority, "main.xr", request->entry_path, valid, sizeof(valid) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    edits[0].text = three;
    edits[0].length = sizeof(three) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));

    edits[2].text = fixed;
    edits[2].length = sizeof(fixed) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    memcpy(after, before, sizeof(before));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 2 && diagnostic.column == 12 &&
        !strcmp(diagnostic.message, "fixed array literal element count does not match its length"));
    CHECK(!memcmp(after, before, sizeof(before)));
    edits[0].text = two;
    edits[0].length = sizeof(two) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(!memcmp(&before[2], &after[2], sizeof(XirModuleInputs)));
}

/* A publicly named result carries the provider's actual enum across
 * another module. A private edit stops at the provider. */
static void module_enum_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter, const char *other, const char *other_id) {
    const char base[] = "export enum State { Ready, Empty }\n";
    const char private_edit[] = "enum Local { Idle }\nexport enum State { Ready, Empty }\n";
    const char reorder[] = "export enum State { Empty, Ready }\n";
    const char forward[] = "import {State} from \"./leaf\"\nexport fn get()->State{return State.Ready}\n";
    const char replace[] = "import {State} from \"./unsupported\"\nexport fn get()->State{return State.Ready}\n";
    const char client[] = "import {get} from \"./adapter\"\nconst state=get()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, base, sizeof(base) - 1},
        {*request->authority, "adapter.xr", adapter, forward, sizeof(forward) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    edits[0].text = private_edit;
    edits[0].length = sizeof(private_edit) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[2], &after[2], sizeof(XirModuleInputs)));
    CHECK(!memcmp(&before[0], &after[0], sizeof(XirModuleInputs)));
    edits[0].text = reorder;
    edits[0].length = sizeof(reorder) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, after, NULL));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint)));
    XrFingerprint direct;
    XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
    CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));

    const char *switched[] = {order[0], other_id, order[2]};
    edits[0] = (XrModuleOverlayInput){*request->authority, "unsupported.xr", other, base, sizeof(base) - 1};
    edits[1].text = replace;
    edits[1].length = sizeof(replace) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, switched, 3, after, NULL));
    CHECK(memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint)));
}

/* Only Failure appears in the relay's signature. Changes in a nested payload
 * still reach its client, independently of local type pool indices. */
static void module_payload_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char *providers[] = {
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { value:i64 } }\n",
        "enum Local { Idle }\nexport enum Code { Id { value:i64 } }\nexport enum Failure { Bad { codes:Array<Code> } }\n",
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { value:string } }\n",
        "export enum Failure { Bad { codes:Array<Code> } }\nexport enum Code { Id { id:i64 } }\n",
    };
    const char relay[] = "import {Failure} from \"./leaf\"\nexport fn relay() throws(Failure){}\n";
    const char client[] = "import {relay} from \"./adapter\"\ntry! relay()\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "payload interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            bool same = i == 1;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
            CHECK(!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)));
        }
    }
    const struct { const char *provider, *message; } rejected[] = {
        {"export enum Failure { Bad { check:nosuspend fn(i64)->bool } }\n"
         "export fn wrap(input:Task<i64,Failure>)->bool{return true}\n",
         "E0358: a Task error must be Sendable: in field `check` of `Failure`, "
         "`fn(i64) -> bool` is a function value, which is not Sendable"},
        {"export enum Failure { Bad { codes:Array<i64> } }\n"
         "export fn get(f:Failure)->Failure{return f}\n",
         "E0383: `f` is only borrowed here, so it cannot be returned; return a `copy`, "
         "or take the parameter over with `move`"},
    };
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].provider;
        edits[0].length = strlen(rejected[i].provider);
        XirModuleInputs preserved[3];
        memcpy(preserved, seen[0], sizeof(preserved));
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xir_source_module_inputs(request, edits, 3, order, 3, preserved, &diagnostic) == XR_XIR_BAD_TYPE);
        CHECK(!strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(preserved, seen[0], sizeof(preserved)));
    }
    puts("Enum payload changes reach the declared error of a relay and its client");
}

static void module_method_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char *providers[] = {
        "export enum State { Ready\ncode(n:i64)->i64{return n} }\n",
        "export enum State { Ready\ncode(n:i64)->i64{return n+1} }\n",
        "export enum State { Ready\ncode(other:i64)->i64{return other} }\n",
        "export enum State { Ready\ncode(n:i64)->i64{Task.yieldNow()\nreturn n} }\n",
    };
    const char relay[] = "import {State} from \"./leaf\"\nexport fn get()->State{return State.Ready}\n"
        "export fn read()->i64{return State.Ready.code(7)}\n";
    const char client[] = "import {get,read} from \"./adapter\"\nconst state=get()\nprint(read())\n";
    const char value_only[] = "import {get} from \"./adapter\"\nconst state=get()\n";
    const char invalid[] = "import {get} from \"./adapter\"\nprint(get().code(7))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3], value_before[3], value_after[3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "method interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));
        edits[2].text = value_only;
        edits[2].length = sizeof(value_only) - 1;
        XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, value_after, NULL));
        edits[2].text = client;
        edits[2].length = sizeof(client) - 1;
        if (!i) {
            memcpy(before, after, sizeof(before));
            memcpy(value_before, value_after, sizeof(value_before));
            continue;
        }
        /* A label change reaches importers of State, but a module that
         * receives only the value may not call its methods. A wait reaches
         * the client's initializer only when it actually calls read. */
        CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
        CHECK((!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint))) == (i == 1));
        CHECK((!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint))) == (i == 1));
        CHECK((!memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint))) == (i != 3));
        CHECK((!memcmp(&value_before[0].input, &value_after[0].input, sizeof(XrFingerprint))) == (i != 3));
        CHECK(!memcmp(&value_before[0].surface, &value_after[0].surface, sizeof(XrFingerprint)));
    }
    edits[2].text = invalid;
    edits[2].length = sizeof(invalid) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    memcpy(after, before, sizeof(before));
    XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
    CHECK(status == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message, "method requires importing the module that declares its receiver type"));
    CHECK(!memcmp(before, after, sizeof(before)));
    puts("Enum method labels and suspension contracts reach exactly their importers");
}

static void module_struct_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, REORDER, LABEL, WAIT, FIELD };
    const char *providers[] = {
        "export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { value:i64 }\n",
        "export struct Item { value:i64 }\nexport struct Box { item:Item\ninit(v:Item){this.item=v} }\n",
        "export struct Box { item:Item\ninit(n:Item){this.item=n} }\nexport struct Item { value:i64 }\n",
        "export struct Box { item:Item\ninit(v:Item){Task.yieldNow()\nthis.item=v} }\nexport struct Item { value:i64 }\n",
        "export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { const value:i64 }\n",
    };
    const char relay[] = "import {Box,Item} from \"./leaf\"\nexport fn make()->Box{return Box(Item())}\n";
    const char client[] = "import {make} from \"./adapter\"\nconst p=make()\nprint(p.item.value)\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "struct interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &after[2].surface, sizeof(direct)));
        if (i == BASE) { memcpy(before, after, sizeof(before)); continue; }
        /* The client sees the nested field and the wait in make, but cannot
         * call the constructor by obtaining a value from the relay. */
        CHECK(memcmp(&before[1].input, &after[1].input, sizeof(XrFingerprint)));
        CHECK((!memcmp(&before[1].surface, &after[1].surface, sizeof(XrFingerprint))) == (i == REORDER));
        CHECK((!memcmp(&before[2].input, &after[2].input, sizeof(XrFingerprint))) == (i == REORDER));
        CHECK((!memcmp(&before[2].surface, &after[2].surface, sizeof(XrFingerprint))) == (i != WAIT && i != FIELD));
        CHECK((!memcmp(&before[0].input, &after[0].input, sizeof(XrFingerprint))) == (i == REORDER || i == LABEL));
        CHECK((!memcmp(&before[0].surface, &after[0].surface, sizeof(XrFingerprint))) == (i != WAIT));
    }
    const struct { const char *provider, *relay, *message; } rejected[] = {
        {"export struct Box { item:Item\ninit(v:Item){this.item=v} }\nexport struct Item { private value:i64 }\n",
            relay, "E0377: field 'value' is private: only 'Item' itself can use it"},
        {"export struct Box { item:Item\nprivate init(v:Item){this.item=v} }\nexport struct Item { value:i64 }\n",
            relay, "E0377: this constructor is private to its class"},
        {providers[BASE], "import {Box,Item} from \"./leaf\"\nexport fn make()->Box{return Box{item:Item()}}\n",
            "a struct with `init` can only be written as a literal in its own module"},
    };
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].provider;
        edits[0].length = strlen(rejected[i].provider);
        edits[1].text = rejected[i].relay;
        edits[1].length = strlen(rejected[i].relay);
        XrXirSourceDiagnostic diagnostic = {0};
        memcpy(after, before, sizeof(before));
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic);
        if (status != XR_XIR_BAD_TYPE || strcmp(diagnostic.message, rejected[i].message))
            fprintf(stderr, "struct access %zu: %u: %s\n", i, status, diagnostic.message);
        CHECK(status == XR_XIR_BAD_TYPE && !strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(before, after, sizeof(before)));
    }
    puts("Struct fields, constructors and receiver authority follow checked declarations");
}

static void module_field_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, BODY, SUPPLIED, OMITTED };
    const char *providers[] = {
        "export struct Box { x:i64=1; y:i64=2 }\n",
        "fn body()->i64{return 3}\nexport struct Box { x:i64=body(); y:i64=2 }\n",
        "fn body()->i64{Task.yieldNow()\nreturn 3}\nexport struct Box { x:i64=1; y:i64=body() }\n",
        "fn body()->i64{Task.yieldNow()\nreturn 3}\nexport struct Box { x:i64=body(); y:i64=2 }\n",
    };
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->Box{return Box{y:7}}\n";
    const char client[] = "import {make} from \"./adapter\"\nconst p=make()\nprint(p.x)\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "field interface %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        /* Both waits change the provider's contract. Only x is omitted
         * by make, so the default for y cannot suspend this client. */
        for (size_t j = 0; j < i; ++j) {
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == (i == BODY));
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == (i == BODY));
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == (i != OMITTED));
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == (i != OMITTED));
            CHECK((!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint))) == (i != OMITTED));
        }
    }
    const char supplied_error[] = "enum Failure { Bad }\nfn fail() throws(Error)->i64{throw Failure.Bad}\n"
        "export struct Box { x:i64=1; y:i64=fail() }\n";
    const struct { const char *text, *message; } rejected[] = {
        {"enum Failure { Bad }\nfn fail() throws(Error)->i64{throw Failure.Bad}\n"
            "export struct Box { x:i64=fail(); y:i64=2 }\n",
            "E0331: escaping error exceeds the declared throws type; catch it or declare throws (uncovered: `Error`)"},
        {"export struct Box { x:i64; y:i64=2 }\n",
            "E0381: this literal must also give the fields that have no default value"},
    };
    edits[0].text = supplied_error;
    edits[0].length = sizeof(supplied_error) - 1;
    XirModuleInputs out[3], saved[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, out, NULL));
    CHECK(memcmp(&seen[BASE][2].input, &out[2].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&seen[BASE][2].surface, &out[2].surface, sizeof(XrFingerprint)));
    CHECK(!memcmp(&seen[SUPPLIED][0], &out[0], sizeof(XirModuleInputs)));
    memcpy(saved, out, sizeof(saved));
    for (size_t i = 0; i < sizeof(rejected)/sizeof(*rejected); ++i) {
        edits[0].text = rejected[i].text;
        edits[0].length = strlen(rejected[i].text);
        XrXirSourceDiagnostic diagnostic = {0};
        CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == XR_XIR_BAD_TYPE);
        if (strcmp(diagnostic.message, rejected[i].message))
            fprintf(stderr, "field error %zu: %s\n", i, diagnostic.message);
        CHECK(!strcmp(diagnostic.message, rejected[i].message));
        CHECK(!memcmp(saved, out, sizeof(out)));
    }
    puts("Only omitted field defaults pass their suspension and error obligations to the caller");
}

/* A hidden field prevents a foreign literal, even when another field is
 * public. The implicit constructor can still run both initializers. */
static void module_restricted_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const struct { bool waits; const char *source; } providers[] = {
        {false, "export struct Box { x:i64; private y:i64 }\n"},
        {false, "export struct Box { x:i64=3; private y:i64=4 }\n"},
        {true, "fn pause()->i64{Task.yieldNow()\nreturn 1}\nexport struct Box { x:i64=pause(); private y:i64 }\n"},
        {true, "fn pause()->i64{Task.yieldNow()\nreturn 2}\nexport struct Box { x:i64; private y:i64=pause() }\n"},
    };
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->i64{return Box().x}\n";
    const char client[] = "import {make} from \"./adapter\"\nprint(make())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers)/sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers)/sizeof(*providers); ++i) {
        edits[0].text = providers[i].source;
        edits[0].length = strlen(edits[0].text);
        XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, seen[i], NULL));
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[1], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            bool same = providers[i].waits == providers[j].waits;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == same);
        }
    }
    const char invalid[] = "import {Box} from \"./leaf\"\nexport fn make()->i64{return Box{x:1}.x}\n";
    edits[1].text = invalid;
    edits[1].length = sizeof(invalid) - 1;
    XirModuleInputs output[3];
    memcpy(output, seen[0], sizeof(output));
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, output, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message, "E0381: this literal must also give the fields that have no default value"));
    CHECK(!memcmp(output, seen[0], sizeof(output)));
    puts("Restricted literals expose only the effects of accessible constructors");
}

/* A caller can encode the result without importing its type. The relay
 * must therefore carry the declaration's JSON policy in its signature. */
static void module_json_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char record[] = "@derive(JSON)\nexport struct Box { value:i64=42; private hidden:i64=13 }\n";
    const char relay[] = "import {Box} from \"./leaf\"\nexport fn make()->Box{return Box()}\n";
    const char client[] = "import {make} from \"./adapter\"\nprint(make().value)\n";
    const char encode[] = "import {make} from \"./adapter\"\nprint(try! JSON.stringify(make()))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, record, sizeof(record) - 1},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs derived[3], plain[3], out[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, derived, NULL));
    edits[2].text = encode;
    edits[2].length = sizeof(encode) - 1;
    /* JSON.stringify imports the standard library's encoder. The script
     * interface is available, but its complete dependencies are not. */
    for (size_t i = 0; i < 3; ++i) {
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[i], &direct, NULL));
        if (i) CHECK(!memcmp(&direct, &derived[i].surface, sizeof(direct)));
    }
    XIR_OK(xir_source_module_inputs(request, edits, 3, order + 1, 2, out + 1, NULL));
    CHECK(!memcmp(&derived[1], &out[1], 2 * sizeof(XirModuleInputs)));
    memcpy(out, derived, sizeof(out));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(out, derived, sizeof(out)));
    edits[0].text = strchr(record, '\n') + 1;
    edits[0].length = strlen(edits[0].text);
    XrXirSourceDiagnostic checked = {0}, diagnostic = {0};
    XrXirSourceResult result = {0};
    CHECK(xr_xir_compile_source_check_overlay(request, edits, 3, &result, &checked, NULL) == XR_XIR_UNSUPPORTED);
    xr_xir_compile_source_result_free(&result);
    CHECK(!strcmp(checked.message, "E0358: this type argument does not satisfy the constraint of its parameter: "
        "JSON encoding of private fields requires @derive(JSON)"));
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == checked.status);
    CHECK(diagnostic.line == checked.line && !strcmp(diagnostic.message, checked.message));
    CHECK(!memcmp(out, derived, sizeof(out)));
    edits[2].text = client;
    edits[2].length = sizeof(client) - 1;
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, plain, NULL));
    CHECK(memcmp(&derived[1].surface, &plain[1].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[2].input, &plain[2].input, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[2].surface, &plain[2].surface, sizeof(XrFingerprint)));
    CHECK(memcmp(&derived[0].input, &plain[0].input, sizeof(XrFingerprint)));
    CHECK(!memcmp(&derived[0].surface, &plain[0].surface, sizeof(XrFingerprint)));
}

/* The relay starts at an array in the middle of the recursive group.
 * Reordering definitions cannot pick a different root for a fingerprint. */
static void module_recursive_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    static const struct { const char *source; unsigned shape, reachable; } cases[] = {
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node> }\n", 0, 0},
        {"struct Local { n:i64 }\nexport struct Link { prev:Array<Node> }\n"
            "export struct Node { next:Array<Link> }\n", 0, 0},
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node>; n:i64 }\n", 1, 1},
        {"export struct Node { next:Array<Link> }\nexport struct Link { prev:Array<Node?> }\n", 2, 2},
        {"export struct Node { next:Array<Node> }\nexport struct Link { prev:Array<Link> }\n", 3, 3},
        {"export struct Link { prev:Array<Link>; n:i64 }\nexport struct Node { next:Array<Node> }\n", 4, 3},
        {"export struct Node { next:Array<Link> }\n"
            "export struct Link { prev:Array<Array<Link>>; child:Array<Node> }\n", 5, 4},
        {"export struct Link { prev:Array<Array<Link>>; child:Array<Node> }\n"
            "export struct Node { next:Array<Link> }\n", 5, 4},
        /* Node reuses the nested array in Link's cycle. Another user of
         * that array cannot make its own fields reachable from Node. */
        {"export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>> }\n", 6, 5},
        {"export struct Link { prev:Array<Array<Link?>> }\n"
            "export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n", 6, 5},
        {"export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>>; n:i64 }\n", 7, 6},
        {"export struct Other { via:Array<Array<Link?>> }\n"
            "export struct Node { next:Array<Node>; via:Array<Array<Link?>> }\n"
            "export struct Link { prev:Array<Array<Link?>> }\n", 8, 5},
        {"export struct Node { next:Array<Link> }\n@derive(JSON)\nexport struct Link { prev:Array<Node> }\n", 9, 7},
        {"export struct Node { next:Array<Node> }\n@derive(JSON)\nexport struct Link { prev:Array<Link> }\n", 10, 3},
    };
    const char relay[] = "import {Node} from \"./leaf\"\n"
        "export fn echo(t:Array<Node>)->Array<Node>{return copy t}\n";
    const char client[] = "import {echo} from \"./adapter\"\nprint(len(echo([])))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    enum { COUNT = sizeof(cases) / sizeof(*cases) };
    XirModuleInputs seen[COUNT][3];
    for (size_t i = 0; i < COUNT; ++i) {
        edits[0].text = cases[i].source;
        edits[0].length = strlen(edits[0].text);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "recursive %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[2], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][2].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            const bool same = cases[i].shape == cases[j].shape;
            const bool reachable = cases[i].reachable == cases[j].reachable;
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint))) == reachable);
            CHECK((!memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint))) == reachable);
            CHECK(!memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)));
        }
    }
    puts("Only reachable recursive declarations contribute to a signature");
}

static void module_argument_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { BASE, BODY, REQUIRED, SUPPLIED, OMITTED, OMITTED_BODY, THROWS };
    const char *providers[] = {
        "export fn add(x:i64=1,y:i64=2)->i64{return x+y}\n",
        "fn f(a:i64=3)->i64{return a}\nexport fn add(x:i64=f(),y:i64=4)->i64{return x+y}\n",
        "export fn add(x:i64,y:i64=2)->i64{return x+y}\n",
        "fn f()->i64{Task.yieldNow()\nreturn 1}\nexport fn add(x:i64=f(),y:i64=2)->i64{return x+y}\n",
        "fn f()->i64{Task.yieldNow()\nreturn 2}\nexport fn add(x:i64=1,y:i64=f())->i64{return x+y}\n",
        "fn wait(n:i64=5)->i64{Task.yieldNow()\nreturn n}\nexport fn add(x:i64=5,y:i64=wait())->i64{return x+y}\n",
        ("enum Failure { Bad }\nfn f() throws(Error)->i64{throw Failure.Bad}\n"
         "export fn add(x:i64=f(),y:i64=2)->i64{return x+y}\n"),
    };
    const char relay[] = "import {add} from \"./leaf\"\nexport fn call()->i64{return add(7)}\n";
    const char client[] = "import {call} from \"./adapter\"\nprint(call())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs seen[sizeof(providers) / sizeof(*providers)][3];
    for (size_t i = 0; i < sizeof(providers) / sizeof(*providers); ++i) {
        edits[0].text = providers[i];
        edits[0].length = strlen(providers[i]);
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "parameter defaults %zu: %u: %s\n", i, status, diagnostic.message);
        XIR_OK(status);
        XrFingerprint direct;
        XIR_OK(xir_source_module_interface(request, edits, 3, order[1], &direct, NULL));
        CHECK(!memcmp(&direct, &seen[i][1].surface, sizeof(direct)));
        for (size_t j = 0; j < i; ++j) {
            /* The first argument is always supplied. Only the second
             * default's wait can change the relay's suspension contract. */
            const bool same = (i == BODY && j == BASE) || (i == OMITTED_BODY && j == OMITTED);
            const bool propagates = (i == OMITTED || i == OMITTED_BODY) != (j == OMITTED || j == OMITTED_BODY);
            CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
            CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
            CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
            CHECK((memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)) != 0) == propagates);
            CHECK((memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint)) != 0) == propagates);
            CHECK((memcmp(&seen[i][0].surface, &seen[j][0].surface, sizeof(XrFingerprint)) != 0) == propagates);
        }
    }
    const char omitted_error[] = "import {add} from \"./leaf\"\nexport fn call()->i64{return add()}\n";
    edits[0].text = providers[THROWS];
    edits[0].length = strlen(providers[THROWS]);
    edits[1].text = omitted_error;
    edits[1].length = sizeof(omitted_error) - 1;
    XirModuleInputs out[3];
    memcpy(out, seen[THROWS], sizeof(out));
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, out, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(!strcmp(diagnostic.message,
        "E0331: escaping error exceeds the declared throws type; catch it or declare throws (uncovered: `Error`)"));
    CHECK(!memcmp(out, seen[THROWS], sizeof(out)));
    puts("Default argument effects belong to the omitted parameter and its callers");
}

/* Choosing a callback and invoking it are separate operations. An opaque
 * function result keeps the suspension bound of its declared signature. */
static void module_default_callback_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    enum { CHOOSE = 1, INVOKE = 2 };
    static const struct { const char *code, *expression; unsigned waits; } cases[] = {
        {"fn f()->i64{return 1}", "f", 0},
        {"fn answer()->i64{return 2}", "answer", 0},
        {"fn f()->i64{Task.yieldNow();return 3}", "f", INVOKE},
        {"fn f()->i64{return 4}\nfn pick()->bool{Task.yieldNow();return true}", "pick() ? f : other", CHOOSE},
        {"fn f()->i64{Task.yieldNow();return 5}\nfn pick()->bool{Task.yieldNow();return true}",
            "pick() ? f : other", CHOOSE | INVOKE},
        {"fn f()->i64{return 6}\nfn fixed()->fn()->i64{return f}", "fixed()", INVOKE},
        {"fn f()->i64{return 7}", "true ? f : other", 0},
        {"fn f()->i64{Task.yieldNow();return 8}", "true ? other : f", INVOKE},
        {"fn f()->i64{return 1}\nfn pick()->bool{return true}", "(comptime pick()) ? f : other", 0},
        {"fn f()->i64{Task.yieldNow();return 3}\nfn pick()->bool{return true}",
            "(comptime pick()) ? other : f", INVOKE},
    };
    const char *relay[] = {
        "import {value} from \"./leaf\"\nexport fn call()->i64{return value()}\n",
        "import {value} from \"./leaf\"\nfn given()->i64{return 42}\nexport fn call()->i64{return value(given)}\n",
    };
    const char client[] = "import {call} from \"./adapter\"\nprint(call())\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, NULL, 0},
        {*request->authority, "adapter.xr", adapter, NULL, 0},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    enum { COUNT = sizeof(cases) / sizeof(*cases) };
    XirModuleInputs seen[COUNT][3];
    for (unsigned supplied = 0; supplied < 2; ++supplied) {
        edits[1].text = relay[supplied];
        edits[1].length = strlen(edits[1].text);
        for (unsigned i = 0; i < COUNT; ++i) {
            char source[512];
            int length = snprintf(source, sizeof(source), "fn other()->i64{return 9}\n%s\n"
                "export fn value(cb:fn()->i64=%s)->i64{return cb()}\n", cases[i].code, cases[i].expression);
            CHECK(length > 0 && (size_t)length < sizeof(source));
            edits[0].text = source;
            edits[0].length = (size_t)length;
            XrXirSourceDiagnostic diagnostic = {0};
            XrXirStatus status = xir_source_module_inputs(request, edits, 3, order, 3, seen[i], &diagnostic);
            if (status != XR_XIR_OK)
                fprintf(stderr, "callback default %u: %u: %s\n", i, status, diagnostic.message);
            XIR_OK(status);
            for (unsigned j = 0; j < i; ++j) {
                bool same = cases[i].waits == cases[j].waits;
                bool propagates = !supplied && (!cases[i].waits != !cases[j].waits);
                CHECK(memcmp(&seen[i][1].input, &seen[j][1].input, sizeof(XrFingerprint)));
                CHECK((!memcmp(&seen[i][1].surface, &seen[j][1].surface, sizeof(XrFingerprint))) == same);
                CHECK((!memcmp(&seen[i][2].input, &seen[j][2].input, sizeof(XrFingerprint))) == same);
                CHECK((memcmp(&seen[i][2].surface, &seen[j][2].surface, sizeof(XrFingerprint)) != 0) == propagates);
                CHECK((memcmp(&seen[i][0].input, &seen[j][0].input, sizeof(XrFingerprint)) != 0) == propagates);
            }
        }
    }
    /* A fixed argument uses the written bound even for a synchronous
     * function reference. Its implementation cannot narrow that bound. */
    static const char *const qualifiers[] = {"escaping", "sendable", "main", "pinned"};
    edits[1].text = relay[0];
    edits[1].length = strlen(edits[1].text);
    for (size_t q = 0; q < sizeof(qualifiers) / sizeof(*qualifiers); ++q) {
        for (unsigned wait = 0; wait < 2; ++wait) {
            char source[256];
            int length = snprintf(source, sizeof(source), "fn f()->i64{%sreturn 1}\n"
                "export fn value(cb:%s fn()->i64=f)->i64{return cb()}\n",
                wait ? "Task.yieldNow();" : "", qualifiers[q]);
            CHECK(length > 0 && (size_t)length < sizeof(source));
            edits[0].text = source;
            edits[0].length = (size_t)length;
            XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, seen[wait], NULL));
        }
        CHECK(memcmp(&seen[0][1].input, &seen[1][1].input, sizeof(XrFingerprint)));
        CHECK(!memcmp(&seen[0][1].surface, &seen[1][1].surface, sizeof(XrFingerprint)));
        CHECK(!memcmp(&seen[0][2], &seen[1][2], sizeof(XirModuleInputs)));
        CHECK(!memcmp(&seen[0][0], &seen[1][0], sizeof(XirModuleInputs)));
    }
    puts("A default callback carries separate evaluation and invocation contracts");
}

static void module_callback_loan_inputs(const XrXirSourceRequest *request, const char *const *order,
    const char *leaf, const char *adapter) {
    const char provider[] = "export fn invoke(part:Slice<i64>,cb:nosuspend fn()->i64)->i64{return cb()+part[0]}\n";
    const char relay[] = "import {invoke} from \"./leaf\"\n"
        "export fn relay(cb:nosuspend fn()->i64,part:Slice<i64>)->i64{return invoke(part,cb)}\n";
    const char client[] = "import {relay} from \"./adapter\"\nvar values=[1,2,3]\nvar other=[4,5,6]\n"
        "nosuspend fn change()->i64{values[0]=9;return 30}\nprint(relay(change,other[0:2]))\n";
    const char conflict[] = "import {relay} from \"./adapter\"\nvar values=[1,2,3]\nvar other=[4,5,6]\n"
        "nosuspend fn change()->i64{values[0]=9;return 30}\nprint(relay(change,values[0:2]))\n";
    XrModuleOverlayInput edits[] = {
        {*request->authority, "leaf.xr", leaf, provider, sizeof(provider) - 1},
        {*request->authority, "adapter.xr", adapter, relay, sizeof(relay) - 1},
        {*request->authority, "main.xr", request->entry_path, client, sizeof(client) - 1},
    };
    XirModuleInputs before[3], after[3];
    XIR_OK(xir_source_module_inputs(request, edits, 3, order, 3, before, NULL));
    memcpy(after, before, sizeof(before));
    edits[2].text = conflict;
    edits[2].length = sizeof(conflict) - 1;
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xir_source_module_inputs(request, edits, 3, order, 3, after, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(diagnostic.line == 5 && diagnostic.column == 1 &&
        !strcmp(diagnostic.message, "E0382: the Slice of the module variable `values` conflicts with the call of "
            "`relay`, which changes it in `change`"));
    CHECK(!memcmp(before, after, sizeof(before)));
}

static void module_interface_fingerprints(const char *stdlib_path) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {.limits = xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrOsIoPolicy policy = xr_compile_io_policy(context.resources);
    char *fixtures = NULL, *root = NULL, *entry = NULL, *leaf = NULL, *unsupported = NULL;
    CHECK(xr_path_join_owned(&policy, stdlib_path, "../tests/lir/programs/h6-module-interface", &fixtures) == XR_OS_IO_OK);
    CHECK(xr_realpath_owned(&policy, fixtures, &root) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, root, "main.xr", &entry) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, root, "leaf.xr", &leaf) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, root, "unsupported.xr", &unsupported) == XR_OS_IO_OK);
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, root};
    XrXirSourceRequest request = {.session = session, .entry_path = entry, .authority = &authority,
        .context = &context, .stdlib_path = stdlib_path, .linkage_kind = XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
    char *leaf_id = NULL, *adapter_id = NULL, *unsupported_id = NULL, *missing_id = NULL;
    CHECK(xr_compile_module_identity_from_logical(context.resources, &authority, "leaf.xr", &leaf_id) == XR_MODULE_OK);
    CHECK(xr_compile_module_identity_from_logical(context.resources, &authority, "adapter.xr", &adapter_id) == XR_MODULE_OK);
    CHECK(xr_compile_module_identity_from_logical(context.resources, &authority, "unsupported.xr", &unsupported_id) == XR_MODULE_OK);
    CHECK(xr_compile_module_identity_from_logical(context.resources, &authority, "missing.xr", &missing_id) == XR_MODULE_OK);

    XrFingerprint original = {0}, adapter = {0};
    CHECK(xir_source_module_interface(&request, NULL, 0, NULL, &original, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_source_module_interface(&request, NULL, 0, "", &original, NULL) == XR_XIR_BAD_STRUCTURE);
    XIR_OK(xir_source_module_interface(&request, NULL, 0, leaf_id, &original, NULL));
    XIR_OK(xir_source_module_interface(&request, NULL, 0, adapter_id, &adapter, NULL));
    CHECK(memcmp(original.bytes, adapter.bytes, sizeof(original.bytes)) != 0);
    char *main_id = NULL;
    CHECK(xr_compile_module_identity_from_logical(context.resources, &authority, "main.xr", &main_id) == XR_MODULE_OK);
    XirModuleInputs leaf_inputs, adapter_inputs, main_inputs;
    XIR_OK(one_module_input(&request, NULL, 0, leaf_id, &leaf_inputs, NULL));
    XIR_OK(one_module_input(&request, NULL, 0, adapter_id, &adapter_inputs, NULL));
    XIR_OK(one_module_input(&request, NULL, 0, main_id, &main_inputs, NULL));
    CHECK(!memcmp(&leaf_inputs.surface, &original, sizeof(original)));
    CHECK(!memcmp(&adapter_inputs.surface, &adapter, sizeof(adapter)));
    const char *order[] = {main_id, leaf_id, adapter_id};
    XirModuleInputs group[3] = {0};
    const XirModuleInputs expected[] = {main_inputs, leaf_inputs, adapter_inputs};
    XIR_OK(xir_source_module_inputs(&request, NULL, 0, order, 3, group, NULL));
    CHECK(!memcmp(group, expected, sizeof(group)));
    XirModuleInputs sentinel[3];
    memset(sentinel, 0xa5, sizeof(sentinel));
    memcpy(group, sentinel, sizeof(group));
    CHECK(xir_source_module_inputs(&request, NULL, 0, order, 0, group, NULL) == XR_XIR_BAD_STRUCTURE);
    order[2] = leaf_id;
    CHECK(xir_source_module_inputs(&request, NULL, 0, order, 3, group, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(!memcmp(group, sentinel, sizeof(group)));
    order[2] = missing_id;
    CHECK(xir_source_module_inputs(&request, NULL, 0, order, 3, group, NULL) == XR_XIR_UNRESOLVED);
    CHECK(!memcmp(group, sentinel, sizeof(group)));
    order[2] = adapter_id;
    module_input_cancellation(request, order, expected, NULL);
    module_parameter_revisions(request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0}, order);
    module_signature_inputs(&request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0}, order);
    module_pointer_inputs(&request, leaf, main_id);
    module_mutable_slice_inputs(&request, leaf, main_id);
    module_rest_labels(&request, leaf, main_id);
    char *adapter_path = NULL;
    CHECK(xr_path_join_owned(&policy, root, "adapter.xr", &adapter_path) == XR_OS_IO_OK);
    module_enum_inputs(&request, order, leaf, adapter_path, unsupported, unsupported_id);
    module_payload_inputs(&request, order, leaf, adapter_path);
    module_method_inputs(&request, order, leaf, adapter_path);
    module_struct_inputs(&request, order, leaf, adapter_path);
    module_field_inputs(&request, order, leaf, adapter_path);
    module_restricted_inputs(&request, order, leaf, adapter_path);
    module_json_inputs(&request, order, leaf, adapter_path);
    module_recursive_inputs(&request, order, leaf, adapter_path);
    module_argument_inputs(&request, order, leaf, adapter_path);
    module_default_callback_inputs(&request, order, leaf, adapter_path);
    module_callback_loan_inputs(&request, order, leaf, adapter_path);
    module_comptime_inputs(&request, order, leaf, adapter_path);
    module_forwarded_waits(&request, order, leaf, adapter_path);
    module_moved_callback_inputs(&request, order, leaf, adapter_path);
    xr_compile_resources_free(adapter_path);
    module_scalar_inputs(&request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0},
        leaf_id, adapter_id, adapter_inputs);
    module_container_inputs(&request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0},
        leaf_id, adapter_id);
    module_suspend_inputs(&request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0},
        adapter_id, main_id);
    module_callback_inputs(&request, (XrModuleOverlayInput){authority, "leaf.xr", leaf, NULL, 0},
        leaf_id, adapter_id);
    module_returned_slice_inputs(&request, leaf, leaf_id, main_id);
    module_interface_revisions(request, leaf, order, expected);
    XirModuleInputs changed;
    XrFingerprint direct = {0};
    XrFingerprint preserved = original;
    changed = main_inputs;
    CHECK(one_module_input(&request, NULL, 0, missing_id, &changed, NULL) == XR_XIR_UNRESOLVED);
    CHECK(!memcmp(&main_inputs, &changed, sizeof(changed)));
    const char unrelated_export[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn other()->string{return \"text\"}\n";
    XrModuleOverlayInput text_edit = {authority, "leaf.xr", leaf, unrelated_export, sizeof(unrelated_export) - 1};
    XirModuleInputs text_before[3], text_after[3];
    XIR_OK(xir_source_module_inputs(&request, &text_edit, 1, order, 3, text_before, NULL));
    const char text_revision[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn other()->string{return \"replacement\"}\n";
    text_edit.text = text_revision;
    text_edit.length = sizeof(text_revision) - 1;
    XIR_OK(xir_source_module_inputs(&request, &text_edit, 1, order, 3, text_after, NULL));
    for (size_t i = 0; i < 3; ++i) {
        CHECK(!memcmp(&text_before[i].surface, &text_after[i].surface, sizeof(XrFingerprint)));
        CHECK((memcmp(&text_before[i].input, &text_after[i].input, sizeof(XrFingerprint)) != 0)
            == (strcmp(order[i], leaf_id) == 0));
    }
    /* A value default is part of the declaration. A sibling that requires
     * a private error type must still prevent partial publication. */
    const char with_default[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn other()->string{return \"text\"}\n"
        "export fn additional(arg:string=\"a\")->string{return arg}\n";
    XrModuleOverlayInput complete = {authority, "leaf.xr", leaf, with_default, sizeof(with_default) - 1};
    XIR_OK(xir_source_module_inputs(&request, &complete, 1, order, 3, group, NULL));
    CHECK(!memcmp(&adapter, &group[2].surface, sizeof(adapter)));
    CHECK(memcmp(&adapter_inputs.input, &group[2].input, sizeof(group[2].input)));
    module_input_cancellation(request, order, group, &complete);
    const char private_error[] = "export fn combine(left:i64,right:i64)->i64{return left+right}\n"
        "export fn other()->string{return \"text\"}\n"
        "enum Failure { Bad }\nfn fail() throws(Failure)->string{throw Failure.Bad}\n"
        "export fn additional(arg:string=fail())->string{return arg}\n";
    XrModuleOverlayInput incomplete = {authority, "leaf.xr", leaf, private_error, sizeof(private_error) - 1};
    changed = main_inputs;
    XIR_OK(xir_source_module_interface(&request, &incomplete, 1, adapter_id, &direct, NULL));
    CHECK(!memcmp(&adapter, &direct, sizeof(adapter)));
    CHECK(one_module_input(&request, &incomplete, 1, adapter_id, &changed, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(&main_inputs, &changed, sizeof(changed)));
    XIR_OK(one_module_input(&request, &incomplete, 1, main_id, &changed, NULL));
    CHECK(!memcmp(&main_inputs, &changed, sizeof(changed)));
    const char second_import[] = "import {apply} from \"./adapter\"\n"
        "import {combine} from \"./leaf\"\nprint(apply(combine(20,20)))\n";
    const XrModuleOverlayInput rejected_pair[] = {
        {authority, "main.xr", entry, second_import, sizeof(second_import) - 1}, incomplete
    };
    memcpy(group, sentinel, sizeof(group));
    CHECK(xir_source_module_inputs(&request, rejected_pair, 2, order, 3, group, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(group, sentinel, sizeof(group)));
    changed = leaf_inputs;
    CHECK(one_module_input(&request, rejected_pair, 2, main_id, &changed, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(&leaf_inputs, &changed, sizeof(changed)));
    CHECK(xir_source_module_interface(&request, NULL, 0, missing_id, &preserved, NULL) == XR_XIR_UNRESOLVED);
    CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));
    const XrXirTarget host = request.target;
    request.target.os = host.os == XR_TARGET_QUERY_VALUE_OS_WINDOWS ?
        XR_TARGET_QUERY_VALUE_OS_LINUX : XR_TARGET_QUERY_VALUE_OS_WINDOWS;
    CHECK(xir_source_module_interface(&request, NULL, 0, leaf_id, &preserved, NULL) == XR_XIR_UNSUPPORTED);
    CHECK(!memcmp(original.bytes, preserved.bytes, sizeof(original.bytes)));
    request.target = host;
    module_interface_unsupported(request, unsupported, unsupported_id, leaf, original);
    xr_compile_session_free(session);
    xr_compile_resources_free(missing_id);
    xr_compile_resources_free(main_id);
    xr_compile_resources_free(unsupported_id);
    xr_compile_resources_free(adapter_id);
    xr_compile_resources_free(leaf_id);
    xr_compile_resources_free(unsupported);
    xr_compile_resources_free(leaf);
    xr_compile_resources_free(entry);
    xr_compile_resources_free(root);
    xr_compile_resources_free(fixtures);
    xr_compile_resources_release(context.resources);
    puts("Scalar interface fingerprints preserve body edits and reject incomplete exports");
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    source_target_admission();
    scalar_input_facts();
    literal_output_source_facts();
    builtin_loader_identity();
    checked_boolean_opcodes();
    integer_parse_checked_roundtrip();
    specialization_origins();
    lowered_origin_rejected();
    evaluation_origin_rejected();
    class_cycle_facts();
    class_family_cycle_facts();
    callback_cycle_facts(argv[1]);
    module_interface_fingerprints(argv[1]);
    return 0;
}
