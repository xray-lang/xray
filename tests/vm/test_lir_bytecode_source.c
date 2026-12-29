/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_bytecode_source.c - Actual Source lowering consumed by bytecode
 */
#include "vm_death.h"
#include "../lir/lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_array.h"
#include "lir/xlir_verify.h"
#include "lir/xlir_c.h"
#include "lir/xlir_sccp.h"
#include "vm/register/xrbc_lir.h"
#include "vm/register/xrbc_code_owner.h"
#include "vm/register/xrbc_value_code.h"
#include "f64_family_vectors.h"
#include "xray_native_string_value.h"
#include "vm/register/xrbc_internal.h"
#include "runtime/native/xnative_value.h"
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_value_image.h"
#include <fenv.h>
#if defined(XR_ARCH_X86_64)
#include <xmmintrin.h>
#endif


/* These helpers inspect the current fixed backing directly; they do not
 * recreate the retired runtime value wrapper or retain a second owner. */
static const char *source_string_bytes(const XrtManagedHeader *owner, size_t *length) {
    CHECK(owner && length);
    const XrtStringBacking *backing = (const XrtStringBacking *)owner;
    *length = backing->length;
    return (const char *)backing->bytes;
}
static void source_string_owned_drop(XrtManagedHeader **owner) {
    CHECK(owner);
    xrt_managed_drop(*owner);
    *owner = NULL;
}

// The sole guest result is owned; this test helper consumes it after inspection.
static XrRbcStatus execute(XrRbcProgram *program, const uint64_t *arguments,
    size_t count, uint64_t *bits) {
    XrRbcExecution *execution = NULL;
    XrRbcStatus status = xr_rbc_program_prepare(program, arguments, count, &execution);
    if (status != XR_RBC_OK) return status;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome);
    status = xr_rbc_outcome_status(outcome);
    xr_rbc_outcome_bits(outcome, bits);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    return status;
}

// Select the actual original callee before construction; never inspect an erased module.
static uint32_t source_callee(const XrXirModule *module) {
    const XrXirFunction *initializer =
        &module->functions[module->declarations->modules[0].initializer];
    uint32_t selected = UINT32_MAX;
    for (uint32_t i = 0; i < initializer->instruction_count; ++i) {
        const XrXirInstruction *op = &initializer->instructions[i];
        if (op->op != XR_XIR_CALL) continue;
        CHECK(selected == UINT32_MAX && op->immediate >= 0 &&
            (uint64_t) op->immediate < module->function_count);
        selected = (uint32_t) op->immediate;
    }
    CHECK(selected != UINT32_MAX);
    return selected;
}

static XrLirLowered lower_with(const char *text, bool local, bool inline_calls) {
    SourceFixture source = source_fixture(text);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, inline_calls};
    XrLirLowered result = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = local
        ? xr_lir_lower_local_checked(&request,
            source_callee(xr_xir_compile_artifact_module(source.closed)), &result, &failure)
        : xr_lir_lower_program_checked(&request, &result, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    source_fixture_free(&source);
    xr_lir_lower_failure_free(&failure);
    OK(xr_lir_verify(result.module, NULL));
    return result;
}

static XrLirLowered lower(const char *text, bool local) {
    return lower_with(text, local, false);
}

static XrRbcProgram *callable_lowered(XrLirLowered lowered) {
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program,
        &diagnostic) == XR_RBC_COMPILE_OK && program);
    // Neither Source nor LIR remains alive during any execution below.
    xr_lir_lowered_free(&lowered);
    return program;
}

static XrRbcProgram *callable(const char *text) {
    return callable_lowered(lower(text, true));
}

static XrLirFunction source_named_function(const XrLirModule *module, const char *expected) {
    XrLirFunction selected = {0};
    size_t expected_length = strlen(expected);
    for (uint32_t i = 0; i < xr_lir_function_count(module); ++i) {
        XrLirFunction function = {0};
        XrLirFunctionView view = {0};
        OK(xr_lir_function_at(module, i, &function));
        OK(xr_lir_function_view(module, function, &view));
        const char *name = NULL;
        size_t length = 0;
        bool internal = false;
        xr_lir_function_display_name(&view, &name, &length, &internal);
        if (internal || length != expected_length || memcmp(name, expected, length)) continue;
        CHECK(!selected.module);
        selected = function;
    }
    CHECK(selected.module);
    return selected;
}

static XrtFunction take_json_reader(const char *stdlib) {
    SourceFixture source = source_fixture_stdlib(
        "fn makeDocumentReader() -> fn(i64) -> i64 {\n"
        "    const initial = try! JSON.parseValue(\"{\\\"items\\\":[{\\\"n\\\":7},null]}\")\n"
        "    return fn(replacement: i64) -> i64 {\n"
        "        var edit = initial\n"
        "        try! JSON.set(edit, [\"items\", 0, \"n\"], replacement)\n"
        "        const before = try! JSON.require<i64>(initial, [\"items\", 0, \"n\"])\n"
        "        const after = try! JSON.require<i64>(edit, [\"items\", 0, \"n\"])\n"
        "        return before * 100 + after\n"
        "    }\n"
        "}\n"
        "makeDocumentReader()\n", stdlib);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_checked(&request, &lowered, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    lowered.entry = source_named_function(lowered.module, "makeDocumentReader");
    XrRbcProgram *program = callable_lowered(lowered);

    XrRbcExecution *producer = NULL;
    XrRbcModule unleased = *xr_rbc_program_view(program);
    CHECK(!unleased.state_spec);
    unleased.code_lease = (XrRbcCodeLease){0};
    CHECK(xr_rbc_module_prepare(&unleased, 0, NULL, 0, xr_rbc_program_locations(program),
        &producer) == XR_RBC_INVALID && !producer);
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &producer) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    XrRbcOutcome *outcome = xr_rbc_execution_run(producer);
    xr_rbc_execution_free(&producer);
    XrtFunction callable = {0};
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
        xr_rbc_outcome_take_function(outcome, &callable) && callable.owner);
    xr_rbc_outcome_free(&outcome);
    return callable;
}

static void json_owned_capture_lifetime(const char *stdlib) {
    const XrtFunction reader = take_json_reader(stdlib);
    const XrtFunction foreign = take_json_reader(stdlib);
    const uint64_t arguments[] = {19, 23};
    XrRbcExecution *consumers[2] = {0};
    XrtFunction unowned = reader;
    unowned.owner = NULL;
    CHECK(xr_rbc_owned_function_prepare(&unowned, arguments, 1, &consumers[0]) ==
        XR_RBC_INVALID && !consumers[0]);
    XrtFunction wrong_entry = reader;
    wrong_entry.entry = foreign.entry;
    CHECK(wrong_entry.entry != reader.entry &&
        xr_rbc_owned_function_prepare(&wrong_entry, arguments, 1, &consumers[0]) ==
        XR_RBC_INVALID && !consumers[0]);
    xrt_managed_drop(foreign.owner);

    for (size_t i = 0; i < 2; ++i)
        CHECK(xr_rbc_owned_function_prepare(&reader, &arguments[i], 1, &consumers[i]) == XR_RBC_OK);
    XrRbcExecution *unused = NULL;
    CHECK(xr_rbc_owned_function_prepare(&reader, arguments, 1, &unused) == XR_RBC_OK);
    xrt_managed_drop(reader.owner);
    CHECK(xr_rbc_execution_free(&unused) == XR_OS_IO_OK && !unused);
    for (size_t i = 0; i < 2; ++i) {
        XrRbcOutcome *outcome = xr_rbc_execution_run(consumers[i]);
        xr_rbc_execution_free(&consumers[i]);
        uint64_t result = 0;
        if (xr_rbc_outcome_status(outcome) != XR_RBC_OK) {
            XrXirValueStatus failure = 0;
            uint32_t source = 0;
            const XrtLocationOwner *locations = NULL;
            xr_rbc_outcome_value_failure(outcome, &failure, &source, &locations);
            fprintf(stderr, "consumer %zu: status %u value %u at source %u\n", i,
                (unsigned)xr_rbc_outcome_status(outcome), (unsigned)failure, source);
        }
        CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
            xr_rbc_outcome_bits(outcome, &result) && result == 700 + arguments[i]);
        xr_rbc_outcome_free(&outcome);
    }
}

static XrRbcProgram *json_value_program(const char *stdlib, uint32_t receivers[2]) {
    SourceFixture source = source_fixture_stdlib(
        "fn acceptTaken(initial: JSON.Value, replacement: i64) -> i64 {\n"
        "    var edit = copy initial\n"
        "    try! JSON.set(edit, [\"items\", 0, \"n\"], replacement)\n"
        "    const label = try! JSON.require<string>(initial, [\"items\", 0, \"label\"])\n"
        "    if (label != \"persistent literal\") { return -1 }\n"
        "    const before = try! JSON.require<i64>(initial, [\"items\", 0, \"n\"])\n"
        "    const after = try! JSON.require<i64>(edit, [\"items\", 0, \"n\"])\n"
        "    return before * 100 + after\n"
        "}\n"
        "fn acceptTaken19(initial: JSON.Value) -> i64 { return acceptTaken(initial, 19) }\n"
        "fn acceptTaken23(initial: JSON.Value) -> i64 { return acceptTaken(initial, 23) }\n"
        "fn produceTaken(checkFailure: bool) -> JSON.Value {\n"
        "    var initial = try! JSON.parseValue(\"{\\\"items\\\":[{\\\"n\\\":7,\\\"label\\\":null},null]}\")\n"
        "    try! JSON.set(initial, [\"items\", 0, \"label\"], \"persistent literal\")\n"
        "    if (checkFailure && acceptTaken19(initial) == 719 && acceptTaken23(initial) == 723) {\n"
        "        return try! JSON.parseValue(\"{\")\n"
        "    }\n"
        "    return initial\n"
        "}\n"
        "produceTaken(false)\n", stdlib);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_checked(&request, &lowered, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    const uint32_t consumers[] = {
        source_named_function(lowered.module, "acceptTaken19").id,
        source_named_function(lowered.module, "acceptTaken23").id,
    };
    lowered.entry = source_named_function(lowered.module, "produceTaken");
    XrRbcProgram *program = callable_lowered(lowered);
    const XrRbcModule *module = xr_rbc_program_view(program);
    receivers[0] = receivers[1] = UINT32_MAX;
    CHECK(!module->state_spec);
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, i);
        if (!code || !code->homes) continue;
        for (size_t target = 0; target < 2; ++target) {
            if (code->homes->source_function != consumers[target]) continue;
            CHECK(receivers[target] == UINT32_MAX);
            receivers[target] = i;
        }
    }
    CHECK(receivers[0] != UINT32_MAX && receivers[1] != UINT32_MAX);
    return program;
}

static void json_host_idle(void *context) { (void)context; }
static void json_host_deny_final_allocation(void *context) {
    XrtBillingOwner **owner = context;
    CHECK(!*owner && xrt_native_values_prepare(xrt_value_root_current(0), owner) == XRT_MANAGED_OK);
    CHECK(xrt_billing_owner_retain(*owner));
    /* Hosted runs the callback after the guest result was staged, while its
     * literal owners still live. The only new allocation is in retirement. */
    xrt_billing_owner_fail_after(*owner, 0);
}

static void json_host_cancel_after_staging(void *context) {
    json_host_deny_final_allocation(context);
    CHECK(xrt_fail_cancel(xrt_exec_current(), 0) == XRT_STATUS_CANCEL);
}

static void json_taken_lifetime(const char *stdlib) {
    uint32_t receivers[2], foreign_receivers[2];
    XrRbcProgram *program = json_value_program(stdlib, receivers);
    XrRbcProgram *foreign = json_value_program(stdlib, foreign_receivers);
    const XrRbcCodeLease code = xr_rbc_program_view(program)->code_lease;
    const XrRbcCodeLease foreign_code = xr_rbc_program_view(foreign)->code_lease;
    XrRbcExecution *producer = NULL;
    XrRbcExecution *panicking = NULL;
    XrRbcExecution *rollback = NULL;
    const uint64_t healthy = 0;
    const uint64_t bad_json = 1;
    const uint64_t untyped_argument = 0;
    CHECK(xr_rbc_module_prepare(xr_rbc_program_view(program), receivers[0], &untyped_argument, 1,
        xr_rbc_program_locations(program), &producer) == XR_RBC_INVALID && !producer);
    CHECK(xr_rbc_program_prepare(program, &healthy, 1, &producer) == XR_RBC_OK);
    CHECK(xr_rbc_program_prepare(program, &bad_json, 1, &panicking) == XR_RBC_OK);
    CHECK(xr_rbc_program_prepare(program, &healthy, 1, &rollback) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    XrRbcOutcome *outcome = xr_rbc_execution_run(producer);
    CHECK(xr_rbc_execution_root_retired(producer));
    CHECK(xr_rbc_execution_free(&producer) == XR_OS_IO_OK && !producer);
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    XrRbcOwnedJson *taken = NULL;
    uint64_t raw = 0;
    CHECK(!xr_rbc_outcome_bits(outcome, &raw) && xr_rbc_outcome_take_json(outcome, &taken));
    XrRbcOwnedJson *again = NULL;
    CHECK(!xr_rbc_outcome_take_json(outcome, &again) && !again && !xr_rbc_outcome_bits(outcome, &raw));
    CHECK(xr_rbc_outcome_free(&outcome) && !outcome);
    VM_FATAL_ARG(xr_rbc_execution_run(panicking),
        "[Uncaught Panic] E0446: try! failed: ParseError.InvalidSyntax\n", stdlib);
    CHECK(xr_rbc_execution_free(&panicking) == XR_OS_IO_OK && !panicking);
    XrtBillingOwner *billing = NULL;
    XrtHostLoop loop = {.post=json_host_idle, .quit=json_host_idle, .ctx=NULL};
    VM_FATAL_ARG(xr_rbc_execution_run_hosted(rollback, &loop, json_host_deny_final_allocation, &billing),
        VM_VALUE_FAILURE(3, "unknown source"), stdlib);
    /* A cancellation discards the staged value without thawing it, even
     * when the same allocator refuses all further requests. */
    outcome = xr_rbc_execution_run_hosted(rollback, &loop, json_host_cancel_after_staging, &billing);
    CHECK(billing && xr_rbc_execution_root_retired(rollback));
    XrXirValueStatus failure;
    uint32_t source;
    const XrtLocationOwner *locations = NULL;
    CHECK(xr_rbc_outcome_value_failure(outcome, &failure, &source, &locations) && failure == XR_XIR_VALUE_CANCELLED);
    CHECK(!xr_rbc_outcome_take_json(outcome, &again) && !again && xr_rbc_outcome_free(&outcome));
    CHECK(xr_rbc_execution_free(&rollback) == XR_OS_IO_OK && !rollback);
    XrtBillingOwner *empty_billing = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &empty_billing) == XRT_MANAGED_OK);
    XrtBillingStats empty = xrt_billing_owner_stats(empty_billing);
    xrt_billing_owner_drop(empty_billing);
    XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.bytes == empty.bytes && retired.blocks == empty.blocks);
    xrt_billing_owner_drop(billing);

    XrRbcExecution *first = NULL, *second = NULL;
    CHECK(xr_rbc_owned_json_prepare(taken, foreign_code, foreign_receivers[0], &first) ==
        XR_RBC_INVALID && !first);
    CHECK(xr_rbc_owned_json_prepare(taken, (XrRbcCodeLease){0}, receivers[0], &first) ==
        XR_RBC_INVALID && !first);
    CHECK(xr_rbc_owned_json_prepare(taken, code, 0, &first) == XR_RBC_INVALID && !first);
    xr_rbc_program_destroy(foreign);
    CHECK(xr_rbc_owned_json_prepare(taken, code, receivers[0], &first) == XR_RBC_OK);
    CHECK(xr_rbc_owned_json_prepare(taken, code, receivers[1], &second) == XR_RBC_OK);
    xr_rbc_owned_json_drop(&taken);
    CHECK(!taken && xr_rbc_owned_json_prepare(taken, code, receivers[0], &producer) ==
        XR_RBC_INVALID && !producer);
    outcome = xr_rbc_execution_run(first);
    CHECK(xr_rbc_execution_free(&first) == XR_OS_IO_OK && !first);
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK && xr_rbc_outcome_bits(outcome, &raw) && raw == 719);
    CHECK(xr_rbc_outcome_free(&outcome));
    outcome = xr_rbc_execution_run(second);
    CHECK(xr_rbc_execution_free(&second) == XR_OS_IO_OK && !second);
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK && xr_rbc_outcome_bits(outcome, &raw) && raw == 723);
    CHECK(xr_rbc_outcome_free(&outcome));
}

static void emit_native_json_results(const char *stdlib, const char *success, const char *panic) {
    SourceFixture source = source_fixture_stdlib(
        "fn produceValue() -> JSON.Value {\n"
        "    var value = try! JSON.parseValue(\"{\\\"items\\\":[{\\\"n\\\":7},null]}\")\n"
        "    try! JSON.set(value, [\"items\", 0, \"label\"], \"persistent literal\")\n"
        "    return value\n"
        "}\n"
        "fn produceFailure() -> JSON.Value {\n"
        "    return try! JSON.parseValue(\"{\")\n"
        "}\n"
        "fn consumeValue(initial: JSON.Value) -> i64 {\n"
        "    var changed = copy initial\n"
        "    try! JSON.set(changed, [\"items\", 0, \"n\"], 19)\n"
        "    const label = try! JSON.require<string>(initial, [\"items\", 0, \"label\"])\n"
        "    if (label != \"persistent literal\") { return -1 }\n"
        "    const before = try! JSON.require<i64>(initial, [\"items\", 0, \"n\"])\n"
        "    const after = try! JSON.require<i64>(changed, [\"items\", 0, \"n\"])\n"
        "    return before * 100 + after\n"
        "}\n"
        "consumeValue(produceValue())\n"
        "produceFailure()\n", stdlib);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_checked(&request, &lowered, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    const char *const paths[] = {success, panic};
    const char *const entries[] = {"produceValue", "produceFailure"};
    XrLirFunction reader = source_named_function(lowered.module, "consumeValue");
    XrLirCOutput outputs[2] = {0};
    for (size_t i = 0; i < 2; ++i) {
        XrLirFunction entry = source_named_function(lowered.module, entries[i]);
        XrLirCRequest emit = {lowered.module, entry, resources, paths[i], NULL};
        XrLirCDiagnostic diagnostic = {0};
        CHECK(xr_lir_emit_c_json_host(&emit, entry, &outputs[i], &diagnostic) ==
            XR_LIR_C_UNSUPPORTED && !outputs[i].bytes);
        XrLirCStatus emitted = xr_lir_emit_c_json_host(&emit, reader, &outputs[i], &diagnostic);
        if (emitted != XR_LIR_C_OK) fprintf(stderr, "native JSON root: %s\n", diagnostic.message);
        CHECK(emitted == XR_LIR_C_OK && outputs[i].entry_layout.managed);
    }
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(resources);
    for (size_t i = 0; i < 2; ++i) {
        FILE *file = fopen(paths[i], "wb");
        CHECK(file && fwrite(outputs[i].bytes, 1, outputs[i].length, file) == outputs[i].length);
        CHECK(fclose(file) == 0);
        xr_lir_c_output_free(&outputs[i]);
    }
}

/* The product request: small direct calls expand into their callers. */
static XrRbcProgram *callable_inlined(const char *text) {
    return callable_lowered(lower_with(text, true, true));
}

static uint64_t run(XrRbcProgram *program, uint64_t argument) {
    uint64_t result = UINT64_MAX;
    CHECK(execute(program, &argument, 1, &result) == XR_RBC_OK);
    return result;
}

static void observe_root_plan_billing(void *context) {
    XrtBillingOwner *billing=NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(0),&billing)==XRT_MANAGED_OK);
    *(XrtBillingStats *)context=xrt_billing_owner_stats(billing);
}

static void worker_first_class_plan_billing(void) {
    XrRbcProgram *program=callable_lowered(lower(
        "class Box { value: i64; init(x: i64) { this.value = x } }\n"
        "fn worker() -> i64 { const box = Box(42); return box.value }\n"
        "go worker()",false));
    const XrtValueImage *image=xr_rbc_module_value_image(xr_rbc_program_view(program));
    CHECK(image && image->type_count && !xr_rbc_program_view(program)->state_spec);
    XrtBillingOwner *reference=NULL;
    XrtValueImagePlans *plans=NULL;
    CHECK(xrt_billing_owner_new(NULL,SIZE_MAX,&reference)==XRT_MANAGED_OK);
    CHECK(xrt_value_image_bind(reference,image,(XrtManagedLease){0},&plans)==XRT_MANAGED_OK);
    /* Charge a separately bound image to get the exact plan allocation floor,
     * independent of allocator headers or the pointer width of this host. */
    const XrtBillingStats expected=xrt_billing_owner_stats(reference);
    xrt_value_image_drop(&plans);
    xrt_billing_owner_drop(reference);
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    XrtBillingStats observed={0};
    const XrtTestRetirementHook hook={observe_root_plan_billing,&observed};
    XrRbcOutcome *outcome=xr_rbc_execution_run_test_action(
        execution,&hook,xr_os_io_file_metadata_close,NULL,(XrtTestActionOptions){0});
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK);
    /* The scheduler already destroyed every child before this observation. */
    CHECK(expected.bytes && expected.blocks && observed.bytes>=expected.bytes && observed.blocks>=expected.blocks);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution)==XR_OS_IO_OK);
    xr_rbc_program_destroy(program);
}

/* A struct that a task lends stays in the body's own home, and every call it
 * is lent to reads it there again after a wait. */
static void struct_formal_over_waits(void) {
    XrRbcProgram *program=callable_lowered(lower(
        "struct Row {\n"
        "    n:i64\n"
        "    text:string\n"
        "}\n"
        "fn deep(rx:Receiver<i64>,row:Row,depth:i64)->i64 {\n"
        "    if (depth>0) {\n"
        "        const below=deep(rx,row,depth-1)\n"
        "        return below+row.n+len(row.text)\n"
        "    }\n"
        "    var got=0\n"
        "    for (i in 0..12) {\n"
        "        got+=match (rx.recv()) {\n"
        "            Recv.Value {value:n} => n+row.n,\n"
        "            _ => -1000\n"
        "        }\n"
        "    }\n"
        "    return got*1000+len(row.text)\n"
        "}\n"
        "fn worker(rx:Receiver<i64>,k:i64)->i64 {\n"
        "    const row=Row{n:k,text:\"row ${k}\"}\n"
        "    const sum=deep(rx,row,20)\n"
        "    return sum*10+len(row.text)\n"
        "}\n"
        "for (k in 0..8) {\n"
        "    const (tx,rx)=Channel<i64>(1)\n"
        "    const work=go worker(rx,k)\n"
        "    for (i in 0..12) { _ = tx.send(i) }\n"
        "    assert(await work==((66+12*k)*1000+5+20*(k+5))*10+5)\n"
        "}\n",false));
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution)==XR_OS_IO_OK);
    xr_rbc_program_destroy(program);
}

static void local_map_edit(void) {
    XrRbcProgram *program = callable(
        "fn edit(n:i64)->i64 {\n"
        "    var table={\"keep\":7,\"a\":1,\"b\":2,\"c\":3}\n"
        "    table.set(\"keep\",8)\n"
        "    const snapshot=table\n"
        "    table.set(\"new\",n)\n"
        "    const old_count=len(snapshot)\n"
        "    const seen=table[\"new\"]\n"
        "    if (!table.delete(\"new\")) {return -1}\n"
        "    return seen*100+len(table)*10+old_count\n"
        "}\nedit(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcFunction *entry = &module->functions[0];
    uint32_t *words = (uint32_t *)(void *)entry->code;
    size_t edits = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t original = words[pc];
        if (xr_rbc_word_op(original) != XR_RBC_MAP_EDIT) continue;
        ++edits;
        words[pc] = (original & ~255u) | XR_RBC_MAP_READ;
        uint64_t argument = 3;
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
            &execution) == XR_RBC_INVALID && !execution);
        words[pc] = original;
    }
    CHECK(edits == 3 && run(program, 3) == 344 && run(program, 8) == 844);
    xr_rbc_program_destroy(program);
}

/* The chain ends its one shared view without a panic landing. Wrong register, result or owner
 * descriptions must be refused before the first instruction executes. */
static void held_drop_description(void) {
    XrRbcProgram *program = callable(
        "fn access(index: i64) -> i64 {\n"
        "    var values: Array<i64> = []\n"
        "    values.push(7)\n"
        "    return values[index]\n"
        "}\naccess(0)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, 0);
    CHECK(code);
    uint64_t argument = 0;
    uint32_t unholds = 0;
    for (size_t n = 0; n < code->access_count; ++n) {
        XrRbcValueAccess *access = (XrRbcValueAccess *)(void *)&code->accesses[n];
        CHECK(access->operation != XR_RBC_VALUE_ARRAY_HELD_DROP);
        if (access->operation != XR_RBC_VALUE_ARRAY_UNHOLD) continue;
        ++unholds;
        XrRbcValueAccess saved = *access;
        for (uint32_t change = 0; change < 6; ++change) {
            XrRbcExecution *execution = NULL;
            if (change >= 3) {
                access->operation = XR_RBC_VALUE_ARRAY_HELD_DROP;
                access->result = 0;
            }
            if (change % 3 == 0) access->window = module->functions[0].register_count;
            if (change % 3 == 1) access->result = change < 3 ? 0 : access->source;
            if (change % 3 == 2) access->source = 0;
            CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
                &execution) == XR_RBC_INVALID && !execution);
            *access = saved;
        }
    }
    CHECK(unholds == 1 && run(program, 0) == 7);
    VM_FATAL(run(program, 1), "[Uncaught Panic] E0430: array index out of range: 1 (length 1)\n");
    xr_rbc_program_destroy(program);
}

/* Element reads, lengths and Cell reads of plain local owners use their own
 * words; a local Array of fixed scalars is held and uses the held words.
 * Admission rejects any other word for those accesses, including a held word
 * of the other element width. */
static void local_owner_array_words(void) {
    XrRbcProgram *program = callable(
        "fn words(n:i64)->i64 {\n"
        "    var table={\"k0\":0}\n"
        "    var names:Array<string>=[]\n"
        "    var counts:Array<i64>=[]\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        const key=\"k\"+string(i)\n"
        "        table[key]=i\n"
        "        names.push(key)\n"
        "        counts.push(i*2)\n"
        "        i=i+1\n"
        "    }\n"
        "    var total=0\n"
        "    var j=0\n"
        "    while (j<len(names)) {\n"
        "        total=total+(table[names[j]] ?? 0)+counts[j]+len(names[j])\n"
        "        j=j+1\n"
        "    }\n"
        "    return total\n"
        "}\nwords(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcFunction *entry = &module->functions[0];
    uint32_t *words = (uint32_t *)(void *)entry->code;
    size_t gets = 0, lengths = 0, reads = 0, held_gets = 0, held_pushes = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t op = xr_rbc_word_op(words[pc]);
        gets += op == XR_RBC_OWNER_ARRAY_GET; lengths += op == XR_RBC_OWNER_ARRAY_LEN; reads += op == XR_RBC_OWNER_CELL_READ;
        held_gets += op == XR_RBC_ARRAY_HELD_GET; held_pushes += op == XR_RBC_ARRAY_HELD_PUSH;
    }
    CHECK(gets == 2 && lengths == 1 && reads == 1 && held_gets == 1 && held_pushes == 1);
    uint64_t argument = 3;
    /* The String Array keeps its slot while the Cell of a push carries it, so
     * no word moves it there or back. */
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, 0);
    CHECK(code && code->homes && code->homes->bindings);
    size_t carried = 0;
    for (size_t n = 0; n < code->access_count; ++n)
        CHECK(code->accesses[n].operation != XR_RBC_VALUE_BINDING_NEW || !code->accesses[n].index ||
            !code->homes->events[code->accesses[n].index - 1].forwarding_mode);
    for (uint32_t value = 1; value <= code->homes->value_count; ++value)
        carried += code->homes->bindings[value].kind == XR_LIR_HOME_BINDING_LOCAL &&
            code->homes->values[value].stationary_owner;
    CHECK(carried == 1);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program), &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t original = words[pc], op = xr_rbc_word_op(original);
        bool held = op == XR_RBC_ARRAY_HELD_GET || op == XR_RBC_ARRAY_HELD_PUSH;
        if (op != XR_RBC_OWNER_ARRAY_GET && op != XR_RBC_OWNER_ARRAY_LEN && op != XR_RBC_OWNER_CELL_READ && !held)
            continue;
        const uint32_t replacements[] = {
            held ? (op == XR_RBC_ARRAY_HELD_GET ? XR_RBC_ARRAY_HELD_GET_U8 : XR_RBC_ARRAY_HELD_PUSH_U8) :
                XR_RBC_VALUE_ACCESS,
            op == XR_RBC_OWNER_ARRAY_GET ? XR_RBC_OWNER_ARRAY_LEN : XR_RBC_OWNER_ARRAY_GET};
        for (size_t r = 0; r < sizeof(replacements) / sizeof(*replacements); ++r) {
            words[pc] = (original & ~255u) | replacements[r];
            CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
                &execution) == XR_RBC_INVALID && !execution);
        }
        words[pc] = original;
    }
    CHECK(run(program, 3) == 15 && run(program, 12) == 224);
    xr_rbc_program_destroy(program);
}

/* Equality and rune length of local Strings use their own words, including
 * against materialized literals; admission rejects any other word for them. */
static void local_string_words(void) {
    XrRbcProgram *program = callable(
        "fn strings(n:i64)->i64 {\n"
        "    const a=\"abc\"+string(n)\n"
        "    const b=\"abc\"+string(n)\n"
        "    const u=\"\u00e9\"+string(n)\n"
        "    const d=\"abd\"+string(n)\n"
        "    var i=0\n"
        "    var c=0\n"
        "    while (i<3) {\n"
        "        if (a==b) {c=c+len(a)}\n"
        "        if (a!=\"abc\") {c=c+1}\n"
        "        if (a==\"zzz\") {c=c+100}\n"
        "        c=c+len(u)\n"
        "        if (a==d) {c=c+1000}\n"
        "        i=i+1\n"
        "    }\n"
        "    return c\n"
        "}\nstrings(5)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcFunction *entry = &module->functions[0];
    uint32_t *words = (uint32_t *)(void *)entry->code;
    size_t equals = 0, lengths = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t op = xr_rbc_word_op(words[pc]);
        equals += op == XR_RBC_OWNER_STRING_EQUAL; lengths += op == XR_RBC_OWNER_STRING_LENGTH;
    }
    CHECK(equals == 4 && lengths == 2);
    uint64_t argument = 5;
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program), &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t original = words[pc], op = xr_rbc_word_op(original);
        if (op != XR_RBC_OWNER_STRING_EQUAL && op != XR_RBC_OWNER_STRING_LENGTH) continue;
        const uint32_t replacements[] = {XR_RBC_VALUE_ACCESS,
            op == XR_RBC_OWNER_STRING_EQUAL ? XR_RBC_OWNER_STRING_LENGTH : XR_RBC_OWNER_STRING_EQUAL};
        for (size_t r = 0; r < sizeof(replacements) / sizeof(*replacements); ++r) {
            words[pc] = (original & ~255u) | replacements[r];
            CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
                &execution) == XR_RBC_INVALID && !execution);
        }
        words[pc] = original;
    }
    CHECK(run(program, 5) == 21 && run(program, 12) == 27);
    xr_rbc_program_destroy(program);
}

/* The typed edges of a whole program: those that move owners in the generic
 * step, and those that one word moves. */
typedef struct OwnerEdges { size_t generic, words; } OwnerEdges;
static OwnerEdges owner_edges(const char *text) {
    XrRbcProgram *program = callable_lowered(lower_with(text, false, true));
    const XrRbcModule *module = xr_rbc_program_view(program);
    OwnerEdges edges = {0};
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, f);
        const XrRbcFunction *function = &module->functions[f];
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc], op = xr_rbc_word_op(word);
            edges.words += op == XR_RBC_OWNER_EDGE;
            edges.generic += op == XR_RBC_VALUE_ACCESS && code && (word >> 16) < code->access_count &&
                code->accesses[word >> 16].operation == XR_RBC_VALUE_EDGE;
        }
    }
    CHECK(execute(program, NULL, 0, &(uint64_t){0}) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    return edges;
}
/* A loop holds the owners it does not touch where they are. An owner that a
 * module variable gave, or that a formal took over, keeps one slot over every
 * edge, whatever its type is. An owner whose slot depends on the way still
 * moves, and one word moves it. */
static void owners_held_over_loops(void) {
    static const char *const values[][2] = {
        {"string", "\"a\"+string(3)"}, {"Array<i64>", "[1,2]"}, {"Array<Node>", "[Node(1)]"},
        {"Map<string, i64>", "{\"a\":1}"}, {"Map<string, string>", "{\"a\":\"b\"}"}, {"Set<string>", "Set([\"a\"])"},
        {"Node", "Node(1)"}, {"Pair", "Pair{name:\"a\",count:1}"}, {"Node?", "Node(1)"}, {"string?", "\"a\""},
    };
    static const char types[] =
        "class Node {\n    n:i64\n    init(n:i64) { this.n=n }\n}\nstruct Pair {\n    name:string\n    count:i64\n}\n";
    char text[1024];
    for (size_t n = 0; n < sizeof(values) / sizeof(*values); ++n) {
        const char *type = values[n][0], *value = values[n][1];
        int length = snprintf(text, sizeof(text),
            "%sfn unused(k:i64,t:%s,s:%s)->i64 {\n    var n=0\n    for (i in 0..k) { n+=i }\n    return n\n}\n"
            "const held:%s=%s\nconst other:%s=%s\nvar total=0\nfor (i in 0..3) { total+=unused(i,held,other) }\n",
            types, type, type, type, value, type, value);
        CHECK(length > 0 && (size_t)length < sizeof(text));
        OwnerEdges edges = owner_edges(text);
        CHECK(!edges.generic && !edges.words);
        length = snprintf(text, sizeof(text),
            "%sfn taken(k:i64,t:move %s)->%s {\n    var n=0\n    for (i in 0..k) { n+=i }\n"
            "    if (n>100) { return taken(k-1,move t) }\n    return t\n}\nfor (i in 0..3) { const back=taken(i,%s) }\n",
            types, type, type, value);
        CHECK(length > 0 && (size_t)length < sizeof(text));
        edges = owner_edges(text);
        CHECK(!edges.generic && !edges.words);
    }
    static const char *const moved[][2] = {{"Map<string, string>", "{\"a\":\"b\"}"}, {"Node", "Node(1)"}};
    for (size_t n = 0; n < sizeof(moved) / sizeof(*moved); ++n) {
        const char *type = moved[n][0], *value = moved[n][1];
        int length = snprintf(text, sizeof(text),
            "%senum Bad { No }\nfn made(k:i64) throws(Bad)->%s {\n    if (k>9) { throw Bad.No }\n    return %s\n}\n"
            "fn kept(t:%s,k:i64)->i64 {\n    if (k>9) { return kept(t,k-1) }\n    return k\n}\n"
            "fn held(k:i64)->i64 {\n    const t=try! made(k)\n    var n=0\n    for (i in 0..k) { n+=i }\n"
            "    return kept(t,n)\n}\nvar total=0\nfor (i in 0..3) { total+=held(i) }\n",
            types, type, value, type);
        CHECK(length > 0 && (size_t)length < sizeof(text));
        OwnerEdges edges = owner_edges(text);
        CHECK(!edges.generic && edges.words);
    }
}

/* Direct calls whose arguments are plain scalars, plain local owners and
 * forwarded formals, and scalar or local owner returns to a receiving caller,
 * use their own words; a value held inline, here a struct, keeps the generic
 * call. Admission rejects any other choice. */
static void owner_calls(void) {
    XrRbcProgram *program = callable(
        "struct Pair {\n"
        "    name:string\n"
        "    value:i64\n"
        "}\n"
        "fn total(p:Pair)->i64 {\n"
        "    return p.value+len(p.name)\n"
        "}\n"
        "fn mix(x:i64,s:string,y:i64)->i64 {\n"
        "    return x*10+y+len(s)\n"
        "}\n"
        "fn twice(s:string)->string {\n"
        "    return s+s\n"
        "}\n"
        "fn outer(s:string)->i64 {\n"
        "    return mix(1,s,2)\n"
        "}\n"
        "fn calls(n:i64)->i64 {\n"
        "    const a=string(n*7)\n"
        "    var i=0\n"
        "    var c=0\n"
        "    while (i<3) {\n"
        "        c=c+mix(i,a,2)\n"
        "        i=i+1\n"
        "    }\n"
        "    const t=twice(a)\n"
        "    return c+outer(a)+len(t)+total(Pair{name:a,value:n})\n"
        "}\ncalls(5)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t calls = 0, returns = 0, generic_calls = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc], op = xr_rbc_word_op(word);
            calls += op == XR_RBC_OWNER_CALL; returns += op == XR_RBC_OWNER_RETURN;
            generic_calls += op == XR_RBC_VALUE_ACCESS && code && (word >> 16) < code->access_count &&
                code->accesses[word >> 16].operation == XR_RBC_VALUE_CALL;
        }
    }
    CHECK(calls == 4 && returns == 5 && generic_calls == 1);
    uint64_t argument = 5;
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program), &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        uint32_t *words = (uint32_t *)(void *)function->code;
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            uint32_t original = words[pc], op = xr_rbc_word_op(original);
            bool generic_call = op == XR_RBC_VALUE_ACCESS && code && (original >> 16) < code->access_count &&
                code->accesses[original >> 16].operation == XR_RBC_VALUE_CALL;
            if (op != XR_RBC_OWNER_CALL && op != XR_RBC_OWNER_RETURN && !generic_call) continue;
            const uint32_t replacements[] = {generic_call ? XR_RBC_OWNER_CALL : XR_RBC_VALUE_ACCESS,
                op == XR_RBC_OWNER_CALL ? XR_RBC_OWNER_RETURN : XR_RBC_OWNER_CALL};
            for (size_t r = 0; r < sizeof(replacements) / sizeof(*replacements); ++r) {
                words[pc] = (original & ~255u) | replacements[r];
                CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
                    &execution) == XR_RBC_INVALID && !execution);
            }
            words[pc] = original;
        }
    }
    CHECK(run(program, 5) == 60 + 7 && run(program, 200) == 72 + 204);
    xr_rbc_program_destroy(program);
}

/* Every value of one Header has the direct call word, as a local owner and as
 * a formal passed on: a class receiver, an Array, a String and each Map kind.
 * The deepest callee reads through the owner that the first call lent. */
static void owner_call_kinds(void) {
    XrRbcProgram *program = callable(
        "class Counter {\n"
        "    count:i64\n"
        "    init() { this.count=0 }\n"
        "    add(i:i64)->i64 {\n"
        "        this.count+=i\n"
        "        return this.count\n"
        "    }\n"
        "    more(i:i64)->i64 { return this.add(i)+1 }\n"
        "}\n"
        "fn through(c:Counter,i:i64)->i64 { return c.more(i) }\n"
        "fn farther(c:Counter,i:i64)->i64 { return through(c,i) }\n"
        "fn first(a:Array<i64>,s:string)->i64 { return a[0]*100+len(a)*10+len(s) }\n"
        "fn second(a:Array<i64>,s:string)->i64 { return first(a,s) }\n"
        "fn third(a:Array<i64>,s:string)->i64 { return second(a,s) }\n"
        "fn ints(m:Map<string,i64>)->i64 { return len(m) }\n"
        "fn floats(m:Map<string,f64>)->i64 { return len(m) }\n"
        "fn flags(m:Map<string,bool>)->i64 { return len(m) }\n"
        "fn texts(m:Map<string,string>)->i64 { return len(m) }\n"
        "fn sizes(a:Map<string,i64>,b:Map<string,f64>,c:Map<string,bool>,d:Map<string,string>)->i64 {\n"
        "    return ints(a)*1000+floats(b)*100+flags(c)*10+texts(d)\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    const c=Counter()\n"
        "    var sum=c.add(n)+farther(c,n)\n"
        "    const a:Array<i64>=[n,2,3]\n"
        "    const s=string(n)\n"
        "    sum+=third(a,s)\n"
        "    const i:Map<string,i64>={\"a\":1}\n"
        "    const f:Map<string,f64>={\"a\":1.0,\"b\":2.0}\n"
        "    const g:Map<string,bool>={\"a\":true,\"b\":false,\"c\":true}\n"
        "    const d:Map<string,string>={\"a\":s,\"b\":s,\"c\":s,\"d\":s}\n"
        "    return sum*10000+sizes(i,f,g,d)\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t direct = 0, planned = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        for (size_t pc = 0; code && pc < module->functions[f].code_count; ++pc) {
            uint32_t word = module->functions[f].code[pc], op = xr_rbc_word_op(word), index = word >> 16;
            CHECK(op != XR_RBC_VALUE_ACCESS || code->accesses[index].operation != XR_RBC_VALUE_CALL);
            if (op != XR_RBC_OWNER_CALL) continue;
            ++direct;
            planned += code->call_plans && code->call_plans[index].callee;
        }
    }
    CHECK(direct == 14 && planned == direct);
    CHECK(run(program, 3) == 3411234 && run(program, 12) == 12691234);
    xr_rbc_program_destroy(program);
}

/* Set and push of a local i64 Array are held words, each followed by the
 * completion word that performs a shared, out-of-bounds or growing write
 * through the owner's home. Growth past capacity takes that completion.
 * Admission rejects the other element width and a word that does not pair
 * the completion with its held write. */
/* Owner words across calls: a consumed formal adopts its caller's owner, a
 * held Array whose owner stays in one slot only loads its view, an owner
 * result moves into the caller's slot, and borrowed formals, forwarded ones
 * included, read the owner field of the activation that owns the value. touch
 * also passes its Array to another call, so its formal is not a landing formal. */
static void owner_transfers(void) {
    XrRbcProgram *program = callable(
        "fn touch(a:move Array<i64>,i:i64)->Array<i64> {\n"
        "    var b=move a\n"
        "    b[i]=b[i]+1+total(b,\"\")-total(b,\"\")\n"
        "    return b\n"
        "}\n"
        "fn total(a:Array<i64>,s:string)->i64 {\n"
        "    var t=0\n"
        "    var i=0\n"
        "    while (i<len(a)) {\n"
        "        t=t+a[i]\n"
        "        i=i+1\n"
        "    }\n"
        "    return t+len(s)\n"
        "}\n"
        "fn forward(a:Array<i64>,s:string)->i64 {\n"
        "    return total(a,s)\n"
        "}\n"
        "fn grow(n:i64)->string {\n"
        "    var text=\"\"\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        text+=\"ab\"\n"
        "        i=i+1\n"
        "    }\n"
        "    return text\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var a:Array<i64>=[1,2,3,4]\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        a=touch(move a,r%4)\n"
        "        r=r+1\n"
        "    }\n"
        "    const s=grow(n)\n"
        "    return total(a,s)*1000+forward(a,s)\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t counts[XR_RBC_OP_COUNT] = {0};
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc)
            ++counts[xr_rbc_word_op(module->functions[f].code[pc])];
    CHECK(counts[XR_RBC_OWNER_ADOPT] == 1 && counts[XR_RBC_OWNER_ARRAY_HOLD] >= 1 &&
        counts[XR_RBC_OWNER_ARRAY_UNHOLD] >= 1 && counts[XR_RBC_OWNER_STRING_APPEND] == 1 &&
        counts[XR_RBC_OWNER_ARRAY_GET] >= 1 && counts[XR_RBC_OWNER_ARRAY_LEN] >= 1 &&
        counts[XR_RBC_OWNER_STRING_LENGTH] >= 1 && counts[XR_RBC_OWNER_RETURN] >= 3);
    CHECK(run(program, 3) == 19019 && run(program, 10) == 40040);
    xr_rbc_program_destroy(program);
}

/* Many independent scopes exceed the register window in SSA names, while
 * each loop has two live held views. Both must survive the back edge. */
static void held_view_register_pressure(void) {
    const char header[] = "fn totalFrom(seed: i64) -> i64 {\n    var total: i64 = 0\n";
    const char scope[] =
        "    if (seed >= 0) {\n"
        "        var left: Array<i64> = [seed, 2, 3, 4]\n"
        "        var right: Array<i64> = [seed + 100, 5, 6, 7]\n"
        "        var index = 0\n"
        "        while (index < len(left)) {\n"
        "            left[index] = left[index] + 10\n"
        "            right[index] = right[index] + left[index]\n"
        "            index += 1\n"
        "        }\n"
        "        total += left[0] + right[0]\n"
        "    }\n";
    const char footer[] = "    return total\n}\ntotalFrom(7)\n";
    enum { scope_count = 48 };
    char source[sizeof(header) - 1 + scope_count * (sizeof(scope) - 1) + sizeof(footer)];
    char *next = source;
    memcpy(next, header, sizeof(header) - 1);
    next += sizeof(header) - 1;
    for (uint32_t i = 0; i < scope_count; ++i) {
        memcpy(next, scope, sizeof(scope) - 1);
        next += sizeof(scope) - 1;
    }
    memcpy(next, footer, sizeof(footer));
    XrRbcProgram *program = callable(source);
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t held_sets = 0, spills = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *fn = &module->functions[f];
        for (size_t pc = 0; pc < fn->code_count; ++pc) {
            uint32_t word = fn->code[pc];
            if (xr_rbc_word_op(word) == XR_RBC_ARRAY_HELD_SET) ++held_sets;
            CHECK(xr_rbc_word_op(word) != XR_RBC_FAIL_STATUS);
            if (xr_rbc_word_op(word) != XR_RBC_SPILL) continue;
            CHECK((word >> 16) < fn->spill_count);
            ++spills;
        }
    }
    CHECK(held_sets >= 2 * scope_count);
    CHECK(spills > 0);
    CHECK(run(program, 7) == 6768 && run(program, UINT64_MAX) == 0);
    xr_rbc_program_destroy(program);
}

/* An unconditional edge swaps two held views without scalar operands or a
 * branch condition that would already reserve a bits temporary. */
static void held_view_parallel_copy(void) {
    XrLirModule *lir = NULL;
    XrLirFunction function;
    XrLirBlock block;
    OK(xr_lir_array_module_create(NULL, &lir));
    OK(xr_lir_declare_function(lir,
        &(XrLirFunctionSpec){.name="swap",.name_length=4,.result=XR_LIR_UNIT}, &function));
    OK(xr_lir_define_function(lir, function));
    OK(xr_lir_add_block(lir, function, NULL, 0, &block));
    OK(xr_lir_set_entry(lir, function, block));
    const XrLirType elements[] = {XR_LIR_U8, XR_LIR_I64};
    XrLirValue edge[2];
    for (uint32_t i = 2; i > 0; --i) {
        XrLirValue owner;
        uint32_t intrinsic;
        OK(xr_lir_array_operation(lir, elements[i - 1], XR_LIR_ARRAY_OP_NEW, &intrinsic));
        OK(xr_lir_emit_value(lir, block,
            &(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,.intrinsic=intrinsic}, &owner));
        OK(xr_lir_emit_value(lir, block, &(XrLirInstruction){
            .op=XR_LIR_ARRAY_HOLD,.type=XR_LIR_ARRAY,.operands=&owner,.operand_count=1}, &edge[i - 1]));
    }
    for (uint32_t i = 0; i < XR_RBC_REGISTER_COUNT_MAX / 2; ++i) {
        const XrLirType types[] = {XR_LIR_ARRAY, XR_LIR_ARRAY};
        XrLirBlock next;
        OK(xr_lir_add_block(lir, function, types, 2, &next));
        for (uint32_t p = 0; p < 2; ++p) {
            XrLirValue value;
            OK(xr_lir_block_parameter(lir, next, p, &value));
            OK(xr_lir_set_array_shape(lir, value, &(XrLirArrayShape){elements[p]}));
            OK(xr_lir_set_held(lir, value));
        }
        OK(xr_lir_set_terminator(lir, block, &(XrLirInstruction){
            .op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.edges={{next,edge,2}}}));
        for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_block_parameter(lir, next, p, &edge[p]));
        block = next;
    }
    for (uint32_t p = 0; p < 2; ++p) {
        XrLirValue owner;
        OK(xr_lir_emit_value(lir, block, &(XrLirInstruction){
            .op=XR_LIR_ARRAY_UNHOLD,.type=XR_LIR_ARRAY,.operands=&edge[p],.operand_count=1}, &owner));
        OK(xr_lir_emit_effect(lir, block, &(XrLirInstruction){
            .op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,.operands=&owner,.operand_count=1}));
    }
    OK(xr_lir_set_terminator(lir, block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT}));
    OK(xr_lir_module_finish(lir, NULL));
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus status = xr_rbc_compile(lir, function, &program, &diagnostic);
    if (status != XR_RBC_COMPILE_OK) fprintf(stderr, "compile: %s\n", diagnostic.message);
    CHECK(status == XR_RBC_COMPILE_OK && program);
    xr_lir_module_destroy(lir);
    const XrRbcFunction *entry = &xr_rbc_program_view(program)->functions[0];
    size_t moves = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc)
        if (xr_rbc_word_op(entry->code[pc]) == XR_RBC_MOV) ++moves;
    uint64_t bits = 0;
    CHECK(moves == 3 && execute(program, NULL, 0, &bits) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
}

/* A formal the function owns that is only held, updated or appended to and
 * returned lives in its caller's result landing: the body has no adopt word and
 * returns nothing.
 * The caller either shares the slot or first moves the argument there; a
 * shared Array still copies on write and a full one still grows. */
static void landing_formals(void) {
    XrRbcProgram *program = callable(
        "fn bump(a:move Array<i64>,i:i64)->Array<i64> {\n"
        "    var b=move a\n"
        "    b[i]=b[i]+1\n"
        "    b.push(i)\n"
        "    return b\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var a:Array<i64>=[1,2,3,4]\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        a=bump(move a,r%4)\n"
        "        r=r+1\n"
        "    }\n"
        "    const keep=a\n"
        "    var c=bump(move a,0)\n"
        "    const d=bump(move c,1)\n"
        "    return len(d)*10000+d[0]*1000+d[1]*100+keep[0]*10+len(keep)-n\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t adopts = 0, holds = 0, returns = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc) {
            uint32_t op = xr_rbc_word_op(module->functions[f].code[pc]);
            adopts += op == XR_RBC_OWNER_ADOPT;
            holds += op == XR_RBC_OWNER_ARRAY_HOLD;
            returns += op == XR_RBC_OWNER_RETURN;
        }
    CHECK(adopts == 0 && holds >= 1 && returns >= 2);
    /* n=3: a=[2,3,4,4,0,1,2], keep shares it, so c copies on its write. */
    CHECK(run(program, 3) == 9 * 10000 + 3 * 1000 + 4 * 100 + 2 * 10 + 7 - 3);
    CHECK(run(program, 8) == 14 * 10000 + 4 * 1000 + 5 * 100 + 3 * 10 + 12 - 8);
    xr_rbc_program_destroy(program);

    /* A String appended to on its held chain lands the same way: no adopt and
     * no hold words, the append runs as an owner word, and a String still
     * shared by the caller copies before it grows. */
    program = callable(
        "fn tagged(s:string,n:i64)->string {\n"
        "    var t=s\n"
        "    var i=0\n"
        "    while (i<n) { t+=\"ab\"; i=i+1 }\n"
        "    return t\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var s=\"x\"\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        s=tagged(s,r%3)\n"
        "        r=r+1\n"
        "    }\n"
        "    const keep=s\n"
        "    const c=tagged(s,2)\n"
        "    return len(c)*1000+len(keep)*10+len(s)-n\n"
        "}\nrun(3)\n");
    module = xr_rbc_program_view(program);
    adopts = 0; size_t appends = 0, accesses = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc) {
            uint32_t op = xr_rbc_word_op(module->functions[f].code[pc]);
            adopts += op == XR_RBC_OWNER_ADOPT;
            appends += op == XR_RBC_OWNER_STRING_APPEND;
        }
    const XrRbcValueCode *tagged = NULL;
    for (size_t f = 0; f < module->function_count && !tagged; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        if (code && code->homes && code->homes->landing_parameter == 1) tagged = code;
    }
    CHECK(tagged);
    for (uint32_t a = 0; a < tagged->access_count; ++a)
        accesses += tagged->accesses[a].operation == XR_RBC_VALUE_STRING_HOLD ||
            tagged->accesses[a].operation == XR_RBC_VALUE_STRING_UNHOLD;
    CHECK(adopts == 0 && appends >= 1 && accesses == 0);
    /* n=3 appends 0, 1 and 2 times: s is "xababab"; c copies keep's String. */
    CHECK(run(program, 3) == 11 * 1000 + 7 * 10 + 7 - 3);
    CHECK(run(program, 8) == 19 * 1000 + 15 * 10 + 15 - 8);
    xr_rbc_program_destroy(program);

    /* A Map changed through its Cell lands too: the Cell is the caller's
     * landing, so no adopt and no binding words remain, and a Map the caller
     * still shares copies before it changes. */
    program = callable(
        "fn put(m:move Map<string,i64>,n:i64)->Map<string,i64> {\n"
        "    var t=move m\n"
        "    if (n>5) { t.delete(\"b\")\n        return t }\n"
        "    t.set(\"a\",n)\n"
        "    t.set(\"b\",n*2)\n"
        "    return t\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var m={\"a\":0}\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        m=put(move m,r)\n"
        "        r=r+1\n"
        "    }\n"
        "    const keep=m\n"
        "    const c=put(move m,9)\n"
        "    return len(c)*1000+len(keep)*100+keep[\"a\"]*10-n\n"
        "}\nrun(3)\n");
    module = xr_rbc_program_view(program);
    adopts = 0; accesses = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc)
            adopts += xr_rbc_word_op(module->functions[f].code[pc]) == XR_RBC_OWNER_ADOPT;
    const XrRbcValueCode *put = NULL;
    for (size_t f = 0; f < module->function_count && !put; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        if (code && code->homes && code->homes->landing_parameter == 1) put = code;
    }
    CHECK(put);
    for (uint32_t a = 0; a < put->access_count; ++a)
        accesses += put->accesses[a].operation == XR_RBC_VALUE_BINDING_NEW ||
            put->accesses[a].operation == XR_RBC_VALUE_BINDING_READ ||
            put->accesses[a].operation == XR_RBC_VALUE_BINDING_DROP;
    CHECK(adopts == 0 && accesses == 0);
    /* n=3: m={a:2,b:4}; keep shares it and c deletes b from its own copy.
     * n=7: the last turn already deleted b, so m={a:5}. */
    CHECK(run(program, 3) == 1 * 1000 + 2 * 100 + 2 * 10 - 3);
    CHECK(run(program, 7) == 1 * 1000 + 1 * 100 + 5 * 10 - 7);
    xr_rbc_program_destroy(program);
}

/* Every value of a sealed function has one place, and it restates the home,
 * binding or location that the value was given. */
static void value_places(void) {
    XrRbcProgram *program = callable(
        "fn last(a:Array<i64>,m:Map<string,i64>,s:string)->i64 {\n"
        "    return a[len(a)-1]+m[\"k\"]+len(s)\n"
        "}\n"
        "fn lend(a:Array<i64>,m:Map<string,i64>,s:string)->i64 {\n"
        "    return last(a,m,s)*10+last(a,m,\"literal\")\n"
        "}\n"
        "fn append(a:ref Array<i64>,v:i64) { a.push(v) }\n"
        "struct Tally {\n"
        "    turns:i64\n"
        "}\n"
        "fn count(p:ref Tally) { p.turns+=1 }\n"
        "fn run(n:i64)->i64 {\n"
        "    var p=Tally{turns:0}\n"
        "    var a=[1,2,3]\n"
        "    var m={\"k\":0}\n"
        "    var r=0\n"
        "    var t=0\n"
        "    while (r<n) {\n"
        "        append(ref a,r)\n"
        "        m.set(\"k\",r)\n"
        "        t=t+lend(a,m,\"n${r}\")+len(a)\n"
        "        count(ref p)\n"
        "        r=r+1\n"
        "    }\n"
        "    return t*10+p.turns\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t kinds[XR_RBC_PLACE_BINDING + 1] = {0}, aliases = 0, lent = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        if (!code) continue;
        CHECK(code->places && code->places[0].kind == XR_RBC_PLACE_NONE && !code->places[0].flags);
        for (uint32_t v = 1; v <= code->value_count; ++v) {
            const XrRbcValuePlace place = code->places[v];
            const XrLirHomeBinding *binding = code->homes && code->homes->bindings && code->homes->bindings[v].type ?
                &code->homes->bindings[v] : NULL;
            if (place.flags & XR_RBC_PLACE_ALIAS) {
                CHECK(binding && binding->kind == XR_LIR_HOME_BINDING_CELL_BORROW);
                const XrRbcValuePlace source = code->places[binding->source];
                CHECK(place.kind == source.kind && place.at == source.at && place.slot == source.slot);
                ++aliases;
                continue;
            }
            CHECK(place.kind <= XR_RBC_PLACE_BINDING);
            ++kinds[place.kind];
            const XrLirValueHome *home = code->homes ? &code->homes->values[v] : NULL;
            const XrRbcValueLocation location = code->locations[v];
            if (place.kind == XR_RBC_PLACE_SCALAR)
                CHECK(location.kind == XR_RBC_VALUE_REGISTER || location.kind == XR_RBC_VALUE_SPILL);
            if (binding && binding->inline_value && binding->kind == XR_LIR_HOME_BINDING_LOCAL) {
                CHECK(place.kind == XR_RBC_PLACE_FRAME && place.at == binding->offset && !(place.flags & XR_RBC_PLACE_OWNER));
                ++lent;
            } else if (place.kind == XR_RBC_PLACE_FRAME)
                CHECK(home && place.at == home->offset && place.size == home->size &&
                    (!home->owner_count || place.slot == home->first_owner));
            if (place.kind == XR_RBC_PLACE_FORMAL)
                CHECK(place.at < code->parameter_count && code->parameters[place.at] == v);
            if (place.kind == XR_RBC_PLACE_BANK) CHECK(location.kind == XR_RBC_VALUE_AGGREGATE);
            if (place.kind == XR_RBC_PLACE_LITERAL) CHECK(place.at == code->literals[v] - 1);
            if (place.kind == XR_RBC_PLACE_CELL)
                CHECK(binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL && place.slot == binding->first_owner);
        }
    }
    CHECK(kinds[XR_RBC_PLACE_SCALAR] && kinds[XR_RBC_PLACE_FRAME] && kinds[XR_RBC_PLACE_FORMAL] &&
        kinds[XR_RBC_PLACE_LITERAL] && kinds[XR_RBC_PLACE_CELL] && aliases && lent);
    /* Turn i adds (2i+2)*10 + (2i+7) + (4+i): 31, 54, 77. */
    CHECK(run(program, 3) == (31 + 54 + 77) * 10 + 3);
    xr_rbc_program_destroy(program);
}

/* Borrowed literals read the execution's literal table: a literal key pairs
 * with its keyed read and an in-place edit names it by literal index, and a
 * function whose only managed values are a borrowed Map formal and literal
 * keys owns no Frame slot at all. */
static void literal_table_reads(void) {
    XrRbcProgram *program = callable(
        "fn count(m:Map<string,i64>)->i64 {\n"
        "    return m[\"a\"]+m[\"b\"]\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var m={\"a\":1,\"b\":2}\n"
        "    var r=0\n"
        "    var t=0\n"
        "    while (r<n) {\n"
        "        m.set(\"a\",r)\n"
        "        t=t+m[\"b\"]+count(m)\n"
        "        r=r+1\n"
        "    }\n"
        "    return t\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t paired = 0, literal_keys = 0, borrowed = 0, frameless = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        if (!code || !code->homes) continue;
        for (uint32_t v = 1; v <= code->homes->value_count; ++v) {
            const XrLirValueHome *home = &code->homes->values[v];
            if (!home->literal_borrow) continue;
            CHECK(code->literals && code->literals[v] && home->first_owner == SIZE_MAX);
            CHECK(code->places[v].kind == XR_RBC_PLACE_LITERAL && code->places[v].at == code->literals[v] - 1);
            ++borrowed;
        }
        bool literal = false;
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc) {
            uint32_t word = module->functions[f].code[pc], op = xr_rbc_word_op(word);
            literal |= op == XR_RBC_STRING_LITERAL_BORROW || op == XR_RBC_STRING_LITERAL_MAP_READ;
            if (op == XR_RBC_MAP_EDIT)
                literal_keys += code->places[code->arguments[code->accesses[word >> 16].first + 1]].kind ==
                    XR_RBC_PLACE_LITERAL;
            if (op != XR_RBC_STRING_LITERAL_MAP_READ) continue;
            /* The read the literal pairs with names that literal for its key. */
            CHECK(pc + 1 < module->functions[f].code_count);
            uint32_t read = module->functions[f].code[pc + 1];
            CHECK(xr_rbc_word_op(read) == XR_RBC_MAP_READ || xr_rbc_word_op(read) == XR_RBC_OWNER_MAP_INDEX);
            uint32_t key = code->arguments[code->accesses[read >> 16].first + 1];
            CHECK(key == code->accesses[word >> 16].result && code->places[key].kind == XR_RBC_PLACE_LITERAL);
            ++paired;
        }
        frameless += literal && !code->homes->owned_frame_needed;
    }
    CHECK(paired == 3 && literal_keys == 1 && borrowed >= 4 && frameless == 1);
    /* Each turn adds b (2) and count(m) = r + 2. */
    CHECK(run(program, 3) == 4 + 5 + 6);
    CHECK(run(program, 5) == 4 + 5 + 6 + 7 + 8);
    xr_rbc_program_destroy(program);
}

typedef struct {
    size_t first, last;
} ReplicaLoop;

static size_t replica_loops(const XrRbcFunction *function, ReplicaLoop *loops, size_t capacity) {
    size_t count = 0;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc];
        if (xr_rbc_word_op(word) != XR_RBC_JMP) continue;
        int64_t offset = (int64_t)(word >> 8);
        if (offset > XR_RBC_JUMP_MAX) offset -= INT64_C(16777216);
        if (offset >= 0) continue;
        CHECK(count < capacity);
        loops[count++] = (ReplicaLoop){(size_t)((int64_t)pc + 1 + offset), pc};
    }
    return count;
}

static bool replica_consumed(const XrRbcFunction *function, size_t pc) {
    if (!pc) return false;
    uint32_t previous = xr_rbc_word_op(function->code[pc - 1]), op = xr_rbc_word_op(function->code[pc]);
    bool float_compare = previous == XR_RBC_FEQ || previous == XR_RBC_FNE || previous == XR_RBC_FLT ||
        previous == XR_RBC_FLE || previous == XR_RBC_FLEK || previous == XR_RBC_FGT || previous == XR_RBC_FGE;
    return (op == XR_RBC_JMP && xr_rbc_op_is_comparison(previous)) ||
        (op == XR_RBC_EQI && float_compare && (function->code[pc] >> 8) == ((function->code[pc - 1] >> 8) & 255u));
}

/* Copies exist only for listed opcodes and only on words that dispatch on
 * their own. */
static void replica_words(const XrRbcModule *module) {
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        for (size_t pc = 0; pc < function->code_count; ++pc)
            if (xr_rbc_word_replica(function->code[pc]))
                CHECK(xr_rbc_op_replicated(xr_rbc_word_op(function->code[pc])) && !replica_consumed(function, pc));
    }
}

/* The smallest jump-closed range holding a word with `marker`, as function
 * and range; that is the innermost loop around the marker. */
static bool replica_innermost(const XrRbcModule *module, XrRbcOp marker, size_t *function, ReplicaLoop *loop) {
    size_t best = SIZE_MAX;
    for (size_t f = 0; f < module->function_count; ++f) {
        ReplicaLoop loops[64];
        size_t count = replica_loops(&module->functions[f], loops, 64);
        for (size_t l = 0; l < count; ++l) {
            bool holds = false;
            for (size_t pc = loops[l].first; pc <= loops[l].last; ++pc)
                holds |= xr_rbc_word_op(module->functions[f].code[pc]) == marker;
            if (!holds || loops[l].last - loops[l].first >= best) continue;
            best = loops[l].last - loops[l].first;
            *function = f;
            *loop = loops[l];
        }
    }
    return best != SIZE_MAX;
}

/* Occurrences of op that dispatch on their own inside the innermost loop
 * around marker, and how many distinct copies they use. */
static void replica_spread(const XrRbcModule *module, XrRbcOp marker, XrRbcOp op,
    uint32_t *occurrences, uint32_t *distinct) {
    size_t f = 0;
    ReplicaLoop loop = {0};
    CHECK(replica_innermost(module, marker, &f, &loop));
    const XrRbcFunction *function = &module->functions[f];
    uint32_t seen = 0;
    *occurrences = 0;
    for (size_t pc = loop.first; pc <= loop.last; ++pc) {
        if (xr_rbc_word_op(function->code[pc]) != op || replica_consumed(function, pc)) continue;
        ++*occurrences;
        seen |= 1u << xr_rbc_word_replica(function->code[pc]);
    }
    *distinct = 0;
    for (uint32_t r = 0; r <= XR_RBC_REPLICAS; ++r) *distinct += (seen >> r) & 1u;
}

/* The copy of the backward jump closing the innermost loop around marker. */
static uint32_t replica_back_edge(const XrRbcModule *module, XrRbcOp marker) {
    size_t f = 0;
    ReplicaLoop loop = {0};
    CHECK(replica_innermost(module, marker, &f, &loop));
    return xr_rbc_word_replica(module->functions[f].code[loop.last]);
}

/* An assertion that holds runs a test and a jump. The words that take its
 * message and report it are all between that jump and its target. */
static void held_assertions(void) {
    XrRbcProgram *program = callable_lowered(lower(
        "fn checked(n: i64) -> i64 {\n"
        "    var total = 0\n"
        "    var small = true\n"
        "    for (i in 0..n) {\n"
        "        assert(i < n)\n"
        "        assert(total != -1, \"total\")\n"
        "        assert(small, \"small\")\n"
        "        assert(3 <= n, \"three\")\n"
        "        total = total + i\n"
        "        small = total < 1000\n"
        "    }\n"
        "    return total\n"
        "}\n"
        "assert(checked(4) == 6)\n", false));
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t checked = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *values = xr_rbc_module_value_code(module, f);
        size_t reports = 0, ran = 0;
        for (size_t pc = 0; values && pc < function->code_count; ++pc) {
            const uint32_t word = function->code[pc], op = xr_rbc_word_op(word);
            const int64_t offset = (int64_t)(word >> 8);
            size_t end = pc + 1;
            if (op == XR_RBC_JMP && offset <= XR_RBC_JUMP_MAX) end += (size_t)offset;
            size_t held = 0;
            for (size_t at = pc + 1; at < end; ++at)
                held += xr_rbc_word_op(function->code[at]) == XR_RBC_VALUE_ACCESS &&
                    values->accesses[function->code[at] >> 16].operation == XR_RBC_VALUE_ASSERT_CONDITION;
            reports += held == 1;
            ran += op == XR_RBC_VALUE_ACCESS;
            if (held == 1) pc = end - 1;
        }
        CHECK(reports != 4 || !ran);
        checked += reports == 4;
    }
    CHECK(checked == 1);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
    xr_rbc_program_destroy(program);
}

/* Every word back on its base handler: the copies must not change a result. */
static void replica_reset(XrRbcProgram *program) {
    const XrRbcModule *module = xr_rbc_program_view(program);
    for (size_t f = 0; f < module->function_count; ++f) {
        uint32_t *words = (uint32_t *)(void *)module->functions[f].code;
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc) words[pc] = xr_rbc_word_base(words[pc]);
    }
}

/* Repeated opcodes inside one loop body run on distinct dispatch copies, so
 * each copy's indirect jump has one successor. Inner loops choose first;
 * jump pairs that comparisons consume and EQI folded into a float comparison
 * keep the base handler; more occurrences than free copies share one. */
static void dispatch_replicas(void) {
    XrRbcProgram *program = callable(
        "fn run(n:i64)->i64 {\n"
        "    var t=0\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        var i=0\n"
        "        while (i<8) {\n"
        "            t=t+i*3+1\n"
        "            i=i+1\n"
        "        }\n"
        "        r=r+1\n"
        "    }\n"
        "    var f=0.5\n"
        "    var k=0\n"
        "    while (k<n) {\n"
        "        if (f<2.0) {t=t+1}\n"
        "        f=f+0.25\n"
        "        k=k+1\n"
        "    }\n"
        "    return t\n"
        "}\nrun(3)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    uint32_t occurrences = 0, distinct = 0;
    replica_words(module);
    replica_spread(module, XR_RBC_MULI, XR_RBC_ADDI, &occurrences, &distinct);
    CHECK(occurrences == 2 && distinct == 2);
    /* 92 per outer turn; f stays below 2.0 for the first six turns. */
    CHECK(run(program, 3) == 3 * 92 + 3 && run(program, 10) == 10 * 92 + 6);
    replica_reset(program);
    CHECK(run(program, 3) == 3 * 92 + 3 && run(program, 10) == 10 * 92 + 6);
    xr_rbc_program_destroy(program);

    program = callable(
        "fn many(n:i64)->i64 {\n"
        "    var a=0\n    var b=0\n    var c=0\n    var d=0\n    var e=0\n    var g=0\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        a=a+1\n        b=b+2\n        c=c+3\n        d=d+4\n        e=e+5\n        g=g+6\n"
        "        i=i+1\n"
        "    }\n"
        "    return a+b+c+d+e+g\n"
        "}\nmany(4)\n");
    module = xr_rbc_program_view(program);
    replica_words(module);
    replica_spread(module, XR_RBC_ADDI, XR_RBC_ADDI, &occurrences, &distinct);
    CHECK(occurrences == 7 && distinct == 1);
    CHECK(run(program, 4) == 4 * 21 && run(program, 7) == 7 * 21);
    replica_reset(program);
    CHECK(run(program, 4) == 4 * 21);
    xr_rbc_program_destroy(program);

    /* The inlined helper's loop is emitted after the caller's loop yet runs
     * inside it, so the two back edges are one loop nest and must not share
     * a copy. */
    program = callable_inlined(
        "fn mark(flags:move Array<i64>,p:i64,n:i64)->Array<i64> {\n"
        "    var f=move flags\n"
        "    var m=p*p\n"
        "    while (m<=n) {\n"
        "        f[m]=0\n"
        "        m=m+p\n"
        "    }\n"
        "    return f\n"
        "}\n"
        "fn count(n:i64)->i64 {\n"
        "    var flags:Array<i64>=[]\n"
        "    var i=0\n"
        "    while (i<=n) {\n"
        "        flags.push(1)\n"
        "        i=i+1\n"
        "    }\n"
        "    var c=0\n"
        "    var p=2\n"
        "    while (p<=n) {\n"
        "        if (flags[p]==1) {\n"
        "            c=c+1\n"
        "            flags=mark(move flags,p,n)\n"
        "        }\n"
        "        p=p+1\n"
        "    }\n"
        "    return c\n"
        "}\ncount(100)\n");
    module = xr_rbc_program_view(program);
    replica_words(module);
    CHECK(replica_back_edge(module, XR_RBC_ARRAY_HELD_SET) != replica_back_edge(module, XR_RBC_ARRAY_HELD_GET));
    CHECK(run(program, 100) == 25 && run(program, 1000) == 168);
    replica_reset(program);
    CHECK(run(program, 1000) == 168);
    xr_rbc_program_destroy(program);
}

/* Owner calls reuse a retired activation of the callee and copy formals by
 * a plan made at emission. Recursion keeps one activation per depth, a call
 * with more formals than a plan holds resolves them each time, and a callee
 * with owners of its own still enters its Frame. */
static void owner_call_reuse(void) {
    XrRbcProgram *program = callable(
        "fn deep(a:move Array<i64>,d:i64)->Array<i64> {\n"
        "    var b=move a\n"
        "    if (d>0) { b=deep(move b,d-1) }\n"
        "    b[d%len(b)]=b[d%len(b)]+d\n"
        "    return b\n"
        "}\n"
        "fn wide(a:move Array<i64>,p1:i64,p2:i64,p3:i64,p4:i64,p5:i64,p6:i64,p7:i64,p8:i64,p9:i64)->Array<i64> {\n"
        "    var b=move a\n"
        "    b[0]=b[0]+p1+p2+p3+p4+p5+p6+p7+p8+p9\n"
        "    return b\n"
        "}\n"
        "fn named(a:move Array<i64>,n:i64)->Array<i64> {\n"
        "    var b=move a\n"
        "    const s=\"k\"+\"v\"\n"
        "    b[1]=b[1]+len(s)*n\n"
        "    return b\n"
        "}\n"
        "fn run(n:i64)->i64 {\n"
        "    var a:Array<i64>=[0,0,0]\n"
        "    var r=0\n"
        "    while (r<n) {\n"
        "        a=deep(move a,r%5)\n"
        "        a=wide(move a,1,2,3,4,5,6,7,8,r)\n"
        "        a=named(move a,r)\n"
        "        r=r+1\n"
        "    }\n"
        "    return a[0]*1000000+a[1]*1000+a[2]\n"
        "}\nrun(3)\n");
    size_t planned = 0;
    const XrRbcModule *module = xr_rbc_program_view(program);
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        for (size_t pc = 0; code && pc < module->functions[f].code_count; ++pc) {
            uint32_t word = module->functions[f].code[pc];
            if (xr_rbc_word_op(word) == XR_RBC_OWNER_CALL && code->call_plans && code->call_plans[word >> 16].callee)
                ++planned;
        }
    }
    CHECK(planned >= 3);
    /* Per round r: deep adds 0..r%5 spread over the three cells, wide adds
     * 36+r to cell 0 and named adds 2r to cell 1. */
    int64_t cells[3] = {0, 0, 0};
    for (int64_t r = 0; r < 7; ++r) {
        for (int64_t d = 0; d <= r % 5; ++d) cells[d % 3] += d;
        cells[0] += 36 + r;
        cells[1] += 2 * r;
    }
    CHECK(run(program, 7) == (uint64_t)(cells[0] * 1000000 + cells[1] * 1000 + cells[2]));
    xr_rbc_program_destroy(program);
}

/* A Map read whose Map and key reach an inner loop unchanged keeps its
 * first result for that entry of the loop, whether the key is a literal made
 * inside the loop or a value from before it. Each entry reads its own Map;
 * a read of a Map the loop writes is not kept. */
static void kept_map_reads(void) {
    XrRbcProgram *program = callable(
        "fn kept(n:i64)->i64 {\n"
        "    const k=\"y\"\n"
        "    var t=0\n"
        "    var r=0\n"
        "    while (r<3) {\n"
        "        const m={\"x\": 2+r*10, \"y\": 3}\n"
        "        var i=0\n"
        "        while (i<n) {\n"
        "            t=t+m[\"x\"]+m[k]\n"
        "            i=i+1\n"
        "        }\n"
        "        r=r+1\n"
        "    }\n"
        "    return t\n"
        "}\nkept(2)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t counts[XR_RBC_OP_COUNT] = {0};
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc)
            ++counts[xr_rbc_word_op(module->functions[f].code[pc])];
    CHECK(counts[XR_RBC_MAP_MEMO] == 2 && counts[XR_RBC_MAP_MEMO_KEEP] == 2);
    CHECK(run(program, 2) == 90 && run(program, 0) == 0 && run(program, 4) == 180);
    xr_rbc_program_destroy(program);

    program = callable(
        "fn written(n:i64)->i64 {\n"
        "    var m={\"x\": 2}\n"
        "    var t=0\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        t=t+m[\"x\"]\n"
        "        m[\"x\"]=i\n"
        "        i=i+1\n"
        "    }\n"
        "    return t\n"
        "}\nwritten(3)\n");
    module = xr_rbc_program_view(program);
    size_t kept = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc)
            kept += xr_rbc_word_op(module->functions[f].code[pc]) == XR_RBC_MAP_MEMO;
    CHECK(!kept && run(program, 3) == 3 && run(program, 1) == 2);
    xr_rbc_program_destroy(program);
}

/* Inside one block a repeated held read shares the earlier result until a
 * write intervenes, x*7 - x*4 becomes one product, and an unused read still
 * checks its index. */
static void numbered_values(void) {
    XrRbcProgram *program = callable(
        "fn bits(n:i64)->i64 {\n"
        "    var a:Array<i64>=[1,2,3,4]\n"
        "    var i=0\n"
        "    var t=0\n"
        "    while (i<len(a)) {\n"
        "        a[i]=a[i]*7-a[i]*4+1\n"
        "        const before=a[i]\n"
        "        a[i]=before+n\n"
        "        t=t+a[i]+before\n"
        "        i=i+1\n"
        "    }\n"
        "    return t\n"
        "}\nbits(5)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t gets = 0, products = 0, other_products = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        for (size_t pc = 0; pc < module->functions[f].code_count; ++pc) {
            uint32_t word = module->functions[f].code[pc], op = xr_rbc_word_op(word);
            gets += op == XR_RBC_ARRAY_HELD_GET;
            if (op == XR_RBC_MULI) {
                if ((word >> 24) == 3) ++products; else ++other_products;
            }
            other_products += op == XR_RBC_MUL;
        }
    CHECK(gets == 3 && products == 1 && !other_products);
    CHECK(run(program, 5) == 88 && run(program, 0) == 68);
    xr_rbc_program_destroy(program);

    program = callable(
        "fn unused(n:i64)->i64 {\n"
        "    var a:Array<i64>=[1,2]\n"
        "    var i=0\n"
        "    while (i<1) {\n"
        "        const ignored=a[n]*0\n"
        "        i=i+1\n"
        "    }\n"
        "    return i\n"
        "}\nunused(1)\n");
    uint64_t argument = 1, bits = 0;
    CHECK(execute(program, &argument, 1, &bits) == XR_RBC_OK && bits == 1);
    argument = 5;
    VM_FATAL(execute(program, &argument, 1, &bits),
        "[Uncaught Panic] E0430: array index out of range: 5 (length 2)\n");
    xr_rbc_program_destroy(program);

    /* A successful first read proves nothing about a different index.
     * The repeated same-index pair still has to keep its first check. */
    program = callable(
        "fn adjacent(n:i64)->i64 {\n"
        "    var a:Array<i64>=[1,2,3]\n"
        "    var i=0\n"
        "    var t=0\n"
        "    while (i<1) {\n"
        "        t=a[n]+a[n]+a[n+1]\n"
        "        i=i+1\n"
        "    }\n"
        "    return t\n"
        "}\nadjacent(1)\n");
    argument = 1;
    CHECK(execute(program, &argument, 1, &bits) == XR_RBC_OK && bits == 7);
    argument = 2;
    VM_FATAL(execute(program, &argument, 1, &bits),
        "[Uncaught Panic] E0430: array index out of range: 3 (length 3)\n");
    argument = 3;
    VM_FATAL(execute(program, &argument, 1, &bits),
        "[Uncaught Panic] E0430: array index out of range: 3 (length 3)\n");
    argument = 0;
    CHECK(execute(program, &argument, 1, &bits) == XR_RBC_OK && bits == 4);
    xr_rbc_program_destroy(program);
}

static void local_array_updates(void) {
    XrRbcProgram *program = callable(
        "fn bump(x:i64)->i64 {\n"
        "    return x*3+1\n"
        "}\n"
        "fn updates(n:i64)->i64 {\n"
        "    var a:Array<i64>=[]\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        a.push(bump(i))\n"
        "        i=i+1\n"
        "    }\n"
        "    i=0\n"
        "    while (i<n) {\n"
        "        a[i]=bump(a[i])\n"
        "        i=i+1\n"
        "    }\n"
        "    var s=0\n"
        "    i=0\n"
        "    while (i<n) {\n"
        "        s=s+a[i]\n"
        "        i=i+1\n"
        "    }\n"
        "    return s\n"
        "}\nupdates(5)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcFunction *entry = &module->functions[0];
    uint32_t *words = (uint32_t *)(void *)entry->code;
    size_t sets = 0, pushes = 0, legacy = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t op = xr_rbc_word_op(words[pc]);
        sets += op == XR_RBC_ARRAY_HELD_SET; pushes += op == XR_RBC_ARRAY_HELD_PUSH;
        legacy += op == XR_RBC_OWNER_BINDING_MOVE;
    }
    CHECK(sets == 1 && pushes == 1 && !legacy);
    uint64_t argument = 5;
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program), &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    for (size_t pc = 0; pc + 1 < entry->code_count; ++pc) {
        uint32_t original = words[pc], op = xr_rbc_word_op(original);
        if (op != XR_RBC_ARRAY_HELD_SET && op != XR_RBC_ARRAY_HELD_PUSH) continue;
        uint32_t completion = words[pc + 1];
        words[pc] = (original & ~255u) | (op == XR_RBC_ARRAY_HELD_SET ? XR_RBC_ARRAY_HELD_SET_U8 : XR_RBC_ARRAY_HELD_PUSH_U8);
        CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
            &execution) == XR_RBC_INVALID && !execution);
        words[pc] = original;
        words[pc + 1] = (completion & ~255u) | XR_RBC_OWNER_DROP;
        CHECK(xr_rbc_module_prepare(module, 0, &argument, 1, xr_rbc_program_locations(program),
            &execution) == XR_RBC_INVALID && !execution);
        words[pc + 1] = completion;
    }
    CHECK(run(program, 5) == 110 && run(program, 100) == 44950);
    xr_rbc_program_destroy(program);
}

/* A push of an inline class element carries its local operation ordinal and
 * keeps the generic word. */
static void inline_array_push_generic(void) {
    XrRbcProgram *program = callable(
        "class Box {\n"
        "    private v: i64\n"
        "    init(v: i64) { this.v = v }\n"
        "    value() -> i64 { return this.v }\n"
        "}\n"
        "fn boxes(n:i64)->i64 {\n"
        "    var xs:Array<Box>=[]\n"
        "    var i=0\n"
        "    while (i<n) {\n"
        "        xs.push(Box(i))\n"
        "        i=i+1\n"
        "    }\n"
        "    var s=0\n"
        "    i=0\n"
        "    while (i<n) {\n"
        "        s=s+xs[i].value()\n"
        "        i=i+1\n"
        "    }\n"
        "    return s\n"
        "}\nboxes(5)\n");
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, 0);
    const XrRbcFunction *entry = &module->functions[0];
    size_t pushes = 0;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t word = entry->code[pc];
        if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS || (word >> 16) >= code->access_count) continue;
        XrRbcValueAccess access = code->accesses[word >> 16];
        pushes += access.operation == XR_RBC_VALUE_ARRAY && access.index == XR_LIR_ARRAY_OP_PUSH && access.other;
    }
    CHECK(pushes == 1 && run(program, 5) == 10 && run(program, 100) == 4950);
    xr_rbc_program_destroy(program);
}

static const char i64_equality_source[] =
    "fn equality(x:i64,y:i64)->i64{if(x==y){return 1}\n"
    "if(x!=y){return 2}\nreturn 3}\nprint(equality(1,2))\n";

static void i64_equality(void) {
    static const uint64_t vectors[][3] = {
        {0,0,1},{1,2,2},{1,1,1},{0,UINT64_MAX,2},{UINT64_MAX,UINT64_MAX,1},
        {UINT64_C(0x8000000000000000),UINT64_C(0x8000000000000000),1},
        {UINT64_C(0x8000000000000000),INT64_MAX,2},{INT64_MAX,INT64_MAX,1}
    };
    XrRbcProgram *program = callable(i64_equality_source);
    for (unsigned i=0;i<sizeof(vectors)/sizeof(*vectors);++i) {
        uint64_t result = 99;
        CHECK(execute(program,vectors[i],2,&result) == XR_RBC_OK && result == vectors[i][2]);
    }
    xr_rbc_program_destroy(program);
}

static uint32_t equality_callee(XrLirModule *module) {
    uint32_t selected = 0, mask = 0, comparisons = 0;
    for (uint32_t n=0;n<xr_lir_function_count(module);++n) {
        XrLirFunction f; XrLirFunctionView fv;
        OK(xr_lir_function_at(module,n,&f)); OK(xr_lir_function_view(module,f,&fv));
        for (uint32_t b=0;b<fv.block_count;++b) {
            XrLirBlock block; XrLirBlockView bv;
            OK(xr_lir_block_at(module,f,b,&block)); OK(xr_lir_block_view(module,block,&bv));
            for (uint32_t i=0;i<bv.instruction_count;++i) {
                XrLirInstructionView v; OK(xr_lir_instruction_view(module,block,i,&v));
                if (v.op!=XR_LIR_ICMP) continue;
                CHECK((!selected || selected==f.id) && fv.parameter_count==2 &&
                    fv.parameter_types[0]==XR_LIR_I64 && fv.parameter_types[1]==XR_LIR_I64 &&
                    fv.result==XR_LIR_I64 && (v.predicate==XR_LIR_EQ || v.predicate==XR_LIR_NE));
                selected=f.id;mask|=1u<<v.predicate;++comparisons;
            }
        }
    }
    CHECK(selected && comparisons==2 && mask==((1u<<XR_LIR_EQ)|(1u<<XR_LIR_NE)));
    return selected;
}

static void i64_equality_c(const char *path) {
    XrLirLowered local=lower(i64_equality_source,true);
    CHECK(equality_callee(local.module)==local.entry.id);xr_lir_lowered_free(&local);
    XrLirLowered whole=lower(i64_equality_source,false);
    uint32_t callee=equality_callee(whole.module);
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request={whole.module,whole.entry,resources,"source-i64-equality",NULL};
    XrLirCOutput output={0};CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK);
    xr_lir_lowered_free(&whole);xr_compile_resources_release(resources);
    FILE *file=fopen(path,"wb");CHECK(file);
    CHECK(fwrite(output.bytes,1,output.length,file)==output.length && fclose(file)==0);
    xr_lir_c_output_free(&output);
    printf("{\"callee\":%u,\"sourceLocalBothPredicates\":true,\"sourceWholeBothPredicates\":true}\n",callee);
}

static void i64_identity_cast(void) {
    XrLirLowered lowered = lower("fn identity(x:i64)->i64{\nreturn x as i64\n}\nidentity(17)\n", true);
    XrLirFunction selected = lowered.entry;
    XrLirFunctionView function;
    OK(xr_lir_function_view(lowered.module, selected, &function));
    for (uint32_t b = 0; b < function.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        OK(xr_lir_block_at(lowered.module, selected, b, &block));
        OK(xr_lir_block_view(lowered.module, block, &view));
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView instruction;
            OK(xr_lir_instruction_view(lowered.module, block, n, &instruction));
            CHECK(instruction.op != XR_LIR_INTCAST);
        }
    }
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, selected, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lowered);
    const uint64_t values[] = {0, 1, INT64_MAX, UINT64_C(0x8000000000000000),
        UINT64_MAX, UINT64_C(0xa5a55a5adeadbeef)};
    for (size_t n = 0; n < sizeof(values) / sizeof(values[0]); ++n)
        CHECK(run(program, values[n]) == values[n]);
    xr_rbc_program_destroy(program);
}

static void metadata_lifetime(void) {
    XrLirLowered lowered = lower("fn value(x:i64)->i64{return x+1}\nvalue(9)\n", false);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    XrtLocationOwner *owner = xr_rbc_program_locations(program);
    CHECK(owner && xrt_locations_count(owner) && xrt_locations_retain(owner));
    XrtSourceLocation expected = *xrt_locations_get(owner, 1);
    char *path = xr_malloc(expected.path_length);
    CHECK(path);
    memcpy(path, expected.path, expected.path_length);
    // Source/session were retired by lower; now retire the last producer too.
    xr_lir_lowered_free(&lowered);
    uint64_t result = UINT64_MAX;
    CHECK(execute(program, NULL, 0, &result) == XR_RBC_OK && result == 0);
    xr_rbc_program_destroy(program);
    const XrtSourceLocation *actual = xrt_locations_get(owner, 1);
    CHECK(actual && actual->path_length == expected.path_length &&
        !memcmp(actual->path, path, actual->path_length));
    CHECK(actual->line == expected.line && actual->column == expected.column &&
        actual->end_line == expected.end_line && actual->end_column == expected.end_column);
    xr_free(path);
    xrt_locations_release(owner);
}

static void numerical_oracles(void) {
    XrRbcProgram *fib = callable("fn fib(n:i64)->i64{if(n<2){return n}\n"
        "return fib(n-1)+fib(n-2)}\nprint(fib(10))\n");
    CHECK(run(fib, 0) == 0 && run(fib, 1) == 1 && run(fib, 10) == 55);
    xr_rbc_program_destroy(fib);
    XrRbcProgram *sum = callable("fn sum(n:i64)->i64{var i=0\nvar total=0\n"
        "while(i<n){total=total+i\ni=i+1}\nreturn total}\nprint(sum(20))\n");
    CHECK(run(sum, 0) == 0 && run(sum, 1) == 0 && run(sum, 20) == 190 &&
        run(sum, 1000) == 499500);
    xr_rbc_program_destroy(sum);
    XrRbcProgram *swap = callable("fn swap(n:i64)->i64{var a=1\nvar b=2\nvar i=0\n"
        "while(i<n){const t=a\na=b\nb=t\ni=i+1}\nreturn a*10+b}\nprint(swap(3))\n");
    CHECK(run(swap, 0) == 12 && run(swap, 1) == 21 && run(swap, 3) == 21);
    xr_rbc_program_destroy(swap);
    XrRbcProgram *calls = callable("fn two(a:i64,b:i64)->i64{return a*10+b}\n"
        "fn zero()->i64{return 7}\nfn value(n:i64)->i64{return two(n,n+1)+zero()}\n"
        "print(value(2))\n");
    CHECK(run(calls, 2) == 30 && run(calls, 4) == 52);
    xr_rbc_program_destroy(calls);
}

static void actual_entry_and_refusal(void) {
    XrLirLowered lowered = lower("fn main()->i64{print(99)\nreturn 7}\n", false);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, &diagnostic) ==
        XR_RBC_COMPILE_OK && program);
    xr_lir_lowered_free(&lowered);
    uint64_t result = UINT64_MAX;
    CHECK(execute(program, NULL, 0, &result) == XR_RBC_OK && result == 0);
    xr_rbc_program_destroy(program);

    const char *conversions[] = {
        "print(1)\nfn value(x:i64)->f64{return x as f64}\nprint(2)\nvalue(3)\n",
        "fn value(x:i64)->f64{\nreturn x as f64\n}\nvalue(3)\n"
    };
    for (size_t n = 0; n < sizeof(conversions) / sizeof(conversions[0]); ++n) {
        lowered = lower(conversions[n], false);
        program = NULL;
        CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, &diagnostic) ==
            XR_RBC_COMPILE_OK && program);
        xr_lir_lowered_free(&lowered);
        result = UINT64_MAX;
        CHECK(execute(program, NULL, 0, &result) == XR_RBC_OK && result == 0);
        xr_rbc_program_destroy(program);
        program = callable(conversions[n]);
        CHECK(run(program, 3) == UINT64_C(0x4008000000000000));
        CHECK(run(program, (uint64_t) -INT64_C(3)) == UINT64_C(0xc008000000000000));
        xr_rbc_program_destroy(program);
    }
    program = callable("fn value(x:f64)->f64{\nreturn x as f64\n}\nvalue(3.0)\n");
    CHECK(run(program, UINT64_C(0xc008000000000000)) == UINT64_C(0xc008000000000000));
    xr_rbc_program_destroy(program);
}

static void f64_transport(void) {
    XrLirLowered whole = lower("fn identity(x:f64)->f64{return x}\nidentity(1.25)\n", false);
    XrRbcProgram *entry = NULL;
    CHECK(xr_rbc_compile(whole.module, whole.entry, &entry, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&whole);
    uint64_t entry_result = UINT64_MAX;
    CHECK(execute(entry, NULL, 0, &entry_result) == XR_RBC_OK && entry_result == 0);
    xr_rbc_program_destroy(entry);
    XrRbcProgram *identity = callable("fn identity(x:f64)->f64{return x}\nidentity(1.25)\n");
    XrRbcProgram *swap = callable("fn swap(x:f64,y:f64)->f64{var a=x\nvar b=y\nvar i=0\n"
        "while(i<3){const t=a\na=b\nb=t\ni=i+1}\nreturn b}\nswap(1.0,2.0)\n");
    XrRbcProgram *recurse = callable("fn echo(n:i64,x:f64)->f64{if(n==0){return x}\n"
        "return echo(n-1,x)}\necho(32,1.0)\n");
    const uint64_t cases[] = {0, UINT64_C(0x8000000000000000),
        UINT64_C(0x3ff0000000000000), UINT64_C(0xbff0000000000000),
        1, UINT64_C(0x8000000000000001), UINT64_C(0x7ff0000000000000),
        UINT64_C(0xfff0000000000000), UINT64_C(0x7ff8000000000000),
        UINT64_C(0x7ff8deadbeef1234), UINT64_C(0x7ff0000000000001),
        UINT64_C(0xfff0000000000001)};
    const int modes[] = {FE_TONEAREST};
    fenv_t original;
    CHECK(fegetenv(&original) == 0);
#if defined(XR_ARCH_X86_64)
    unsigned original_control = _mm_getcsr();
    const unsigned control_cases = 4;
#else
    const unsigned control_cases = 1;
#endif
    for (size_t mode = 0; mode < sizeof(modes) / sizeof(modes[0]); ++mode) {
        CHECK(fesetround(modes[mode]) == 0);
        for (unsigned control = 0; control < control_cases; ++control) {
            CHECK(feclearexcept(FE_ALL_EXCEPT) == 0 && feraiseexcept(FE_INEXACT) == 0);
#if defined(XR_ARCH_X86_64)
            unsigned mask = (1u << 6) | (1u << 15);
            _mm_setcsr((_mm_getcsr() & ~mask) | ((control & 1u) << 6) |
                (((control >> 1) & 1u) << 15));
            unsigned expected_control = _mm_getcsr();
#endif
            for (size_t n = 0; n < sizeof(cases) / sizeof(cases[0]); ++n) {
                uint64_t value = cases[n], result = ~value;
                CHECK(execute(identity, &value, 1, &result) == XR_RBC_OK &&
                    result == value);
                uint64_t arguments[] = {value, cases[(n + 1) % (sizeof(cases) / sizeof(cases[0]))]};
                result = ~value;
                CHECK(execute(swap, arguments, 2, &result) == XR_RBC_OK &&
                    result == value);
                arguments[0] = 32;
                arguments[1] = value;
                result = ~value;
                CHECK(execute(recurse, arguments, 2, &result) == XR_RBC_OK &&
                    result == value);
                CHECK(fegetround() == modes[mode]);
#if defined(XR_ARCH_X86_64)
                CHECK((_mm_getcsr() & ~0x3fu) == (expected_control & ~0x3fu));
#endif
            }
        }
    }
    CHECK(fesetenv(&original) == 0);
#if defined(XR_ARCH_X86_64)
    _mm_setcsr(original_control);
#endif
    xr_rbc_program_destroy(identity);
    xr_rbc_program_destroy(swap);
    xr_rbc_program_destroy(recurse);
}

static const char f64_negation_source[] =
    "fn negate(x:f64)->f64{return -x}\nnegate(1.25)\n";

static void f64_negation(void) {
    static const uint64_t vectors[][2] = {
#define XR_FNEG(input, expected) {UINT64_C(0x##input),UINT64_C(0x##expected)},
#include "f64_negate_vectors.def"
#undef XR_FNEG
    };
    XrRbcProgram *program = callable(f64_negation_source);
    const int modes[] = {FE_TONEAREST};
    fenv_t original; CHECK(fegetenv(&original) == 0);
#if defined(XR_ARCH_X86_64)
    unsigned original_control = _mm_getcsr();
    const unsigned control_cases = 1;
#else
    const unsigned control_cases = 1;
#endif
    for (unsigned m=0;m<1;++m) for (unsigned c=0;c<control_cases;++c) {
        CHECK(fesetround(modes[m]) == 0 && feclearexcept(FE_ALL_EXCEPT) == 0 &&
            feraiseexcept(FE_INEXACT) == 0);
#if defined(XR_ARCH_X86_64)
        unsigned mask = (1u<<6)|(1u<<15);
        _mm_setcsr((_mm_getcsr() & ~mask) | ((c&1u)<<6) | (((c>>1)&1u)<<15));
        unsigned expected_control = _mm_getcsr();
#endif
        for (unsigned i=0;i<sizeof(vectors)/sizeof(*vectors);++i) {
            CHECK(float_runtime_equal(run(program,vectors[i][0]), vectors[i][1]));
            CHECK(fegetround() == modes[m]);
#if defined(XR_ARCH_X86_64)
            CHECK((_mm_getcsr() & ~0x3fu) == (expected_control & ~0x3fu));
#endif
        }
    }
    CHECK(fesetenv(&original) == 0);
#if defined(XR_ARCH_X86_64)
    _mm_setcsr(original_control);
#endif
    uint64_t input = UINT64_C(0xfff0000000000001);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program,&input,1,&execution) == XR_RBC_OK);
    input = 0;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_execution_free(&execution); xr_rbc_program_destroy(program);
    uint64_t result = 0;
    CHECK(xr_rbc_outcome_bits(outcome,&result) && float_runtime_equal(result, UINT64_C(0x7ff8000000000000)));
    xr_rbc_outcome_free(&outcome);
}

static uint32_t negation_callee(XrLirModule *module) {
    uint32_t selected = 0;
    for (uint32_t n = 0; n < xr_lir_function_count(module); ++n) {
        XrLirFunction f; XrLirFunctionView fv;
        OK(xr_lir_function_at(module,n,&f)); OK(xr_lir_function_view(module,f,&fv));
        for (uint32_t b = 0; b < fv.block_count; ++b) {
            XrLirBlock block; XrLirBlockView bv;
            OK(xr_lir_block_at(module,f,b,&block)); OK(xr_lir_block_view(module,block,&bv));
            for (uint32_t i = 0; i < bv.instruction_count; ++i) {
                XrLirInstructionView v; OK(xr_lir_instruction_view(module,block,i,&v));
                if (v.op != XR_LIR_FNEG) continue;
                CHECK(!selected && fv.parameter_count == 1 && fv.parameter_types[0] == XR_LIR_F64 &&
                    fv.result == XR_LIR_F64 && v.type == XR_LIR_F64 && v.operand_count == 1 &&
                    v.operands[0] == fv.parameters[0] && v.source.line == 1);
                selected = f.id;
            }
        }
    }
    CHECK(selected);
    return selected;
}

static void f64_negation_c(const char *path) {
    XrLirLowered local = lower(f64_negation_source,true);
    CHECK(negation_callee(local.module) == local.entry.id);
    xr_lir_lowered_free(&local);
    XrLirLowered whole = lower(f64_negation_source,false);
    uint32_t callee = negation_callee(whole.module);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits,&resources) == XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request = {whole.module,whole.entry,resources,"source-fneg",NULL};
    XrLirCOutput output = {0};
    CHECK(xr_lir_emit_c(&request,&output,NULL) == XR_LIR_C_OK);
    xr_lir_lowered_free(&whole); xr_compile_resources_release(resources);
    FILE *file = fopen(path,"wb"); CHECK(file);
    CHECK(fwrite(output.bytes,1,output.length,file) == output.length && fclose(file) == 0);
    xr_lir_c_output_free(&output);
    printf("{\"callee\":%u,\"sourceLocalFneg\":true,\"sourceWholeFneg\":true}\n",callee);
}

static const char f64_arithmetic_source[] =
    "fn arithmetic(op:i64,x:f64,y:f64)->f64{if(op==0){return x+y}\n"
    "if(op==1){return x-y}\nif(op==2){return x*y}\nif(op==4){return x*y-1.0}\nreturn x/y}\n"
    "arithmetic(0,1.25,2.5)\n";
static const char f64_relations_source[] =
    "fn relations(x:f64,y:f64)->i64{var flags=0\n"
    "if(x==y){flags=flags+1}\nif(x!=y){flags=flags+2}\nif(x<y){flags=flags+4}\n"
    "if(x<=y){flags=flags+8}\nif(x>y){flags=flags+16}\nif(x>=y){flags=flags+32}\n"
    "return flags}\nprint(relations(1.0,2.0))\n";

static void f64_family(void) {
    XrRbcProgram *arithmetic=callable(f64_arithmetic_source),*relations=callable(f64_relations_source);
    const int modes[]={FE_TONEAREST};
    fenv_t original;CHECK(fegetenv(&original)==0);
#if defined(XR_ARCH_X86_64)
    unsigned original_control=_mm_getcsr();const unsigned control_cases=1;
#else
    const unsigned control_cases=1;
#endif
    for(unsigned m=0;m<1;++m)for(unsigned c=0;c<control_cases;++c) {
        CHECK(fesetround(modes[m])==0 && feclearexcept(FE_ALL_EXCEPT)==0 && feraiseexcept(FE_INEXACT)==0);
#if defined(XR_ARCH_X86_64)
        unsigned mask=(1u<<6)|(1u<<15);
        _mm_setcsr((_mm_getcsr()&~mask)|((c&1u)<<6)|(((c>>1)&1u)<<15));
        unsigned control=_mm_getcsr();
#endif
        uint32_t arithmetic_count=0,relation_count=0;
        for(unsigned i=0;i<sizeof(float_arithmetic_witnesses)/sizeof(*float_arithmetic_witnesses);++i) {
            if(float_arithmetic_witnesses[i].width!=64)continue;
            uint64_t args[]={float_arithmetic_witnesses[i].operation,
                float_arithmetic_witnesses[i].left,float_arithmetic_witnesses[i].right},result=0;
            CHECK(execute(arithmetic,args,3,&result)==XR_RBC_OK && float_runtime_equal(result,float_arithmetic_witnesses[i].expected));
            CHECK(fegetround()==modes[m]);
#if defined(XR_ARCH_X86_64)
            CHECK((_mm_getcsr() & ~0x3fu)==(control & ~0x3fu));
#endif
            ++arithmetic_count;
        }
        for(unsigned a=0;a<26;++a)for(unsigned b=0;b<26;++b) {
            uint64_t args[]={float_order_witnesses[a].bits,float_order_witnesses[b].bits},result=0;
            CHECK(execute(relations,args,2,&result)==XR_RBC_OK && result==float_relation_mask(a,b));
            CHECK(fegetround()==modes[m]);
#if defined(XR_ARCH_X86_64)
            CHECK((_mm_getcsr() & ~0x3fu)==(control & ~0x3fu));
#endif
            ++relation_count;
        }
        CHECK(arithmetic_count==3216 && relation_count==676);
        uint64_t no_fma[]={4,UINT64_C(0x3ff0000000000001),UINT64_C(0x3feffffffffffffe)},unfused=99;
        CHECK(execute(arithmetic,no_fma,3,&unfused)==XR_RBC_OK && unfused==0);
    }
    CHECK(fesetenv(&original)==0);
#if defined(XR_ARCH_X86_64)
    _mm_setcsr(original_control);
#endif
    xr_rbc_program_destroy(arithmetic);xr_rbc_program_destroy(relations);
}

static uint32_t float_family_callee(XrLirModule *module,bool relation) {
    uint32_t selected=0,count=0,mask=0;
    for(uint32_t n=0;n<xr_lir_function_count(module);++n) {
        XrLirFunction f;XrLirFunctionView fv;OK(xr_lir_function_at(module,n,&f));
        OK(xr_lir_function_view(module,f,&fv));
        for(uint32_t b=0;b<fv.block_count;++b) {
            XrLirBlock block;XrLirBlockView bv;OK(xr_lir_block_at(module,f,b,&block));
            OK(xr_lir_block_view(module,block,&bv));
            for(uint32_t i=0;i<bv.instruction_count;++i) {
                XrLirInstructionView v;OK(xr_lir_instruction_view(module,block,i,&v));
                unsigned bit=0;
                if(relation) {if(v.op==XR_LIR_FCMP)bit=1u<<v.predicate;}
                else switch(v.op) {
                    case XR_LIR_FADD:bit=1;break;case XR_LIR_FSUB:bit=2;break;
                    case XR_LIR_FMUL:bit=4;break;case XR_LIR_FDIV:bit=8;break;default:break;
                }
                if(!bit)continue;
                XrLirType result_type = relation ? XR_LIR_I64 : XR_LIR_F64;
                CHECK((!selected || selected==f.id) && fv.parameter_count==(relation?2u:3u) &&
                    fv.result==result_type);
                if(relation)CHECK(fv.parameter_types[0]==XR_LIR_F64 && fv.parameter_types[1]==XR_LIR_F64);
                else CHECK(fv.parameter_types[0]==XR_LIR_I64 && fv.parameter_types[1]==XR_LIR_F64 &&
                    fv.parameter_types[2]==XR_LIR_F64);
                selected=f.id;mask|=bit;++count;
            }
        }
    }
    CHECK(selected && count==6u && mask==(relation?126u:15u));
    return selected;
}

static void f64_family_c(const char *directory) {
    const char *sources[]={f64_arithmetic_source,f64_relations_source};uint32_t callees[2]={0};
    for(unsigned i=0;i<2;++i) {
        XrLirLowered local=lower(sources[i],true);
        CHECK(float_family_callee(local.module,i!=0)==local.entry.id);xr_lir_lowered_free(&local);
        XrLirLowered whole=lower(sources[i],false);callees[i]=float_family_callee(whole.module,i!=0);
        XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
        CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
        XrLirCRequest request={whole.module,whole.entry,resources,"source-f64-family",NULL};
        XrLirCOutput output={0};CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK);
        xr_lir_lowered_free(&whole);xr_compile_resources_release(resources);
        char path[1024];int size=snprintf(path,sizeof(path),"%s/%s.c",directory,i?"relations":"arithmetic");
        CHECK(size>0 && (size_t)size<sizeof(path));FILE *file=fopen(path,"wb");CHECK(file);
        CHECK(fwrite(output.bytes,1,output.length,file)==output.length && fclose(file)==0);
        xr_lir_c_output_free(&output);
    }
    printf("{\"arithmeticCallee\":%u,\"relationsCallee\":%u,\"arithmeticOps\":4,\"relationPredicates\":6,\"noFmaControl\":true}\n",callees[0],callees[1]);
}

static void f64_family_whole(void) {
    XrLirLowered whole=lower(f64_relations_source,false);XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(whole.module,whole.entry,&program,NULL)==XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&whole);uint64_t result=99;
    CHECK(execute(program,NULL,0,&result)==XR_RBC_OK && result==0);xr_rbc_program_destroy(program);
}

static void owned_string_result(const char *path) {
    XrLirLowered lowered = lower("fn produce()->string{return \"é\\0${73}\"}\nproduce()\n",true);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module,lowered.entry,&program,NULL)==XR_RBC_COMPILE_OK);
    XrCompileResources *resources = NULL;
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request = {lowered.module,lowered.entry,resources,"owned-string-result",NULL};
    XrLirCOutput output = {0};
    CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK && output.entry_result==XR_LIR_STRING);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(resources);
    for (unsigned run=0; run<2; ++run) {
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK);
        xr_rbc_execution_free(&execution);
        if (run) {xr_rbc_program_destroy(program);program=NULL;}
        uint64_t bits = 99;
        CHECK(!xr_rbc_outcome_bits(outcome,&bits) && bits==99);
        const XrtManagedHeader *borrowed = NULL;
        CHECK(xr_rbc_outcome_string(outcome,&borrowed));
        size_t length = 0;
        const char *bytes = source_string_bytes(borrowed,&length);
        CHECK(length==5 && !memcmp(bytes,"\xc3\xa9\0" "73",5));
        if (!run) {
            XrtManagedHeader *owned = NULL;
            CHECK(xr_rbc_outcome_take_string(outcome,&owned));
            CHECK(!xr_rbc_outcome_string(outcome,&borrowed));
            xr_rbc_outcome_free(&outcome);
            bytes=source_string_bytes(owned,&length);
            CHECK(length==5 && !memcmp(bytes,"\xc3\xa9\0" "73",5));
            source_string_owned_drop(&owned);CHECK(!owned);
        } else xr_rbc_outcome_free(&outcome);
    }
    if (path) {
        FILE *file=fopen(path,"wb");CHECK(file);
        CHECK(fwrite(output.bytes,1,output.length,file)==output.length && fclose(file)==0);
    }
    xr_lir_c_output_free(&output);
}

// This explicit LIR fixture qualifies both physical consumers, not a Source producer.
static void frame_cell_result(const char *path) {
    static const unsigned char bytes[]={'c','e','l','l',0,0xc3,0xa9};
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction root={0};XrLirFunctionSpec spec={.name="frame_result",.name_length=12,.result=XR_LIR_STRING};
    OK(xr_lir_declare_function(m,&spec,&root));OK(xr_lir_define_function(m,root));
    XrLirBlock blocks[3];for(unsigned i=0;i<3;++i)OK(xr_lir_add_block(m,root,NULL,0,&blocks[i]));
    OK(xr_lir_set_entry(m,root,blocks[0]));XrLirLiteral literal={0};
    OK(xr_lir_add_literal(m,bytes,sizeof(bytes),&literal));
    XrLirValue text,cell,condition;
    XrLirInstruction op={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
    OK(xr_lir_emit_value(m,blocks[0],&op,&text));
    op=(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_STRING_CELL,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,blocks[0],&op,&cell));
    op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,blocks[0],&op));
    op=(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I1,.bits=1};
    OK(xr_lir_emit_value(m,blocks[0],&op,&condition));
    op=(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
        .edges={{blocks[1],NULL,0},{blocks[2],NULL,0}},.edge_count=2};
    OK(xr_lir_set_terminator(m,blocks[0],&op));
    for(unsigned i=1;i<3;++i) {
        op=(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_STRING,.operands=&cell,.operand_count=1};
        OK(xr_lir_emit_value(m,blocks[i],&op,&text));
        op=(XrLirInstruction){.op=XR_LIR_STRING_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
        OK(xr_lir_emit_effect(m,blocks[i],&op));
        op=(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
        OK(xr_lir_set_terminator(m,blocks[i],&op));
    }
    OK(xr_lir_module_finish(m,NULL));XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(m,root,&program,NULL)==XR_RBC_COMPILE_OK);
    XrCompileResources *resources=NULL;XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request={m,root,resources,"frame-cell-result",NULL};XrLirCOutput output={0};
    CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK && output.entry_result==XR_LIR_STRING);
    xr_lir_module_destroy(m);
    for(unsigned run=0;run<2;++run) {
        XrRbcExecution *execution=NULL;CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
        XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
        CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK);xr_rbc_execution_free(&execution);
        if(run){xr_rbc_program_destroy(program);program=NULL;}
        XrtManagedHeader *owned=NULL;CHECK(xr_rbc_outcome_take_string(outcome,&owned));xr_rbc_outcome_free(&outcome);
        size_t length=0;const char *actual=source_string_bytes(owned,&length);
        CHECK(length==sizeof(bytes) && !memcmp(actual,bytes,sizeof(bytes)));source_string_owned_drop(&owned);
    }
    FILE *file=fopen(path,"wb");CHECK(file);
    CHECK(fwrite(output.bytes,1,output.length,file)==output.length && fclose(file)==0);
    xr_lir_c_output_free(&output);xr_compile_resources_release(resources);
}

// Two symbolic Cell parameters can denote the same actual frame storage.
static void frame_cell_alias(const char *path) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));XrLirFunction root,callee;
    XrLirType types[]={XR_LIR_STRING_CELL,XR_LIR_STRING_CELL,XR_LIR_I64};
    XrLirFunctionSpec spec={.name="alias_root",.name_length=10,.result=XR_LIR_I64};
    OK(xr_lir_declare_function(m,&spec,&root));OK(xr_lir_define_function(m,root));
    spec=(XrLirFunctionSpec){.name="explicit_hidden_alias",.name_length=21,.parameters=types,.parameter_count=3,.result=XR_LIR_I64};
    OK(xr_lir_declare_function(m,&spec,&callee));OK(xr_lir_define_function(m,callee));
    XrLirBlock entry,blocks[4];OK(xr_lir_add_block(m,root,NULL,0,&entry));OK(xr_lir_set_entry(m,root,entry));
    for(unsigned i=0;i<4;++i)OK(xr_lir_add_block(m,callee,i==1?&types[2]:NULL,i==1?1u:0u,&blocks[i]));
    OK(xr_lir_set_entry(m,callee,blocks[0]));XrLirLiteral seed={0},replacement={0};
    OK(xr_lir_add_literal(m,"old",3,&seed));OK(xr_lir_add_literal(m,"alias",5,&replacement));
    XrLirValue text,cell,n,result;
    XrLirInstruction op={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=seed.id};
    OK(xr_lir_emit_value(m,entry,&op,&text));op=(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_STRING_CELL,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,entry,&op,&cell));op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,entry,&op));op=(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=3};
    OK(xr_lir_emit_value(m,entry,&op,&n));XrLirValue arguments[]={cell,cell,n};
    op=(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_I64,.callee=callee,.operands=arguments,.operand_count=3};
    OK(xr_lir_emit_value(m,entry,&op,&result));op=(XrLirInstruction){.op=XR_LIR_STRING_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
    OK(xr_lir_emit_effect(m,entry,&op));op=(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1};
    OK(xr_lir_set_terminator(m,entry,&op));XrLirValue parameters[3],zero,one,iteration,condition,next,length;
    for(unsigned i=0;i<3;++i)OK(xr_lir_function_parameter(m,callee,i,&parameters[i]));
    op=(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64};OK(xr_lir_emit_value(m,blocks[0],&op,&zero));
    op.bits=1;OK(xr_lir_emit_value(m,blocks[0],&op,&one));
    op=(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edges={{blocks[1],&zero,1}},.edge_count=1};
    OK(xr_lir_set_terminator(m,blocks[0],&op));OK(xr_lir_block_parameter(m,blocks[1],0,&iteration));
    XrLirValue operands[]={iteration,parameters[2]};
    op=(XrLirInstruction){.op=XR_LIR_ICMP,.type=XR_LIR_I1,.predicate=XR_LIR_LT,.operands=operands,.operand_count=2};
    OK(xr_lir_emit_value(m,blocks[1],&op,&condition));
    op=(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
        .edges={{blocks[2],NULL,0},{blocks[3],NULL,0}},.edge_count=2};OK(xr_lir_set_terminator(m,blocks[1],&op));
    op=(XrLirInstruction){.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=replacement.id};
    OK(xr_lir_emit_value(m,blocks[2],&op,&text));operands[0]=parameters[1];operands[1]=text;
    op=(XrLirInstruction){.op=XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,.operands=operands,.operand_count=2};
    OK(xr_lir_emit_effect(m,blocks[2],&op));op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,blocks[2],&op));operands[0]=iteration;operands[1]=one;
    op=(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=operands,.operand_count=2};
    OK(xr_lir_emit_value(m,blocks[2],&op,&next));
    op=(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edges={{blocks[1],&next,1}},.edge_count=1};
    OK(xr_lir_set_terminator(m,blocks[2],&op));
    op=(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_STRING,.operands=&parameters[0],.operand_count=1};
    OK(xr_lir_emit_value(m,blocks[3],&op,&text));op=(XrLirInstruction){.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,blocks[3],&op,&length));op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,blocks[3],&op));op=(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&length,.operand_count=1};
    OK(xr_lir_set_terminator(m,blocks[3],&op));OK(xr_lir_module_finish(m,NULL));
    XrRbcProgram *program=NULL;CHECK(xr_rbc_compile(m,root,&program,NULL)==XR_RBC_COMPILE_OK);
    XrCompileResources *resources=NULL;XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request={m,root,resources,"frame-alias",NULL};XrLirCOutput output={0};
    CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK);xr_lir_module_destroy(m);
    for(unsigned i=0;i<2;++i){uint64_t bits=99;CHECK(execute(program,NULL,0,&bits)==XR_RBC_OK&&bits==5);}
    xr_rbc_program_destroy(program);FILE *file=fopen(path,"wb");CHECK(file);
    CHECK(fwrite(output.bytes,1,output.length,file)==output.length&&fclose(file)==0);
    xr_lir_c_output_free(&output);xr_compile_resources_release(resources);
}

static void constant_string_branch(const char *directory) {
    XrLirModule *modules[2]={NULL,NULL}; OK(xr_lir_module_create(NULL,&modules[0]));
    XrLirModule *m=modules[0];XrLirFunction f={0};
    XrLirFunctionSpec spec={.name="constant_string",.name_length=15,.result=XR_LIR_STRING};
    OK(xr_lir_declare_function(m,&spec,&f));OK(xr_lir_define_function(m,f));
    XrLirBlock blocks[4];XrLirType type=XR_LIR_STRING;
    for(unsigned i=0;i<4;++i)OK(xr_lir_add_block(m,f,i==3?&type:NULL,i==3?1u:0u,&blocks[i]));
    OK(xr_lir_set_entry(m,f,blocks[0]));
    XrLirValue condition;XrLirInstruction truth={.op=XR_LIR_CONST,.type=XR_LIR_I1,.bits=1};
    OK(xr_lir_emit_value(m,blocks[0],&truth,&condition));
    XrLirInstruction branch={.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
        .edges={{blocks[1],NULL,0},{blocks[2],NULL,0}},.edge_count=2};
    OK(xr_lir_set_terminator(m,blocks[0],&branch));
    for(unsigned i=1;i<=2;++i) {
        XrLirLiteral literal={0};const char *bytes=i==1?"kept":"dead";OK(xr_lir_add_literal(m,bytes,4,&literal));
        XrLirValue value;XrLirInstruction string={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
        OK(xr_lir_emit_value(m,blocks[i],&string,&value));
        XrLirInstruction edge={.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edges={{blocks[3],&value,1}},.edge_count=1};
        OK(xr_lir_set_terminator(m,blocks[i],&edge));
    }
    XrLirValue result;OK(xr_lir_block_parameter(m,blocks[3],0,&result));
    XrLirInstruction ret={.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1};
    OK(xr_lir_set_terminator(m,blocks[3],&ret));OK(xr_lir_module_finish(m,NULL));
    OK(xr_lir_sccp(m,&modules[1]));
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    for(unsigned i=0;i<2;++i) {
        XrLirFunction root;XrLirFunctionView view;OK(xr_lir_function_at(modules[i],0,&root));
        OK(xr_lir_function_view(modules[i],root,&view));CHECK(view.block_count==(i?3u:4u));
        OK(xr_lir_verify(modules[i],NULL));
        XrLirCRequest request={modules[i],root,resources,"constant-string",NULL};XrLirCOutput output={0};
        CHECK(xr_lir_emit_c(&request,&output,NULL)==XR_LIR_C_OK&&output.entry_result==XR_LIR_STRING);
        XrRbcProgram *program=NULL;CHECK(xr_rbc_compile(modules[i],root,&program,NULL)==XR_RBC_COMPILE_OK);
        xr_lir_module_destroy(modules[i]);modules[i]=NULL;
        XrRbcExecution *execution=NULL;CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
        XrRbcOutcome *outcome=xr_rbc_execution_run(execution);CHECK(outcome&&xr_rbc_outcome_status(outcome)==XR_RBC_OK);
        xr_rbc_execution_free(&execution);xr_rbc_program_destroy(program);
        const XrtManagedHeader *text=NULL;CHECK(xr_rbc_outcome_string(outcome,&text));
        size_t length=0;const char *bytes=source_string_bytes(text,&length);CHECK(length==4&&!memcmp(bytes,"kept",4));
        xr_rbc_outcome_free(&outcome);
        if(directory) {
            char path[1024];int size=snprintf(path,sizeof(path),"%s/%s.c",directory,i?"sccp":"raw");
            CHECK(size>0&&(size_t)size<sizeof(path));FILE *file=fopen(path,"wb");CHECK(file);
            CHECK(fwrite(output.bytes,1,output.length,file)==output.length&&fclose(file)==0);
        }
        xr_lir_c_output_free(&output);
    }
    xr_compile_resources_release(resources);
}

#include "f64_text_source_cases.h"
#include "fixed_record_source_cases.h"
#include "fixed_window_source_cases.h"
#include "isolated_scalar_task_cases.h"
int main(int argc, char **argv) {
    if (vm_death_child(argc, argv)) {
        VM_REPLAY(fixed_record_items());
        VM_REPLAY(fixed_window_rows());
        VM_REPLAY(numbered_values());
        VM_REPLAY(held_drop_description());
        if (!strcmp(vm_death_name, "scalar_lease_rollback")) { scalar_execution_lifetime(); return 2; }
        VM_REPLAY(json_taken_lifetime(vm_death_argument));
        return 2;
    }
    if (argc == 5 && !strcmp(argv[1], "--native-json-result")) {
        emit_native_json_results(argv[2], argv[3], argv[4]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--json-taken")) {
        json_taken_lifetime(argv[2]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--json-owned-capture")) {
        json_owned_capture_lifetime(argv[2]);
        return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--scalar-task-lifetime")) { scalar_execution_lifetime(); return 0; }
    if(argc==2&&!strcmp(argv[1],"--f64-vectors-rbc")) {
        f64_transport();f64_negation();f64_family();
        puts("Source F64 transport, negate, 3216 arithmetic and 676 relation witnesses passed");
        return 0;
    }
    if(argc==3&&!strcmp(argv[1],"--f64-text-c")){source_f64_text_c(argv[2]);return 0;}
    if(argc==3&&!strcmp(argv[1],"--frame-cell-result")){frame_cell_result(argv[2]);return 0;}
    if(argc==3&&!strcmp(argv[1],"--frame-cell-alias")){frame_cell_alias(argv[2]);return 0;}
    if(argc==3&&!strcmp(argv[1],"--f64-family-c")){f64_family_c(argv[2]);return 0;}
    if(argc==2&&!strcmp(argv[1],"--f64-family-rbc")){f64_family_whole();return 0;}
    if(argc==3&&!strcmp(argv[1],"--i64-equality-c")){i64_equality_c(argv[2]);return 0;}
    if(argc==3&&!strcmp(argv[1],"--fneg-c")){f64_negation_c(argv[2]);return 0;}
    if(argc==3&&!strcmp(argv[1],"--constant-branch")){constant_string_branch(argv[2]);return 0;}
    CHECK(argc==1 || argc==2);
    worker_first_class_plan_billing();
    struct_formal_over_waits();
    if(argc==1)constant_string_branch(NULL);
    owned_string_result(argc==2 ? argv[1] : NULL);
    if (argc==2) return 0;
    i64_identity_cast();
    i64_equality();
    metadata_lifetime();
    local_map_edit();
    held_drop_description();
    local_owner_array_words();
    local_string_words();
    owners_held_over_loops();
    owner_calls();
    owner_call_kinds();
    owner_transfers();
    held_view_register_pressure();
    held_view_parallel_copy();
    landing_formals();
    value_places();
    literal_table_reads();
    dispatch_replicas();
    held_assertions();
    owner_call_reuse();
    numbered_values();
    kept_map_reads();
    local_array_updates();
    fixed_record_items();
    fixed_record_bindings();
    fixed_window_rows();
    fixed_window_state();
    fixed_window_integers();
    inline_array_push_generic();
    numerical_oracles();
    actual_entry_and_refusal();
    f64_transport();
    f64_negation();
    f64_family();
    puts("Source-backed bytecode integration passed");
    return 0;
}
