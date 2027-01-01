/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_bytecode_alloc.c - Relocating compilation and representative OOMs.
 */
#include "../unit/fault_points.h"
#include "vm_alloc_report.h"
#include "../lir/lir_test_programs.h"
#include "../lir/lir_text_call_fixture.h"
#include "base/xmalloc.h"
#include "vm/register/xrbc_lir.h"
#include "vm/register/xrbc_value_code.h"
#include "xray_native_values.h"
#include "xray_native_window.h"
#include "lir/xlir_internal.h"
#include "rbc_support.h"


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

static size_t attempts, fail_at = SIZE_MAX, live_allocations, requested_bytes;
static bool in_compile_admission;
static unsigned admission_attempts,admission_failure;
static unsigned compile_admission_calls, admission_source_map_passes;
static size_t fail_allocation_size;
static enum {LITERAL_NO_FAULT,LITERAL_MAP_FAULT,LITERAL_PAYLOAD_FAULT,LITERAL_TABLE_FAULT,LITERAL_TABLE_INITIAL_FAULT} literal_fault;
static size_t literal_payload_count, literal_payload_failure, literal_table_requests;
enum { LIVE_BUFFERS = 128 };
static struct { void *pointer; size_t size; } buffers[LIVE_BUFFERS];

static void *allocate(size_t size) {
    if(in_compile_admission && ++admission_attempts==admission_failure) return NULL;
    if (++attempts == fail_at) return NULL;
    requested_bytes += size;
    if (fail_allocation_size && size == fail_allocation_size) {
        fail_allocation_size = 0;
        return NULL;
    }
    if (literal_fault == LITERAL_PAYLOAD_FAULT && size == 29 &&
        ++literal_payload_count == literal_payload_failure) {literal_fault=LITERAL_NO_FAULT;return NULL;}
    void *pointer=xr_malloc(size);if(pointer)++live_allocations;return pointer;
}

static void *allocate_zero(size_t count, size_t size) {
    if(in_compile_admission && ++admission_attempts==admission_failure) return NULL;
    if (++attempts == fail_at) return NULL;
    requested_bytes += count * size;
    if (literal_fault == LITERAL_MAP_FAULT && count == 20 && size == sizeof(uint32_t)) {
        literal_fault=LITERAL_NO_FAULT;return NULL;
    }
    void *pointer=xr_calloc(count,size);if(pointer)++live_allocations;return pointer;
}

static void release(void *pointer) {
    if(pointer){CHECK(live_allocations);--live_allocations;}
    for (size_t i = 0; i < LIVE_BUFFERS; ++i)
        if (buffers[i].pointer == pointer) {
            buffers[i].pointer = NULL;
            buffers[i].size = 0;
        }
    xr_free(pointer);
}

static void *relocate(void *old, size_t size) {
    if (++attempts == fail_at) return NULL;
    requested_bytes += size;
    // The first equal-sized initial buffer is the branch-patch table; the
    // second is the real literal table; production decides the error status.
    if(literal_fault == LITERAL_TABLE_INITIAL_FAULT && !old &&
        size == 16*sizeof(XrRbcLiteral) && ++literal_table_requests == 2) {
        literal_fault=LITERAL_NO_FAULT;return NULL;
    }
    if(literal_fault == LITERAL_TABLE_FAULT && old && size == 32*sizeof(XrRbcLiteral)) {
        literal_fault=LITERAL_NO_FAULT;return NULL;
    }
    size_t i = 0;
    while (i < LIVE_BUFFERS && buffers[i].pointer != old) ++i;
    CHECK(i < LIVE_BUFFERS);
    void *fresh = xr_malloc(size);
    CHECK(fresh);
    if(!old)++live_allocations;
    if (old) {
        memcpy(fresh, old, buffers[i].size < size ? buffers[i].size : size);
        xr_free(old);
    }
    buffers[i].pointer = fresh;
    buffers[i].size = size;
    return fresh;
}

#undef xr_malloc
#undef xr_calloc
#undef xr_realloc
#undef xr_free
#define xr_malloc(size) allocate(size)
#define xr_calloc(count, size) allocate_zero(count, size)
#define xr_realloc(old, size) relocate(old, size)
#define xr_free(pointer) release(pointer)
static bool fail_location_allocation;
static void *allocate_location(size_t size) {
    if (fail_location_allocation) {
        fail_location_allocation = false;
        return NULL;
    }
    return allocate(size);
}
#undef xr_malloc
#define xr_malloc(size) allocate_location(size)
#include "runtime/native/xnative_locations.c"
#undef xr_malloc
#define xr_malloc(size) allocate(size)
/* Each successful full admission queries the location inventory once. Observe
 * that real receiver without adding a production admission counter or flag. */
static size_t observed_location_count(const XrtLocationOwner *owner) {
    ++admission_source_map_passes;
    return xrt_locations_count(owner);
}
#define xrt_locations_count observed_location_count
/* Observe authentic cold Slice boundaries inside this existing fault harness. */
static XrRbcExecution *slice_running_execution;
static XrtManagedStatus slice_observe_inline(const XrtInlineValueHome *,const XrtInlineValueSpec *,const void *);
static bool slice_observe_retain(XrtManagedHeader *);
static XR_NORET void slice_observe_failure(XrtExec *,XrtManagedStatus,uint32_t);
#define xrt_inline_value_replace slice_observe_inline
#define xrt_managed_retain slice_observe_retain
#define xrt_fatal_managed slice_observe_failure
/* Typed activations come from billed metadata, not the hooked xr_malloc. */
static size_t metadata_allocations;
static XrtManagedStatus counted_metadata_allocate(XrtBillingOwner *billing,size_t bytes,void **empty) {
    ++metadata_allocations;
    requested_bytes += bytes;
    return xrt_managed_metadata_allocate(billing,bytes,empty);
}
#define xrt_managed_metadata_allocate counted_metadata_allocate
#include "vm/register/xrbc.c"
#undef xrt_managed_metadata_allocate
#undef xrt_fatal_managed
#undef xrt_managed_retain
#undef xrt_inline_value_replace
#undef xrt_locations_count
// Scope fault injection to the actual common admission called before publish.
static XrRbcStatus compile_admission(const XrRbcModule *module,const XrtLocationOwner *locations) {
    ++compile_admission_calls;
    in_compile_admission=true;admission_attempts=0;
    XrRbcStatus status=xr_rbc_module_admit(module,locations);
    in_compile_admission=false;return status;
}
#define xr_rbc_module_admit compile_admission
#include "vm/register/xrbc_lir.c"
#undef xr_rbc_module_admit
#include "../lir/lir_array_c_fixture.h"
#include "../lir/lir_inline_array_return_fixture.h"
#include "../lir/lir_array_ref_fixture.h"
#include "../lir/lir_fixed_bytecode_fixture.h"
#include "lir_array_copy_cases.h"
#include "lir_edge_spill_cases.h"
#include "../lir/lir_view_fixture.h"
#include "../lir/lir_callable_fixture.h"
#include "../lir/lir_callable_factory_fixture.h"
#include "../lir/lir_callable_composition_fixture.h"
#include "../lir/lir_tuple_fixture.h"
#include "../lir/lir_record_fixture.h"
#include "lir_bytecode_owned_prepare_cases.h"

static void callable_allocation_failures(XrLirModule *module, XrLirFunction root,
    uint64_t expected, const char *name) {
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t compile_calls = attempts;
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(compile_calls && !live_allocations);
    for (size_t point = 1; point <= compile_calls; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        if (program || diagnostic.status != XR_RBC_COMPILE_OUT_OF_MEMORY || attempts < point || live_allocations)
            fprintf(stderr, "%s compile fault %zu/%zu: program=%d status=%d attempts=%zu live=%zu\n",
                name, point, compile_calls, program != NULL, (int)diagnostic.status, attempts, live_allocations);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY &&
            attempts >= point && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    size_t baseline = live_allocations;
    XrRbcExecution *execution = NULL;
    attempts = 0;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    size_t prepare_calls = attempts;
    attempts = 0;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    size_t run_calls = attempts;
    uint64_t bits = 0;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome, &bits) && bits == expected);
    xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome);
    CHECK(prepare_calls && live_allocations == baseline);
    for (size_t point = 1; point <= prepare_calls; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OUT_OF_MEMORY && !execution);
        CHECK(attempts >= point && live_allocations == baseline);
    }
    fail_at = SIZE_MAX;
    for (size_t point = 1; point <= run_calls; ++point) {
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        attempts = 0; fail_at = point;
        outcome = xr_rbc_execution_run(execution);
        CHECK(outcome);
        XrRbcStatus status = xr_rbc_outcome_status(outcome);
        if (status == XR_RBC_VALUE_FAILURE) {
            XrXirValueStatus failure; uint32_t source; const XrtLocationOwner *locations;
            CHECK(xr_rbc_outcome_value_failure(outcome, &failure, &source, &locations) && failure == XR_XIR_VALUE_OOM);
        } else CHECK(status == XR_RBC_OUT_OF_MEMORY);
        fail_at = SIZE_MAX;
        xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome);
        CHECK(attempts >= point && live_allocations == baseline);
    }
    // The prepared execution must own its code even after both creators retire.
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    outcome = xr_rbc_execution_run(execution);
    xr_rbc_execution_free(&execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome, &bits) && bits == expected);
    xr_rbc_outcome_free(&outcome);
    CHECK(!live_allocations);
    printf("Callable %s compile/prepare/run OOM sites %zu/%zu/%zu and retired creators PASS\n",
        name, compile_calls, prepare_calls, run_calls);
    attempts = 0;
}

static void callable_factory_failures(void) {
    XrLirModule *module=NULL; XrLirFunction root={0};
    callable_factory_fixture(&module,&root);
    callable_allocation_failures(module, root, 137, "factory");
}

static void callable_compiler_failures(void) {
    const char *names[] = {"zero capture", "Frame scalar capture", "Frame mutable capture",
        "Owned scalar capture", "Owned Cell capture"};
    for (unsigned capture = 0; capture < 5; ++capture) {
        XrLirModule *module = NULL;
        XrLirFunction root = {0};
        callable_fixture_capture(&module, &root, capture);
        callable_allocation_failures(module, root, 42, names[capture]);
    }
}

static void callable_mutable_frame_storage(void) {
    XrLirModule *module = NULL;
    XrLirFunction root = {0};
    callable_fixture_capture(&module, &root, 2);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(module, root, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    const XrRbcModule *view = xr_rbc_program_view(program);
    const XrLirValueHomes *homes=rbc_module_value_homes(view,0);
    CHECK(!homes || !homes->owned_frame_needed);
    const XrtValueImage *image=xr_rbc_module_value_image(view);
    CHECK(image && image->types);
    for (uint32_t n=0;n<image->type_count;++n) CHECK(image->types[n].kind!=XRT_VALUE_ENVIRONMENT);
    size_t compiled = live_allocations;
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    size_t slots = 0, cells = 0, spills = 0, environments = 0;
    for (size_t f = 0; f < view->function_count; ++f) {
        const XrRbcFunction *function = &view->functions[f];
        const XrLirValueHomes *function_homes=rbc_module_value_homes(view,(uint32_t)f);
        CHECK(!function_homes || (!function_homes->owned_frame_needed && !function_homes->frame.slot_count));
        size_t environment, bytes;
        CHECK(xr_rbc_activation_size(function, &environment, &bytes));
        slots += function->register_count;
        cells += function->cell_count;
        spills += function->spill_count + bytes / 8u + (bytes % 8u != 0);
        environments += function->environment_count;
    }
    CHECK(cells == 1 && environments == 1);
    /* Prepare has already allocated the sole outcome. Reserve the complete
     * three-frame path before entering the real execution boundary, then fail
     * any extra VM-bank request made while constructing or calling the cache. */
    CHECK(xr_rbc_reserve(&execution->stack, slots, view->function_count, cells, spills));
    size_t before = attempts;
    fail_at = before + 1;
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
    uint64_t result=0;
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome,&result) && result==42);
    CHECK(attempts == before);
    CHECK(!execution->stack.depth && !execution->stack.cell_count);
    CHECK(!execution->stack.values);
    fail_at = SIZE_MAX;
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    CHECK(live_allocations == compiled);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    puts("mutable Frame capture uses one indexed 8-byte place and no construction allocation");
}

static void slice_compiler_failures(void) {
    XrLirModule *module=NULL;OK(view_fixture_create(&module));
    callable_allocation_failures(module,(XrLirFunction){module,1},42,"readonly Slice");
}

static void array_compiler_failures(const char *name,uint64_t expected) {
    XrLirModule *m=NULL;XrLirFunction root={0};
    array_c_fixture(name,&m,&root);
    XrRbcProgram *program=NULL;XrRbcCompileDiagnostic diagnostic={0};
    attempts=0;fail_at=SIZE_MAX;
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    size_t total=attempts;
    CHECK(total>10);xr_rbc_program_destroy(program);program=NULL;CHECK(!live_allocations);
    for(size_t point=1;point<=total;++point) {
        attempts=0;fail_at=point;
        CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status==XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at=SIZE_MAX;
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(m);
    uint64_t result=0;CHECK(execute(program,NULL,0,&result)==XR_RBC_OK && result==expected);
    xr_rbc_program_destroy(program);CHECK(!live_allocations);
    printf("Array %s compiler failure points: %zu\n",name,total);
}

static void array_reference_compiler_failures(void) {
    const XrLirType elements[] = {XR_LIR_I64, XR_LIR_STRING, XR_LIR_U8, XR_LIR_U64};
    for (uint32_t family = 0; family < 4; ++family) {
        XrLirModule *m = NULL;
        OK(array_ref_fixture(elements[family], &m));
        XrRbcProgram *program = NULL;
        XrRbcCompileDiagnostic diagnostic = {0};
        attempts = 0; fail_at = SIZE_MAX;
        CHECK(xr_rbc_compile(m, (XrLirFunction){m, 1}, &program, &diagnostic) == XR_RBC_COMPILE_OK);
        size_t total = attempts;
        xr_rbc_program_destroy(program); program = NULL;
        CHECK(total > 10 && !live_allocations);
        for (size_t point = 1; point <= total; ++point) {
            attempts = 0; fail_at = point;
            CHECK(xr_rbc_compile(m, (XrLirFunction){m, 1}, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
            CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
        }
        fail_at = SIZE_MAX;
        CHECK(xr_rbc_compile(m, (XrLirFunction){m, 1}, &program, &diagnostic) == XR_RBC_COMPILE_OK);
        xr_lir_module_destroy(m);
        uint64_t result = 99;
        CHECK(execute(program, NULL, 0, &result) == XR_RBC_OK && result == 0);
        xr_rbc_program_destroy(program);
        CHECK(!live_allocations);
        printf("Array Ref family %u compiler failure points: %zu\n", family, total);
    }
}

static void source_map_failures(void) {
    for (unsigned grown = 0; grown < 2; ++grown) {
        XrRbcCompileDiagnostic diagnostic = {0};
        RbcLirCompiler compiler = {.diagnostic = &diagnostic};
        size_t words = 0;
        if (grown) {
            compiler.current_source_id = 1;
            CHECK(rbc_lir_emit(&compiler, XR_RBC_LOADI, 0, 0, 0, 0));
            words = compiler.code_capacity;
        }
        for (size_t i = compiler.code_count; i < words; ++i) {
            compiler.current_source_id = (uint32_t)i + 1;
            CHECK(rbc_lir_emit(&compiler, XR_RBC_LOADI, 0, 0, 0, (int64_t)i));
        }
        // Code growth succeeds and relocates; the following map allocation fails.
        attempts = 0;
        fail_at = 2;
        CHECK(!rbc_lir_emit(&compiler, XR_RBC_LOADI, 0, 0, 0, 99));
        CHECK(compiler.status == XR_RBC_COMPILE_OUT_OF_MEMORY && compiler.code_count == words);
        CHECK(compiler.code && compiler.code_capacity > words && compiler.source_id_capacity == words);
        for (size_t i = 0; i < words; ++i)
            CHECK(compiler.source_ids[i] == i + 1);
        xr_free(compiler.code);
        xr_free(compiler.source_ids);
        fail_at = SIZE_MAX;
        attempts = 0;
    }
    XrRbcCompileDiagnostic diagnostic = {0};
    RbcLirCompiler compiler = {.diagnostic = &diagnostic};
    for (uint32_t i = 0; i < 40; ++i) {
        compiler.current_source_id = i + 1;
        CHECK(rbc_lir_emit(&compiler, XR_RBC_LOADI, 0, 0, 0, i));
    }
    CHECK(compiler.code_count == 40);
    for (size_t i = 0; i < 40; ++i) CHECK(compiler.source_ids[i] == i + 1);
    xr_free(compiler.code);
    xr_free(compiler.source_ids);
    attempts = 0;
}

static void compiled_source_maps(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = XR_LIR_I64;
    XrLirFunction root = test_function(m, "root", NULL, 0, type);
    XrLirFunction helper = test_function(m, "helper", &type, 1, type);
    XrLirBlock entry = test_block(m, root, NULL, 0), body = test_block(m, helper, NULL, 0);
    OK(xr_lir_set_entry(m, root, entry));
    OK(xr_lir_set_entry(m, helper, body));
    XrLirInstruction instruction = {.op = XR_LIR_CONST, .type = type, .bits = 42,
        .source = {"mapped.xr", 9, 2, 3, 2, 5}};
    XrLirValue value, argument;
    OK(xr_lir_emit_value(m, entry, &instruction, &value));
    test_return(m, entry, test_call(m, entry, helper, value));
    OK(xr_lir_function_parameter(m, helper, 0, &argument));
    test_return(m, body, argument);
    OK(xr_lir_module_finish(m, NULL));
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(m, root, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(m);
    CHECK(program->module.function_count == 2 && xrt_locations_count(program->locations) == 1);
    bool located = false;
    for (size_t f = 0; f < 2; ++f) {
        const XrRbcFunction *function = &program->module.functions[f];
        CHECK(function->source_ids && function->source_id_count == function->code_count);
        if (!f) {
            CHECK(xr_rbc_word_op(function->code[0]) == XR_RBC_LOADI);
            CHECK(function->source_ids[0] == 1);
        }
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            CHECK(function->source_ids[pc] <= 1);
            if (f) CHECK(function->source_ids[pc] == 0);
            located |= function->source_ids[pc] != 0;
        }
    }
    uint64_t bits = 0;
    CHECK(located && execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    xr_rbc_program_destroy(program);
}

static void register_workspace_failure(void) {
    XrLirModule *m = test_fib();
    XrLirFunction root;
    XrLirFunctionView view;
    OK(xr_lir_function_at(m, 0, &root));
    OK(xr_lir_function_view(m, root, &view));
    XrRbcCompileDiagnostic diagnostic = {0};
    RbcLirCompiler compiler = {.input = m, .function = root, .view = view,
        .diagnostic = &diagnostic, .status = XR_RBC_COMPILE_OK};
    // Fail the workspace request directly, without a compile allocation quota.
    fail_at = attempts + 1;
    CHECK(!rbc_lir_assign_slots(&compiler));
    CHECK(compiler.status == XR_RBC_COMPILE_OUT_OF_MEMORY);
    CHECK(diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY);
    fail_at = SIZE_MAX;
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    uint64_t input = 12, result = 0;
    CHECK(execute(program, &input, 1, &result) == XR_RBC_OK && result == 144);
    xr_rbc_program_destroy(program);
    xr_lir_module_destroy(m);
}


static XrLirModule *cell_compiler_module(XrLirFunction *root) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = XR_LIR_I64;
    *root = test_function(m, "cell_square", &type, 1, type);
    XrLirBlock body = test_block(m, *root, NULL, 0);
    OK(xr_lir_set_entry(m, *root, body));
    XrLirValue input, cell, value;
    OK(xr_lir_function_parameter(m, *root, 0, &input));
    XrLirInstruction instruction = {.op = XR_LIR_CELL_NEW, .type = XR_LIR_I64_CELL,
        .operands = &input, .operand_count = 1};
    OK(xr_lir_emit_value(m, body, &instruction, &cell));
    instruction = (XrLirInstruction) {.op = XR_LIR_CELL_READ, .type = XR_LIR_I64,
        .operands = &cell, .operand_count = 1};
    OK(xr_lir_emit_value(m, body, &instruction, &value));
    test_return(m, body, test_binary(m, body, XR_LIR_MUL, value, value, XR_LIR_PREDICATE_NONE));
    OK(xr_lir_module_finish(m, NULL));
    return m;
}


static void literal_allocation_failures(void) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirType flag=XR_LIR_I1;
    XrLirFunction root=test_function(m,"literal_allocations",&flag,1,XR_LIR_UNIT);
    XrLirBlock entry=test_block(m,root,NULL,0),output=test_block(m,root,NULL,0),done=test_block(m,root,NULL,0);
    OK(xr_lir_set_entry(m,root,entry));
    XrLirValue argument;OK(xr_lir_function_parameter(m,root,0,&argument));
    XrLirInstruction conditional={.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&argument,.operand_count=1,
        .edges={{output,NULL,0},{done,NULL,0}},.edge_count=2};
    OK(xr_lir_set_terminator(m,entry,&conditional));
    for(unsigned n=0;n<20;++n) {
        char bytes[29];memset(bytes,(int)('A'+n),sizeof(bytes));bytes[1]=0;
        XrLirLiteral literal={0};OK(xr_lir_add_literal(m,bytes,sizeof(bytes),&literal));
        memset(bytes,'!',sizeof(bytes));
        XrLirValue text={0};
        XrLirInstruction make={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
        OK(xr_lir_emit_value(m,output,&make,&text));
        XrLirInstruction print={.op=XR_LIR_PRINT,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
        OK(xr_lir_emit_effect(m,output,&print));
        XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
        OK(xr_lir_emit_effect(m,output,&drop));
    }
    test_branch(m,output,done,NULL,0);test_return(m,done,(XrLirValue){0});
    OK(xr_lir_module_finish(m,NULL));
    for(unsigned stage=0;stage<6;++stage) {
        CHECK(!live_allocations);attempts=0;fail_at=SIZE_MAX;
        literal_payload_count=0;literal_table_requests=0;literal_payload_failure=stage==4?17:1;
        literal_fault=stage==1?LITERAL_MAP_FAULT:stage==2?LITERAL_TABLE_INITIAL_FAULT:
            stage==3||stage==4?LITERAL_PAYLOAD_FAULT:stage==5?LITERAL_TABLE_FAULT:LITERAL_NO_FAULT;
        XrRbcProgram *program=NULL;
        XrRbcCompileDiagnostic diagnostic;
        XrRbcCompileStatus status=xr_rbc_compile(m,root,&program,&diagnostic);
        if(stage) {
            CHECK(status==XR_RBC_COMPILE_OUT_OF_MEMORY&&!program&&literal_fault==LITERAL_NO_FAULT);
            CHECK(!live_allocations);
            CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
        } else CHECK(status==XR_RBC_COMPILE_OK);
        CHECK(program->module.literal_count==20);
        for(unsigned n=0;n<20;++n) {
            CHECK(program->module.literals[n].length==29&&program->module.literals[n].bytes[1]==0);
            CHECK(program->module.literals[n].bytes[0]==(char)('A'+n));
        }
        uint64_t flag_value=0,bits=99;
        CHECK(execute(program,&flag_value,1,&bits)==XR_RBC_OK&&!bits);
        xr_rbc_program_destroy(program);CHECK(!live_allocations);
    }
    xr_lir_module_destroy(m);
}

static void compiled_spills(void) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction root=test_function(m,"spilled_virtual_values",NULL,0,XR_LIR_I64);
    XrLirBlock body=test_block(m,root,NULL,0);OK(xr_lir_set_entry(m,root,body));
    XrLirValue value={0};for(uint32_t n=0;n<260;++n)value=test_constant(m,body,XR_LIR_I64,n);
    test_return(m,body,value);OK(xr_lir_module_finish(m,NULL));
    XrLirFunctionView input;OK(xr_lir_function_view(m,root,&input));
    XrRbcProgram *program=NULL;XrRbcCompileDiagnostic diagnostic;
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    CHECK(xr_rbc_program_view(program)->functions[0].spill_count);
    uint64_t bits=0;CHECK(execute(program,NULL,0,&bits)==XR_RBC_OK&&bits==259);
    xr_rbc_program_destroy(program);program=NULL;CHECK(!live_allocations);
    // The index, immutable IN rows and separate spill rows all fail before
    // publication. Recovery repeats the real admission, without an Execution.
    CHECK(admission_attempts==3);
    for(unsigned point=1;point<=3;++point) {
        admission_failure=point;
        CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status==XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
        CHECK(admission_attempts==point);admission_failure=0;
        CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
        CHECK(execute(program,NULL,0,&bits)==XR_RBC_OK && bits==259);
        xr_rbc_program_destroy(program);program=NULL;CHECK(!live_allocations);
    }
    fail_allocation_size=((size_t)input.value_count+1)*sizeof(uint32_t);
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OUT_OF_MEMORY);
    CHECK(!program&&!fail_allocation_size&&!live_allocations);
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    CHECK(execute(program,NULL,0,&bits)==XR_RBC_OK&&bits==259);
    xr_rbc_program_destroy(program);xr_lir_module_destroy(m);CHECK(!live_allocations);
}
static void frame_cfg_compiler_failures(void) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction root=test_function(m,"frame_allocation",NULL,0,XR_LIR_I64);
    XrLirType string_type=XR_LIR_STRING;
    XrLirBlock entry=test_block(m,root,NULL,0),done=test_block(m,root,&string_type,1);
    OK(xr_lir_set_entry(m,root,entry));XrLirLiteral literal={0};
    OK(xr_lir_add_literal(m,"frame\0x",7,&literal));XrLirValue text,retained,incoming,length;
    XrLirInstruction op={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
    OK(xr_lir_emit_value(m,entry,&op,&text));
    op=(XrLirInstruction){.op=XR_LIR_STRING_RETAIN,.type=XR_LIR_STRING,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,entry,&op,&retained));
    op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,entry,&op));test_branch(m,entry,done,&retained,1);
    OK(xr_lir_block_parameter(m,done,0,&incoming));
    op=(XrLirInstruction){.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&incoming,.operand_count=1};
    OK(xr_lir_emit_value(m,done,&op,&length));
    op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&incoming,.operand_count=1};
    OK(xr_lir_emit_effect(m,done,&op));test_return(m,done,length);OK(xr_lir_module_finish(m,NULL));
    XrRbcProgram *program=NULL;XrRbcCompileDiagnostic diagnostic={0};attempts=0;
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    size_t total=attempts;CHECK(total);xr_rbc_program_destroy(program);program=NULL;CHECK(!live_allocations);
    for(size_t point=1;point<=total;++point) {
        attempts=0;fail_at=point;
        CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status==XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at=SIZE_MAX;CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(m);uint64_t bits=99;
    CHECK(execute(program,NULL,0,&bits)==XR_RBC_OK && bits==7);
    xr_rbc_program_destroy(program);CHECK(!live_allocations);
}

static void compiled_string_edge_owners(bool stationary) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction f=test_function(m,"forward_owned_copy",NULL,0,XR_LIR_I64);
    XrLirType texts[]={XR_LIR_STRING,XR_LIR_STRING};
    XrLirBlock entry=test_block(m,f,NULL,0),join=test_block(m,f,texts,2);
    OK(xr_lir_set_entry(m,f,entry));XrLirValue values[2]={{0},{0}},parameters[2]={{0},{0}};
    const char *bytes[]={"FIRST","LONG"};size_t lengths[]={5,4};
    for(unsigned n=0;n<2;++n) {
        if (stationary) {
            XrLirLiteral literal={0};
            OK(xr_lir_add_literal(m,bytes[n],lengths[n],&literal));
            XrLirInstruction op={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
            OK(xr_lir_emit_value(m,entry,&op,&values[n]));
        } else {
            values[n]=test_text_call(m,entry,
                test_text_function(m,n ? "moved_text_short" : "moved_text_long",n ? 1234 : 12345));
        }
        OK(xr_lir_block_parameter(m,join,n,&parameters[n]));
    }
    if (stationary) test_branch(m,entry,join,values,2);
    else {
        XrLirValue swapped[]={values[1],values[0]},choose=test_constant(m,entry,XR_LIR_I1,1);
        OK(xr_lir_set_terminator(m,entry,&(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
            .operands=&choose,.operand_count=1,.edges={{join,values,2},{join,swapped,2}},.edge_count=2}));
    }
    XrLirValue length={0};
    XrLirInstruction op={.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&parameters[0],.operand_count=1};
    OK(xr_lir_emit_value(m,join,&op,&length));
    for(unsigned n=0;n<2;++n) {
        op=(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&parameters[n],.operand_count=1};
        OK(xr_lir_emit_effect(m,join,&op));
    }
    test_return(m,join,length);OK(xr_lir_module_finish(m,NULL));XrLirFunctionView view;
    OK(xr_lir_function_view(m,f,&view));XrRbcCompileDiagnostic diagnostic={0};
    XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(m,f,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(m);
    const XrRbcModule *module=xr_rbc_program_view(program);
    const XrLirValueHomes *homes=rbc_module_value_homes(module,0);
    const XrRbcValueCode *code=xr_rbc_module_value_code(module,0);
    CHECK(homes && code && code->homes==homes && homes->frame.slot_count>=2);
    if (stationary) {
        CHECK(!homes->edge_count);
        for (unsigned n=0;n<2;++n)
            CHECK(xr_lir_home_stationary_edge(homes,values[n].id,parameters[n].id));
        CHECK(homes->values[values[0].id].first_owner != homes->values[values[1].id].first_owner);
    } else {
        CHECK(homes->edge_count==2 && homes->edges[0].count==2 && homes->edges[1].count==2);
        for(unsigned e=0;e<2;++e) for(unsigned n=0;n<2;++n) {
            const XrLirHomeTransfer *move=&homes->transfers[homes->edges[e].first+n];
            CHECK(move->source==values[n^e].id && move->target==parameters[n].id);
            CHECK(move->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE);
        }
    }
    for(unsigned repeat=0;repeat<2;++repeat) {
        uint64_t result=0;
        CHECK(execute(program,NULL,0,&result)==XR_RBC_OK && result==5);
    }
    xr_rbc_program_destroy(program);CHECK(!live_allocations);

}

static void jump_threading(void) {
    uint32_t code[9], original[9], source_ids[9];
    for (unsigned pc = 0; pc < 9; ++pc) {
        code[pc] = XR_RBC_RET0;
        source_ids[pc] = pc + 1;
    }
    CHECK(xr_rbc_encode(&code[0], (XrRbcOperands) {XR_RBC_LT, 0, 1, 0, 0}));
    const size_t jumps[][2] = {{1, 3}, {2, 3}, {3, 4}, {5, 6}, {6, 5}, {7, 5}};
    for (size_t j = 0; j < sizeof(jumps) / sizeof(jumps[0]); ++j)
        CHECK(xr_rbc_jump(&code[jumps[j][0]], jumps[j][0], jumps[j][1], 9));
    memcpy(original, code, sizeof(code));
    XrRbcCompileDiagnostic diagnostic = {0};
    RbcLirCompiler compiler = {
        .code = code, .source_ids = source_ids, .code_count = 9, .diagnostic = &diagnostic};
    size_t live = live_allocations;
    fail_at = attempts + 1;
    CHECK(!rbc_lir_thread_jumps(&compiler));
    CHECK(compiler.status == XR_RBC_COMPILE_OUT_OF_MEMORY);
    CHECK(!memcmp(code, original, sizeof(code)) && live_allocations == live);
    fail_at = SIZE_MAX;
    compiler.status = XR_RBC_COMPILE_OK;
    diagnostic = (XrRbcCompileDiagnostic) {0};
    CHECK(rbc_lir_thread_jumps(&compiler));
    CHECK(live_allocations == live && xr_rbc_word_op(code[1]) == XR_RBC_JMP);
    for (size_t pc = 1; pc <= 3; ++pc)
        CHECK(rbc_lir_jump_target(&compiler, pc) == 4);
    for (size_t pc = 5; pc <= 7; ++pc)
        CHECK(rbc_lir_jump_target(&compiler, pc) == 5);
    for (unsigned pc = 0; pc < 9; ++pc)
        CHECK(source_ids[pc] == pc + 1);
    XrRbcFunction function = {
        .code = code, .code_count = 9, .register_count = 2, .parameter_count = 2};
    XrRbcModule module = {.functions = &function, .function_count = 1};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK);
    CHECK(xr_rbc_module_admit(&module, owner) == XR_RBC_OK);
    xrt_locations_release(owner);

    size_t count = 8193;
    uint32_t *chain = xr_malloc(count * sizeof(*chain));
    CHECK(chain);
    for (size_t pc = 0; pc + 1 < count; ++pc)
        CHECK(xr_rbc_jump(&chain[pc], pc, pc + 1, count));
    chain[count - 1] = XR_RBC_RET0;
    compiler = (RbcLirCompiler) {.code = chain, .code_count = count, .diagnostic = &diagnostic};
    CHECK(rbc_lir_thread_jumps(&compiler));
    for (size_t pc = 0; pc + 1 < count; ++pc)
        CHECK(rbc_lir_jump_target(&compiler, pc) == count - 1);
    xr_free(chain);
    CHECK(live_allocations == live);
    attempts = 0;
}
static void jump_compaction(void) {
    uint32_t code[13], original[13], source_ids[13];
    for (size_t pc = 0; pc < 13; ++pc) {
        code[pc] = XR_RBC_RET0;
        source_ids[pc] = (uint32_t)pc + 1;
    }
    CHECK(xr_rbc_encode(&code[2], (XrRbcOperands){XR_RBC_EQ, 0, 1, 0, 0}));
    CHECK(xr_rbc_encode(&code[5], (XrRbcOperands){XR_RBC_LOADI, 2, 0, 0, 17}));
    CHECK(xr_rbc_encode(&code[7], (XrRbcOperands){XR_RBC_LOADI, 2, 0, 0, 23}));
    CHECK(xr_rbc_encode(&code[9], (XrRbcOperands){XR_RBC_RET, 2, 0, 0, 0}));
    const size_t jumps[][2] = {{0, 2}, {3, 7}, {4, 5}, {6, 9}, {8, 9}, {11, 10}};
    for (size_t j = 0; j < sizeof(jumps) / sizeof(jumps[0]); ++j)
        CHECK(xr_rbc_jump(&code[jumps[j][0]], jumps[j][0], jumps[j][1], 13));
    memcpy(original, code, sizeof(code));
    XrRbcCompileDiagnostic diagnostic = {0};
    RbcLirCompiler compiler = {
        .code = code, .source_ids = source_ids, .code_count = 13, .diagnostic = &diagnostic};
    size_t live = live_allocations;
    fail_at = attempts + 1;
    CHECK(!rbc_lir_compact_jumps(&compiler));
    CHECK(compiler.status == XR_RBC_COMPILE_OUT_OF_MEMORY && compiler.code_count == 13);
    CHECK(!memcmp(code, original, sizeof(code)) && live_allocations == live);
    for (unsigned pc = 0; pc < 13; ++pc) CHECK(source_ids[pc] == pc + 1);
    fail_at = SIZE_MAX;
    compiler.status = XR_RBC_COMPILE_OK;
    diagnostic = (XrRbcCompileDiagnostic){0};
    CHECK(rbc_lir_compact_jumps(&compiler) && compiler.code_count == 6);
    CHECK(rbc_lir_jump_target(&compiler, 1) == 4 && rbc_lir_jump_target(&compiler, 3) == 5);
    const uint32_t sources[] = {3, 4, 6, 7, 8, 10};
    CHECK(!memcmp(source_ids, sources, sizeof(sources)));
    XrRbcFunction function = {
        .code = code, .code_count = compiler.code_count, .register_count = 3, .parameter_count = 2};
    XrRbcModule module = {.functions = &function, .function_count = 1};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK);
    CHECK(xr_rbc_module_admit(&module, owner) == XR_RBC_OK);
    for (uint64_t argument = 1; argument <= 2; ++argument) {
        uint64_t arguments[] = {1, argument}, bits = 0;
        XrRbcExecution *execution = NULL;
        CHECK(rbc_module_prepare(&module, 0, arguments, 2, owner, &execution) == XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
        CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == (argument == 1 ? 23u : 17u));
        xr_rbc_execution_free(&execution);
        xr_rbc_outcome_free(&outcome);
    }
    xrt_locations_release(owner);

    CHECK(xr_rbc_encode(&code[0], (XrRbcOperands){XR_RBC_EQ, 0, 1, 0, 0}));
    CHECK(xr_rbc_jump(&code[1], 1, 2, 3));
    code[2] = XR_RBC_RET0;
    compiler.code_count = 3;
    CHECK(rbc_lir_compact_jumps(&compiler) && compiler.code_count == 3);
    CHECK(xr_rbc_word_op(code[1]) == XR_RBC_JMP && rbc_lir_jump_target(&compiler, 1) == 2);
    CHECK(xr_rbc_jump(&code[0], 0, 0, 2));
    code[1] = XR_RBC_RET0;
    compiler.code_count = 2;
    CHECK(rbc_lir_compact_jumps(&compiler) && compiler.code_count == 1);
    CHECK(rbc_lir_jump_target(&compiler, 0) == 0 && live_allocations == live);
    const XrRbcAggregateOperation returns[] = {XR_RBC_AGGREGATE_RETURN, XR_RBC_FUNCTION_RETURN};
    for (size_t n = 0; n < sizeof(returns) / sizeof(returns[0]); ++n) {
        XrRbcAggregateAccess access = {.operation = returns[n]};
        CHECK(xr_rbc_jump(&code[0], 0, 1, 2));
        CHECK(xr_rbc_encode(&code[1], (XrRbcOperands){XR_RBC_AGGREGATE_ACCESS, 0, 0, 0, 0}));
        compiler.code_count = 2;
        compiler.aggregate_accesses = &access;
        compiler.aggregate_access_count = 1;
        CHECK(rbc_lir_compact_jumps(&compiler) && compiler.code_count == 1);
        CHECK(xr_rbc_word_op(code[0]) == XR_RBC_AGGREGATE_ACCESS && live_allocations == live);
    }
    attempts = 0;
}

static void compiled_float_constants(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = XR_LIR_F64;
    XrLirFunction root = test_function(m, "pooled_comparison", &type, 1, XR_LIR_I1);
    XrLirBlock body = test_block(m, root, NULL, 0);
    OK(xr_lir_set_entry(m, root, body));
    XrLirValue input, result = {0};
    OK(xr_lir_function_parameter(m, root, 0, &input));
    for (unsigned n = 0; n < 40; ++n) {
        XrLirValue constant = test_constant(m, body, type,
            UINT64_C(0x4000000000000000) + ((uint64_t)n << 44));
        XrLirValue operands[] = {input, constant};
        XrLirInstruction comparison = {.op = XR_LIR_FCMP, .type = XR_LIR_I1,
            .predicate = XR_LIR_LE, .operands = operands, .operand_count = 2};
        OK(xr_lir_emit_value(m, body, &comparison, &result));
    }
    test_return(m, body, result);
    OK(xr_lir_module_finish(m, NULL));
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic;
    attempts = 0;
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    CHECK(program->module.functions[0].constant_count == 40);
    uint64_t argument = 0, bits = 0;
    CHECK(execute(program, &argument, 1, &bits) == XR_RBC_OK && bits == 1);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    // Relocation always moves the pool. Fail each real compilation allocation,
    // including its initial reservation and both growth steps, before publish.
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0;
        fail_at = point;
        program = NULL;
        CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at = SIZE_MAX;
    attempts = 0;
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    CHECK(execute(program, &argument, 1, &bits) == XR_RBC_OK && bits == 1);
    xr_rbc_program_destroy(program);
    xr_lir_module_destroy(m);
    CHECK(!live_allocations);
    attempts = 0;
}

static void aggregate_type_projection_failures(void) {
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    XrLirType unused = 0;
    OK(xr_lir_fixed_array_type(module, XR_LIR_U8, 11, &unused));
    OK(xr_lir_fixed_array_type(module, XR_LIR_U8, 256, &unused));
    XrLirFunction root = test_function(module, "physical_types", NULL, 0, XR_LIR_UNIT);
    XrLirBlock body = test_block(module, root, NULL, 0);
    OK(xr_lir_set_entry(module, root, body));
    test_return(module, body, (XrLirValue){0});
    OK(xr_lir_module_finish(module, NULL));
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    CHECK(program->module.aggregate_type_count == 2 && program->module.aggregate_types[0].count == 11 &&
        program->module.aggregate_types[1].count == 256);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0; fail_at = point; program = NULL;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    attempts = 0; fail_at = SIZE_MAX; program = NULL;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    CHECK(program->module.aggregate_type_count == 2 && program->module.aggregate_types[1].count == 256);
    uint64_t bits = 91;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && !bits);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("aggregate type projection %zu allocation failures and retired LIR PASS\n", total);
    attempts = 0;
}

static void aggregate_value_compiler_failures(uint32_t count, bool dynamic, bool edges) {
    XrLirFunction root = {0};
    XrLirModule *module = edges ? fixed_bytecode_loop_fixture(count, &root) :
        fixed_bytecode_fixture(count, dynamic, false, &root);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    CHECK(total > 20 && program->module.functions[0].aggregate_value_count == (edges ? 10 : 1));
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(!live_allocations);
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    uint64_t arguments[] = {edges ? 3 : 37, count - 1}, bits = 0;
    CHECK(execute(program, arguments, edges ? 1 : 2, &bits) == XR_RBC_OK &&
        bits == (edges ? 1107 : dynamic ? (37u + count - 1) & 255u : 37u));
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("aggregate %u-byte %s %zu allocation failures and retired LIR PASS\n",
        count, edges ? "selected edges" : "construction", total);
    attempts = 0;
}

static void composition_compiler_failures(void) {
    XrLirModule *module=NULL;XrLirFunction root={0};callable_composition_fixture(&module,&root);
    callable_allocation_failures(module, root, 42, "Owned composition");
}

static void tuple_compiler_failures(void) {
    XrLirModule *module = tuple_fixture(TUPLE_PROJECT);
    XrLirFunction root = {module, 1};
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(total > 20 && !live_allocations);
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    uint64_t bits = 0;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("Tuple compiler %zu allocation failures and retired LIR PASS\n", total);
    attempts = 0;
}

static void tuple_outcome_buffer_failure(void) {
    XrLirModule *input = tuple_fixture(TUPLE_RETURN);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(input, (XrLirFunction){input, 1}, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(input);
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcCodeOwner *code = xr_rbc_module_code_owner(module);
    const XrRbcValueCode *entry = xr_rbc_module_value_code(module, 0);
    CHECK(code && entry && entry->homes && entry->homes->result_type && code->values &&
        entry->homes->result_type <= code->values->type_count);
    const XrtValueImageType *type = &code->values->types[entry->homes->result_type - 1];
    CHECK(type->kind == XRT_VALUE_TUPLE && type->size == 2 * sizeof(int64_t) && !type->owned_count);
    /* This single entry without State and closures has no other malloc site
     * during prepare. */
    CHECK(module->function_count == 1 && !module->state_spec && !module->functions[0].aggregate_result_type);
    const size_t live_before = live_allocations;
    const uint32_t references = atomic_load(&code->references);
    XrRbcExecution *execution = NULL;
    fail_allocation_size = type->size;
    CHECK(xr_rbc_module_prepare_admitted(module, 0, NULL, 0, xr_rbc_program_locations(program), &execution) ==
        XR_RBC_OUT_OF_MEMORY);
    CHECK(!fail_allocation_size && !execution && live_allocations == live_before);
    CHECK(atomic_load(&code->references) == references);

    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    xr_rbc_execution_free(&execution);
    xr_rbc_program_destroy(program);
    const XrtValueImage *image = NULL;
    uint32_t ordinal = 0;
    const uint8_t *bytes = NULL;
    int64_t fields[2];
    CHECK(xr_rbc_outcome_inline(outcome, &image, &ordinal, &bytes) && image && ordinal && bytes);
    CHECK(&image->types[ordinal - 1] == type);
    memcpy(fields, bytes, sizeof(fields));
    CHECK(fields[0] == -17 && fields[1] == 42);
    xr_rbc_outcome_free(&outcome);
    CHECK(!live_allocations);
    puts("Tuple outcome buffer allocation failure refunded and retry passed");
}

static void aggregate_state_compiler_failures(void) {
    XrLirFunction root = {0};
    XrLirModule *module = fixed_bytecode_state_fixture(17, 0, &root);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(total > 30 && !live_allocations);
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    uint64_t bits = 0;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 128);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("aggregate State %zu allocation failures and retired LIR PASS\n", total);
    attempts = 0;
}

static void aggregate_call_compiler_failures(bool aggregate) {
    XrLirFunction root = {0};
    XrLirModule *module = fixed_bytecode_calls_fixture(17, aggregate, true, &root);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(total > 50 && !live_allocations);
    for (size_t point = 1; point <= total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    xr_rbc_execution_free(&execution); xr_rbc_program_destroy(program);
    if (aggregate) {
        XrPodType type = {0};
        const uint8_t *bytes = NULL;
        CHECK(xr_rbc_outcome_aggregate(outcome, &type, &bytes) && type.count == 17);
        for (uint32_t n = 0; n < type.count; ++n) CHECK(bytes[n] == 37);
    } else {
        uint64_t bits = 0;
        CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == 3737);
    }
    xr_rbc_outcome_free(&outcome);
    CHECK(!live_allocations);
    printf("aggregate calls %s result %zu allocation failures and all metadata retired PASS\n",
        aggregate ? "owned byte" : "scalar", total);
    attempts = 0;
}

/* Runs the program, or only makes the managed types that each run starts with,
 * with room for `budget` allocations, and returns the room that is left. */
static size_t allocation_rest(XrRbcProgram *program, const uint64_t *arguments, size_t count, size_t budget,
    bool only_types) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, arguments, count, &execution) == XR_RBC_OK);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&execution->values, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    xrt_billing_owner_fail_after(billing, budget);
    XrRbcOutcome *outcome = NULL;
    if (only_types) {
        const XrtBackingTypes *types = NULL;
        CHECK(xrt_native_values_backings(&execution->values, &types) == XRT_MANAGED_OK && types);
    } else {
        outcome = xr_rbc_execution_run(execution);
        CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    }
    size_t rest = xrt_billing_owner_stats(billing).fail_after;
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    xrt_billing_owner_drop(billing);
    return rest;
}

/* Runs the program in a guest process with room for `budget` allocations. The
 * failure of one ends that process, and only a complete OOM report at one of
 * the program's actual locations counts. False means that the program finished. */
static bool allocation_fails(const char *name, uint32_t variant, const XrRbcProgram *program, size_t budget,
    uint32_t *source) {
    char argument[32], site[32];
    snprintf(argument, sizeof(argument), "%u", variant);
    snprintf(site, sizeof(site), "%zu", budget);
    VmDeathReport report;
    vm_death_capture(name, site, argument, &report);
    if (!report.status && !report.length && !report.written) return false;
    if (allocation_report(&report, program->locations, XR_XIR_VALUE_OOM, source)) return true;
    fprintf(stderr, "%s:%u budget %zu exit %d\n", name, variant, budget, report.status);
    fwrite(report.error, 1, report.length, stderr);
    exit(2);
}

/* Fail each allocation of a sequential program in turn. Every run starts with
 * those for the managed types. The sweep of mixed_task_arguments() covers them,
 * so this one takes them only with XRAY_EVERY_ALLOCATION=1. */
static size_t allocation_sweep(const char *name, uint32_t variant, XrRbcProgram *program,
    const uint64_t *arguments, size_t count, uint32_t literal, size_t *literal_budget) {
    const size_t room = 1024;
    const size_t types = room - allocation_rest(program, arguments, count, room, true);
    const size_t total = room - allocation_rest(program, arguments, count, room, false);
    CHECK(types && types < total && !allocation_rest(program, arguments, count, total, false));
    for (size_t budget = fault_points_every() ? 0 : types; budget < total; ++budget) {
        uint32_t source = 0;
        CHECK(allocation_fails(name, variant, program, budget, &source));
        if (literal && source == literal) *literal_budget = budget;
    }
    return total;
}

static void allocation_probe(XrRbcProgram *program, const uint64_t *arguments, size_t count) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, arguments, count, &execution) == XR_RBC_OK);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&execution->values, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    XrtBillingOwner *control = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &control) == XRT_MANAGED_OK);
    XrtBillingStats baseline = xrt_billing_owner_stats(control);
    xrt_billing_owner_drop(control);
    xrt_billing_owner_fail_after(billing, (size_t)strtoull(vm_death_site, NULL, 10));
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK && !execution->stack.values &&
        !execution->state && xrt_value_root_empty(&execution->values));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.blocks == baseline.blocks && retired.bytes == baseline.bytes);
    xrt_billing_owner_drop(billing);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    exit(0);
}

#include "lir_display_alloc_cases.h"
#include "lir_string_alloc_cases.h"
#include "lir_map_alloc_cases.h"
#define XR_ARRAY_FORWARDING_ALLOC_CASES
#include "../lir/lir_array_forwarding_bytecode_cases.h"
#undef XR_ARRAY_FORWARDING_ALLOC_CASES
#define XR_ARRAY_LOCAL_ALLOC_CASES
#include "../lir/lir_array_local_bytecode_cases.h"
#undef XR_ARRAY_LOCAL_ALLOC_CASES

static void inline_array_return_allocation_failures(void) {
    XrLirFunction root = {0}, pack = {0};
    XrLirModule *module = inline_array_return_fixture(&root, &pack);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(module, pack, &program, &diagnostic) == XR_RBC_COMPILE_UNSUPPORTED && !program);
    CHECK(strstr(diagnostic.message, "internal typed caller"));
    CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK && program);
    if (vm_death_name) {
        xr_lir_module_destroy(module);
        allocation_probe(program, NULL, 0);
    }
    size_t failures = allocation_sweep("inline", 0, program, NULL, 0, 0, NULL);
    uint64_t bits = 0;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 5);
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("Inline-element Array return rejected %zu billing failures\n", failures);
    callable_allocation_failures(module, root, 5, "inline-element Array return");
}

static void record_compiler_failures(void) {
    XrLirFunction root = {0};
    XrLirModule *module = record_fixture(&root);
    XrRbcProgram *program = NULL;
    attempts = 0; fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, NULL) == XR_RBC_COMPILE_OK);
    size_t total = attempts;
    xr_rbc_program_destroy(program); program = NULL;
    CHECK(total && !live_allocations);
    for (size_t n = 1; n <= total; ++n) {
        attempts = 0; fail_at = n;
        CHECK(xr_rbc_compile(module, root, &program, NULL) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && !live_allocations);
    }
    fail_at = SIZE_MAX;
    CHECK(xr_rbc_compile(module, root, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    size_t retained = live_allocations;
    uint64_t bits = 0;
    attempts = 0;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 100);
    size_t runtime = attempts;
    CHECK(live_allocations == retained);
    for (size_t n = 1; n <= runtime; ++n) {
        attempts = 0; fail_at = n;
        CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OUT_OF_MEMORY);
        CHECK(live_allocations == retained);
    }
    fail_at = SIZE_MAX;
    xr_rbc_program_destroy(program);
    CHECK(!live_allocations);
    printf("Record/Nullable compiler/runtime allocation failures %zu/%zu drained\n", total, runtime);
    attempts = 0;
}
#include "lir_slice_alloc_cases.h"
#include "lir_set_admission_cases.h"
#include "lir_slice_cleanup_alloc_cases.h"
static void compacted_frame_scalar_cells(void) {
    uint32_t words[8]={0},sources[8]={0}; XrRbcRegisterKind kinds[]={XR_RBC_BITS,XR_RBC_BITS};
    XrRbcCompileDiagnostic diagnostic={0};
    RbcLirCompiler c={.code=words,.code_capacity=8,.source_ids=sources,.source_id_capacity=8,
        .cell_kinds=kinds,.cell_count=2,.diagnostic=&diagnostic};
    const XrRbcOperands instructions[]={
        {XR_RBC_JMP,0,0,0,0}, {XR_RBC_LOADI,0,0,0,17}, {XR_RBC_CELL_NEW,0,0,0,0}, {XR_RBC_RET,0,0,0,0},
        {XR_RBC_LOADI,0,0,0,42}, {XR_RBC_CELL_NEW,0,0,0,1}, {XR_RBC_CELL_READ,1,0,0,0}, {XR_RBC_RET,1,0,0,0}};
    // Finished LIR rejects unreachable blocks. Exercise the actual compiler
    // compactor with its emitted dead constructor instead of bypassing finish.
    for (size_t n=0;n<8;++n) {
        XrRbcOperands op=instructions[n]; c.current_source_id=(uint32_t)n+1;
        CHECK(rbc_lir_emit(&c,op.op,op.a,op.b,op.c,op.immediate));
    }
    CHECK(xr_rbc_jump(words,0,4,8)); CHECK(rbc_lir_compact_jumps(&c)); CHECK(rbc_lir_cells_compact(&c));
    CHECK(c.code_count==4 && c.cell_count==1 && xr_rbc_word_op(words[1])==XR_RBC_CELL_NEW && !(words[1]>>16));
    for (uint32_t n=0;n<4;++n) CHECK(sources[n]==n+5);
    XrRbcFunction function={.code=words,.code_count=c.code_count,.register_count=2,.cell_count=c.cell_count};
    XrRbcModule module={.functions=&function,.function_count=1}; XrtLocationOwner *locations=NULL;
    CHECK(xrt_locations_create(NULL,0,&locations)==XRT_LOCATION_OK);
    XrRbcExecution *execution=NULL; CHECK(rbc_module_prepare(&module,0,NULL,0,locations,&execution)==XR_RBC_OK);
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution); uint64_t result=0;
    CHECK(xr_rbc_outcome_status(outcome)==XR_RBC_OK && xr_rbc_outcome_bits(outcome,&result) && result==42);
    xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome); xrt_locations_release(locations);
    CHECK(!live_allocations);
}
/* Each typed call needs one activation block. A returning call leaves it for
 * the next call of the same function, so repeating the call allocates no more. */
static size_t repeated_text_call_attempts(unsigned calls) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction text=test_function(m,"repeated_literal_text",NULL,0,XR_LIR_STRING);
    XrLirBlock body=test_block(m,text,NULL,0);OK(xr_lir_set_entry(m,text,body));
    XrLirLiteral literal={0};OK(xr_lir_add_literal(m,"abc",3,&literal));
    XrLirValue value={0};
    XrLirInstruction create={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
    OK(xr_lir_emit_value(m,body,&create,&value));test_return(m,body,value);
    XrLirFunction root=test_function(m,"repeated_text_calls",NULL,0,XR_LIR_I64);
    XrLirBlock entry=test_block(m,root,NULL,0);OK(xr_lir_set_entry(m,root,entry));
    XrLirValue total=test_constant(m,entry,XR_LIR_I64,0);
    for(unsigned n=0;n<calls;++n) {
        XrLirValue result={0},length={0};
        OK(xr_lir_emit_value(m,entry,&(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_STRING,.callee=text},&result));
        XrLirInstruction len={.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&result,.operand_count=1};
        OK(xr_lir_emit_value(m,entry,&len,&length));
        XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1};
        OK(xr_lir_emit_effect(m,entry,&drop));
        total=test_binary(m,entry,XR_LIR_ADD,total,length,XR_LIR_PREDICATE_NONE);
    }
    test_return(m,entry,total);OK(xr_lir_module_finish(m,NULL));
    XrRbcProgram *program=NULL;XrRbcCompileDiagnostic diagnostic={0};
    CHECK(xr_rbc_compile(m,root,&program,&diagnostic)==XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(m);
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    attempts=0;metadata_allocations=0;
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
    size_t used=attempts+metadata_allocations;
    uint64_t result=0;
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK && xr_rbc_outcome_bits(outcome,&result) &&
        result==3u*calls);
    xr_rbc_execution_free(&execution);xr_rbc_outcome_free(&outcome);
    xr_rbc_program_destroy(program);CHECK(!live_allocations);
    return used;
}
static void repeated_calls_reuse_activations(void) {
    size_t few=repeated_text_call_attempts(2),many=repeated_text_call_attempts(8);
    printf("Repeated typed calls: %zu run allocations for two calls, %zu for eight\n",few,many);
    CHECK(few==many);
}

/* A function that owns one String and returns its length. */
static XrLirFunction text_length_function(XrLirModule *m,const char *name,const char *text,size_t length) {
    XrLirFunction function=test_function(m,name,NULL,0,XR_LIR_I64);
    XrLirBlock body=test_block(m,function,NULL,0);OK(xr_lir_set_entry(m,function,body));
    XrLirLiteral literal={0};OK(xr_lir_add_literal(m,text,length,&literal));
    XrLirValue value={0},result={0};
    OK(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id},&value));
    OK(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&value,.operand_count=1},&result));
    OK(xr_lir_emit_effect(m,body,&(XrLirInstruction){.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1}));
    test_return(m,body,result);
    return function;
}
typedef struct AwaitedTask {
    bool again;       /* Waits twice. */
    bool text;        /* The task makes a String. */
    unsigned unused;  /* Functions with a literal each, called only on a path that is not taken. */
} AwaitedTask;
/* The run allocations of a program that waits once or twice for one task, and
 * their bytes. The task belongs to the main thread, so all of them are counted
 * there. */
static size_t awaited_task_attempts(AwaitedTask shape,size_t *bytes) {
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirType handle=test_task_type(m,XR_LIR_I64,0);
    XrLirFunction worker={0},root={0};
    if (shape.text) worker=text_length_function(m,"answer","abc",3);
    else {
        worker=test_function(m,"answer",NULL,0,XR_LIR_I64);
        XrLirBlock body=test_block(m,worker,NULL,0);OK(xr_lir_set_entry(m,worker,body));
        test_return(m,body,test_constant(m,body,XR_LIR_I64,3));
    }
    XrLirFunction unused[12]={{0}};
    CHECK(shape.unused<=sizeof(unused)/sizeof(*unused));
    for (unsigned n=0;n<shape.unused;++n) {
        char name[32];const int length=snprintf(name,sizeof(name),"unused_%u",n);
        CHECK(length>0 && (size_t)length<sizeof(name));
        unused[n]=text_length_function(m,name,name,(size_t)length);
    }
    OK(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="awaited",.name_length=7,.result=XR_LIR_I64,
        .may_suspend=true},&root));
    OK(xr_lir_define_function(m,root));
    XrLirBlock at=test_block(m,root,NULL,0);OK(xr_lir_set_entry(m,root,at));
    if (shape.unused) {
        XrLirBlock calls=test_block(m,root,NULL,0),start=test_block(m,root,NULL,0);
        XrLirValue one=test_constant(m,at,XR_LIR_I64,1),two=test_constant(m,at,XR_LIR_I64,2);
        XrLirValue never=test_binary(m,at,XR_LIR_ICMP,two,one,XR_LIR_LT),total=test_constant(m,calls,XR_LIR_I64,0);
        OK(xr_lir_set_terminator(m,at,&(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&never,
            .operand_count=1,.edges={{.target=calls},{.target=start}},.edge_count=2}));
        for (unsigned n=0;n<shape.unused;++n) {
            XrLirValue length={0};
            OK(xr_lir_emit_value(m,calls,&(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_I64,.callee=unused[n]},&length));
            total=test_binary(m,calls,XR_LIR_ADD,total,length,XR_LIR_PREDICATE_NONE);
        }
        test_return(m,calls,total);
        at=start;
    }
    XrLirValue task={0},result={0};
    OK(xr_lir_emit_value(m,at,&(XrLirInstruction){.op=XR_LIR_GO,.type=handle,.callee=worker,.bits=XR_LIR_GO_MAIN},&task));
    for (unsigned waits=shape.again?2:1;waits;--waits) {
        XrLirBlock next=test_block(m,root,(XrLirType[]){XR_LIR_I64,handle},2);
        OK(xr_lir_set_terminator(m,at,&(XrLirInstruction){.op=XR_LIR_TASK_AWAIT,.type=XR_LIR_I64,.operands=&task,
            .operand_count=1,.edges={{.target=next,.arguments=&task,.argument_count=1}},.edge_count=1}));
        OK(xr_lir_block_parameter(m,next,0,&result));OK(xr_lir_block_parameter(m,next,1,&task));
        at=next;
    }
    OK(xr_lir_emit_effect(m,at,&(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&task,.operand_count=1}));
    test_return(m,at,result);OK(xr_lir_module_finish(m,NULL));
    XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(m,root,&program,NULL)==XR_RBC_COMPILE_OK);
    CHECK(xr_rbc_program_view(program)->function_count>=2u+shape.unused);
    xr_lir_module_destroy(m);
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    attempts=0;metadata_allocations=0;requested_bytes=0;
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution);
    size_t used=attempts+metadata_allocations;
    *bytes=requested_bytes;
    uint64_t bits=0;
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK && xr_rbc_outcome_bits(outcome,&bits) && bits==3);
    xr_rbc_execution_free(&execution);xr_rbc_outcome_free(&outcome);
    xr_rbc_program_destroy(program);CHECK(!live_allocations);
    return used;
}
static void ready_wait_allocates_nothing(void) {
    size_t bytes=0;
    size_t once=awaited_task_attempts((AwaitedTask){0},&bytes),twice=awaited_task_attempts((AwaitedTask){.again=true},&bytes);
    printf("Waits for one task: %zu run allocations for one wait, %zu for two\n",once,twice);
    CHECK(once && once==twice);
}
/* What starting a task takes depends on the task, not on the program around it. */
static void task_start_ignores_program_size(void) {
    for (unsigned text=0;text<2;++text) {
        size_t few_bytes=0,many_bytes=0;
        size_t few=awaited_task_attempts((AwaitedTask){.text=text!=0,.unused=2},&few_bytes);
        size_t many=awaited_task_attempts((AwaitedTask){.text=text!=0,.unused=12},&many_bytes);
        printf("Starts one %s task: %zu allocations with %zu bytes beside 2 functions, %zu with %zu beside 12\n",
            text ? "String" : "word",few,few_bytes,many,many_bytes);
        CHECK(few && few==many && few_bytes==many_bytes);
    }
}

XrRbcProgram *rbc_task_argument_fixture(void);

static void mixed_task_arguments(void) {
    XrRbcProgram *program = rbc_task_argument_fixture();
    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrtLocationOwner *locations = xr_rbc_program_locations(program);
    const XrRbcValueCode *caller = NULL;
    XrRbcValueAccess *first = NULL, *second = NULL;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)f);
        for (size_t i = 0; code && i < code->access_count; ++i) {
            if (code->accesses[i].operation != XR_RBC_VALUE_TASK_SPAWN) continue;
            CHECK(!caller || caller == code);
            caller = code;
            XrRbcValueAccess *site = (XrRbcValueAccess *)&code->accesses[i];
            if (!first) first = site;
            else { CHECK(!second); second = site; }
        }
    }
    CHECK(first && second && first->count == 4 && second->count == 4);
    XrRbcValueAccess saved = *first;
    first->first = UINT32_MAX;
    CHECK(xr_rbc_module_admit(module, locations) == XR_RBC_INVALID);
    *first = saved;
    first->count = 3;
    CHECK(xr_rbc_module_admit(module, locations) == XR_RBC_INVALID);
    *first = saved;
    uint32_t *args = (uint32_t *)&caller->arguments[first->first];
    uint32_t last = args[3];
    args[3] = args[2];  /* sender formal supplied a receiver */
    CHECK(xr_rbc_module_admit(module, locations) == XR_RBC_INVALID);
    args[3] = args[1];  /* sender formal supplied a scalar */
    CHECK(xr_rbc_module_admit(module, locations) == XR_RBC_INVALID);
    args[3] = 0;
    CHECK(xr_rbc_module_admit(module, locations) == XR_RBC_INVALID);
    args[3] = last;

    XrtBillingOwner *control = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &control) == XRT_MANAGED_OK);
    XrtBillingStats baseline = xrt_billing_owner_stats(control);
    if (vm_death_name && !strcmp(vm_death_name, "mixed")) allocation_probe(program, NULL, 0);
    if (!vm_death_name) {
        /* Its tasks run on several threads, so the number of allocations varies. */
        size_t allowance = 0;
        uint32_t source = 0;
        while (allocation_fails("mixed", 0, program, allowance, &source)) ++allowance;
        CHECK(allowance && allowance <= 256);
        printf("Mixed task arguments rejected %zu allocation failures\n", allowance);
    }
    xrt_billing_owner_drop(control);

    /* A well-typed sender whose producing expression has not run cannot be
     * captured. The earlier three positions and their duplicate owners unwind. */
    args[3] = caller->arguments[second->first];
    XrRbcStatus admitted = xr_rbc_module_admit(module, locations);
    CHECK(admitted == XR_RBC_OK); /* The sealed description has the right type. */
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&execution->values, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    VM_FATAL(xr_rbc_execution_run(execution), VM_VALUE_FAILURE(1, "memory-module-v1:id=12:lir-lowering:9:11-9:14"));
    xr_rbc_execution_free(&execution);
    XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.blocks == baseline.blocks && retired.bytes == baseline.bytes);
    xrt_billing_owner_drop(billing);
    args[3] = last;
    xr_rbc_program_destroy(program);
}

int main(int argc, char **argv) {
    if (vm_death_child(argc, argv)) {
        unsigned variant = (unsigned)strtoul(vm_death_argument, NULL, 10);
        if (!strcmp(vm_death_name, "mixed") || !strcmp(vm_death_name, "mixed_task_arguments")) mixed_task_arguments();
        if (!strcmp(vm_death_name, "inline")) inline_array_return_allocation_failures();
        if (!strcmp(vm_death_name, "map")) map_borrowed_literal_fault_and_skip();
        if (!strcmp(vm_death_name, "string")) {
            XrLirModule *module=NULL; OK(string_ref_fixture(&module));
            XrLirFunction root={0}; OK(xr_lir_function_at(module,0,&root));
            XrRbcProgram *program=NULL; CHECK(xr_rbc_compile(module,root,&program,NULL)==XR_RBC_COMPILE_OK);
            xr_lir_module_destroy(module);
            allocation_probe(program,NULL,0);
        }
        if (!strcmp(vm_death_name, "forward"))
            allocation_probe(array_forwarding_compile(array_forward_fixture(XR_LIR_I64,ARRAY_FORWARD_SNAPSHOT)),NULL,0);
        if (!strcmp(vm_death_name, "local"))
            allocation_probe(array_forwarding_compile(array_local_fixture(true,true)),NULL,0);
        if (!strcmp(vm_death_name, "record"))
            allocation_probe(rbc_record_push_fixture(variant / 2u, variant % 2u != 0), NULL, 0);
        if (!strcmp(vm_death_name, "cleanup") || !strcmp(vm_death_name, "slice_cleanup_billing"))
            slice_cleanup_billing(variant >= 2 ? XR_LIR_U8 : XR_LIR_I64,
                variant % 2 ? SLICE_CLEANUP_CALL_AFTER : SLICE_CLEANUP_CALL_BEFORE);
        if (!strcmp(vm_death_name, "slice")) slice_retain_probe(variant ? XR_LIR_U8 : XR_LIR_I64, 0, 0, false);
        if (!strcmp(vm_death_name, "retain")) {
            size_t fail_return, fail_retain;
            unsigned retire;
            CHECK(sscanf(vm_death_site,"%zu-%zu-%u",&fail_return,&fail_retain,&retire)==3);
            slice_retain_probe(variant ? XR_LIR_U8 : XR_LIR_I64, fail_return, fail_retain, retire != 0);
        }
        return 2;
    }
    // Keep the last completed allocation fixture visible even after a fatal abort.
    CHECK(!setvbuf(stdout,NULL,_IONBF,0));
    mixed_task_arguments();
    compacted_frame_scalar_cells();
    repeated_calls_reuse_activations();
    ready_wait_allocates_nothing();
    task_start_ignores_program_size();
    set_new_admission();
    owned_program_admission();
    record_compiler_failures();
    map_compiler_failures();
    map_borrowed_literal_fault_and_skip();
    map_pushes_keep_one_owner();
    composition_compiler_failures();
    tuple_compiler_failures();
    tuple_outcome_buffer_failure();
    typed_edge_spill_cycles();
    string_reference_allocation_failures();
    slice_boundary_allocation_failures();
    slice_cleanup_allocation_failures();
    inline_array_return_allocation_failures();
    aggregate_call_compiler_failures(false);
    aggregate_call_compiler_failures(true);
    aggregate_state_compiler_failures();
    aggregate_value_compiler_failures(17, false, false);
    aggregate_value_compiler_failures(300, true, false);
    aggregate_value_compiler_failures(17, false, true);
    aggregate_type_projection_failures();
    array_reference_compiler_failures();
    compiled_array_edge_owners(false);
    compiled_array_edge_owners(true);
    array_forwarding_allocation_cases();
    array_local_allocation_cases();
    array_compiler_failures("string",511);
    array_compiler_failures("large",1500);
    array_compiler_failures("array-spills-string",1500);
    compiled_float_constants();
    jump_threading();
    jump_compaction();
    compiled_string_edge_owners(false);
    compiled_string_edge_owners(true);
    compiled_spills();
    literal_allocation_failures();
    register_workspace_failure();
    source_map_failures();
    XrLirFunction root;
    XrLirModule *m = cell_compiler_module(&root);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic;
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    for (size_t f = 0; f < program->module.function_count; ++f) {
        const XrRbcFunction *function = &program->module.functions[f];
        CHECK(function->source_ids && function->source_id_count == function->code_count);
        for (size_t pc = 0; pc < function->code_count; ++pc)
            CHECK(!function->source_ids[pc] ||
                xrt_locations_get(program->locations, function->source_ids[pc]));
    }
    size_t total = attempts;
    xr_rbc_program_destroy(program);
    const size_t failures[] = {1, total / 2, total};
    for (size_t i = 0; i < 3; ++i) {
        attempts = 0; fail_at = failures[i]; program = NULL;
        CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
        CHECK(!program && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY);
        fail_at = SIZE_MAX;
        CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
        uint64_t n = 12, result = 0;
        CHECK(execute(program, &n, 1, &result) == XR_RBC_OK && result == 144);
        xr_rbc_program_destroy(program);
    }
    program = NULL;
    fail_location_allocation = true;
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OUT_OF_MEMORY);
    CHECK(!program && !fail_location_allocation && diagnostic.status == XR_RBC_COMPILE_OUT_OF_MEMORY);
    CHECK(xr_rbc_compile(m, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    CHECK(xr_rbc_program_locations(program));
    xr_rbc_program_destroy(program);
    xr_lir_module_destroy(m);
    slice_compiler_failures();
    callable_compiler_failures();
    callable_mutable_frame_storage();
    callable_factory_failures();
    display_compiler_failures();
    compiled_source_maps();
    frame_cfg_compiler_failures();
    CHECK(!live_allocations);
    puts("lir_bytecode_alloc: passed (representative compiler/owner failures, relocating buffers)");
    return 0;
}
