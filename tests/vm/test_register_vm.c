/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_register_vm.c - Scalar bytecode behavior and rejection tests.
 *
 * KEY CONCEPT:
 *   Independent expected values exercise wrapping arithmetic, control flow,
 *   native calls and recursive VM calls on both dispatch implementations.
 */

#include "vm_death.h"
#include "register_vm_programs.h"
#include "../lir/native_entry_lookup.h"
#include "vm/register/xrbc_internal.h"
#include "shared/xerror_codes.h"
#include "vm/register/xrbc_lir.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_verify.h"
#if defined(XR_RBC_LINKED_MATH_LERP)
#include "xir/xxir_builtin_stdlib.h"
#endif
#include "shared/xr_time_offset.h"
#include "f64_family_vectors.h"
#include <fenv.h>
#if defined(XR_ARCH_X86_64)
#include <xmmintrin.h>
#endif
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static XrRbcStatus execute(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t count, uint64_t *bits) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    XrRbcExecution *execution = NULL;
    XrRbcStatus status = xr_rbc_module_prepare(module, entry, arguments, count, locations, &execution);
    xrt_locations_release(locations);
    if (status != XR_RBC_OK) return status;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome);
    status = xr_rbc_outcome_status(outcome);
    xr_rbc_outcome_bits(outcome, bits);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    return status;
}

static void reject_prepare(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t count) {
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, entry, arguments, count, owner, &execution) == XR_RBC_INVALID);
    CHECK(!execution);
    xrt_locations_release(owner);
}

static void test_task_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);

    emit(fixture.code, 3, XR_RBC_TASK_RELEASE, 0, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(fixture.code, 4, XR_RBC_TASK_AWAIT, 1, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(fixture.code, 3, XR_RBC_TASK_AWAIT, 1, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0);  /* returning with a live owner */
    emit(fixture.code, 4, XR_RBC_TASK_RELEASE, 0, 0, 0);
    immediate(fixture.code, 1, XR_RBC_LOADI, 0, 1);
    reject_prepare(&fixture.module, 0, NULL, 0);  /* scalar cannot construct a task */
    immediate(fixture.code, 1, XR_RBC_TASK_SPAWN, 0, 9);
    reject_prepare(&fixture.module, 0, NULL, 0);
}

static void test_bool_task_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    fixture.kinds[0] = XR_RBC_TASK_BOOL;
    reject_prepare(&fixture.module, 0, NULL, 0);
    fixture.functions[1].bool_result = true;
    uint64_t bits = 0;
    immediate(fixture.code, 0, XR_RBC_LOADI, 2, 1);
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 1);
    immediate(fixture.code, 0, XR_RBC_LOADI, 2, 0);
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 0);
    immediate(fixture.code, 0, XR_RBC_LOADI, 2, 2);
    VM_FATAL(execute(&fixture.module, 0, NULL, 0, &bits), VM_VALUE_FAILURE(1, "unknown source"));
    fixture.functions[1].unit_result = true;
    reject_prepare(&fixture.module, 0, NULL, 0);
}

static void test_task_group_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    uint32_t code[9];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW};
    fixture.functions[0] = (XrRbcFunction){.code=code, .code_count=9, .register_count=4,
        .register_kinds=kinds, .register_kind_count=4};
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    immediate(code, 1, XR_RBC_LOADI, 3, 42);
    immediate(code, 2, XR_RBC_TASK_SPAWN, 1, 1);
    emit(code, 3, XR_RBC_SCOPE_MEMBER, 0, 1, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 5, XR_RBC_TASK_AWAIT, 2, 1, 0);
    emit(code, 6, XR_RBC_TASK_RELEASE, 1, 0, 0);
    emit(code, 7, XR_RBC_MOV, 2, 2, 0);
    emit(code, 8, XR_RBC_RET, 2, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);

    emit(code, 4, XR_RBC_SCOPE_MEMBER, 0, 1, 0); /* registering independently of a spawn */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_MOV, 2, 2, 0); /* returning with a live group */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    CHECK(xr_rbc_jump(code + 7, 7, 3, 9)); /* reusing the previously registered handle */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 7, XR_RBC_SCOPE_JOIN, 0, 0, 0); /* a second join after consumption */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 7, XR_RBC_MOV, 2, 2, 0);
    fixture.functions[0].parameter_count = 1;
    reject_prepare(&fixture.module, 0, &bits, 1); /* caller cannot forge a group capability */
    fixture.functions[0].parameter_count = 0;

    /* An early exit joins too, after it cancelled the members. */
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 1, 0);
    immediate(code, 5, XR_RBC_LOADI, 2, 7);
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 7);
    code[4] = XR_RBC_SCOPE_JOIN | (3u << 16); /* an unknown kind of exit */
    reject_prepare(&fixture.module, 0, NULL, 0);
    fixture.functions[0].may_cancel = true;
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, XR_RBC_EXIT_CANCELLED, 0); /* no cancellation is set aside */
    reject_prepare(&fixture.module, 0, NULL, 0);
    fixture.functions[0].may_cancel = false; /* and here none can arrive */
    reject_prepare(&fixture.module, 0, NULL, 0);
    code[4] = XR_RBC_SCOPE_JOIN | (1u << 24);
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 1, 0);
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 1, 0); /* a member that fails leaves the others running */
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 7);
    code[0] = XR_RBC_SCOPE_BEGIN | (2u << 16); /* the only option of a group */
    reject_prepare(&fixture.module, 0, NULL, 0);
}

/* The wait at the end of a scope leaves the group to its join. */
static void test_task_group_wait_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    uint32_t code[9];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW};
    fixture.functions[0] = (XrRbcFunction){.code=code, .code_count=9, .register_count=4,
        .register_kinds=kinds, .register_kind_count=4};
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    immediate(code, 1, XR_RBC_LOADI, 3, 42);
    immediate(code, 2, XR_RBC_TASK_SPAWN, 1, 1);
    emit(code, 3, XR_RBC_SCOPE_MEMBER, 0, 1, 0);
    emit(code, 4, XR_RBC_SCOPE_WAIT, 0, 0, 0);
    emit(code, 5, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 6, XR_RBC_TASK_AWAIT, 2, 1, 0);
    emit(code, 7, XR_RBC_TASK_RELEASE, 1, 0, 0);
    emit(code, 8, XR_RBC_RET, 2, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);
    emit(code, 5, XR_RBC_SCOPE_WAIT, 0, 0, 0); /* waiting does not consume the group */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_SCOPE_JOIN, 0, 0, 0); /* and a joined group has no wait */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 5, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    code[4] = XR_RBC_SCOPE_WAIT | (1u << 16); /* a wait has no option */
    reject_prepare(&fixture.module, 0, NULL, 0);
}

/* A scope inside a scope opens a group of its own. Each group has one join,
 * the inner one first. */
static void test_nested_task_group_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    uint32_t code[10];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_TASK_GROUP, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW};
    fixture.functions[0] = (XrRbcFunction){.code=code, .code_count=10, .register_count=5,
        .register_kinds=kinds, .register_kind_count=5};
    emit(code, 0, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 1, 0, 0);
    immediate(code, 2, XR_RBC_LOADI, 4, 42);
    immediate(code, 3, XR_RBC_TASK_SPAWN, 2, 1);
    emit(code, 4, XR_RBC_SCOPE_MEMBER, 1, 2, 0);
    emit(code, 5, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    emit(code, 6, XR_RBC_TASK_AWAIT, 3, 2, 0);
    emit(code, 7, XR_RBC_TASK_RELEASE, 2, 0, 0);
    emit(code, 8, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 9, XR_RBC_RET, 3, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 42);

    emit(code, 8, XR_RBC_SCOPE_JOIN, 1, 0, 0); /* the inner group twice, the outer one never */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 8, XR_RBC_MOV, 3, 3, 0); /* returning with a live outer group */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 5, XR_RBC_SCOPE_JOIN, 0, 0, 0); /* the outer group before the inner one */
    emit(code, 8, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 5, XR_RBC_SCOPE_JOIN, 1, 0, 0);
    emit(code, 8, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 4, XR_RBC_SCOPE_MEMBER, 0, 2, 0); /* a member of the group around the innermost */
    reject_prepare(&fixture.module, 0, NULL, 0);
    emit(code, 4, XR_RBC_SCOPE_MEMBER, 1, 2, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 0, 0, 0); /* opening over a live group */
    reject_prepare(&fixture.module, 0, NULL, 0);
}

/* A mask nests: each one remembers what was there before it. */
static void test_cancel_mask_words(void) {
    uint32_t code[5];
    const XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_BITS, XR_RBC_TASK_I64};
    XrRbcFunction function = {.code=code, .code_count=5, .register_count=3, .register_kinds=kinds,
        .register_kind_count=3, .may_cancel=true};
    XrRbcModule module = {.functions=&function, .function_count=1};
    emit(code, 0, XR_RBC_CANCEL_MASK, 0, 0, 0);
    emit(code, 1, XR_RBC_CANCEL_MASK, 1, 0, 0);
    emit(code, 2, XR_RBC_CANCEL_UNMASK, 1, 0, 0);
    emit(code, 3, XR_RBC_CANCEL_UNMASK, 0, 0, 0);
    uint64_t bits = 9;
    for (uint32_t mask = 0; mask < 2; ++mask) {
        emit(code, 4, XR_RBC_RET, mask, 0, 0);
        CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == mask);
    }
    function.may_cancel = false;
    reject_prepare(&module, 0, NULL, 0);
    function.may_cancel = true;
    for (uint32_t op = XR_RBC_CANCEL_MASK; op <= XR_RBC_CANCEL_UNMASK; ++op) {
        emit(code, 0, op, 2, 0, 0); /* a Task handle is not a mask */
        reject_prepare(&module, 0, NULL, 0);
    }
}

/* A function that waits for a task it cancelled itself. The wait ends as
 * cancelled whether that task ever ran or not, so nothing here depends on
 * time. The landing joins the group of the function, then runs a cleanup that
 * is cancelled the same way, and the next one behind it. */
enum { WAIT_LANDING = 15, WAIT_ABORTED = 24, WAIT_NEXT = 25, WAIT_END = 26, WAIT_WORDS = 29 };
typedef struct CancelledWait {
    uint32_t code[WAIT_WORDS], worker[5], leaf[1];
    uint64_t constants[2];
    XrRbcRegisterKind kinds[5], worker_kinds[4];
    XrRbcFunction functions[3];
    XrRbcModule module;
} CancelledWait;

static void make_cancelled_wait(CancelledWait *w) {
    enum { CANCELLED, MEMBER, GROUP, BITS, WINDOW };
    *w = (CancelledWait){.constants={1, BITS | (uint64_t)XR_RBC_PRINT_I64 << 8},
        .kinds={XR_RBC_TASK_I64, XR_RBC_TASK_I64, XR_RBC_TASK_GROUP, XR_RBC_BITS, XR_RBC_CALL_WINDOW},
        .worker_kinds={XR_RBC_BITS, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW}};
    uint32_t *code = w->code;
    immediate(code, 0, XR_RBC_LOADI, WINDOW, 30000);
    immediate(code, 1, XR_RBC_TASK_SPAWN, CANCELLED, 1);
    emit(code, 2, XR_RBC_TASK_CANCEL, CANCELLED, 0, 0);
    emit(code, 3, XR_RBC_SCOPE_BEGIN, GROUP, 0, 0);
    immediate(code, 4, XR_RBC_LOADI, WINDOW, 30000);
    immediate(code, 5, XR_RBC_TASK_SPAWN, MEMBER, 1);
    emit(code, 6, XR_RBC_SCOPE_MEMBER, GROUP, MEMBER, 0);
    emit(code, 7, XR_RBC_TASK_RELEASE, MEMBER, 0, 0);
    emit(code, 8, XR_RBC_CANCEL_MARK, 0, 0, 0);
    CHECK(xr_rbc_jump(code + 9, 9, WAIT_LANDING, WAIT_WORDS));
    emit(code, 10, XR_RBC_TASK_AWAIT, BITS, CANCELLED, 0);
    emit(code, 11, XR_RBC_CANCEL_CLEAR, 0, 0, 0);
    emit(code, 12, XR_RBC_SCOPE_JOIN, GROUP, XR_RBC_EXIT_NORMAL, 0);
    emit(code, 13, XR_RBC_TASK_RELEASE, CANCELLED, 0, 0);
    emit(code, 14, XR_RBC_RET, BITS, 0, 0);

    emit(code, WAIT_LANDING, XR_RBC_UNWIND_BEGIN, 0, 0, 0);
    emit(code, 16, XR_RBC_SCOPE_JOIN, GROUP, XR_RBC_EXIT_CANCELLED, 0);
    immediate(code, 17, XR_RBC_LOADI, BITS, 7);
    emit(code, 18, XR_RBC_CANCEL_MARK, 0, 0, 0);
    CHECK(xr_rbc_jump(code + 19, 19, WAIT_ABORTED, WAIT_WORDS));
    emit(code, 20, XR_RBC_TASK_AWAIT, BITS, CANCELLED, 0);
    emit(code, 21, XR_RBC_CANCEL_CLEAR, 0, 0, 0);
    immediate(code, 22, XR_RBC_PRINT, 0, 0); /* never: the rest of the first cleanup */
    CHECK(xr_rbc_jump(code + 23, 23, WAIT_NEXT, WAIT_WORDS));
    emit(code, WAIT_ABORTED, XR_RBC_UNWIND_CONTINUE, 0, 0, 0);
    immediate(code, WAIT_NEXT, XR_RBC_PRINT, 0, 0);
    emit(code, WAIT_END, XR_RBC_UNWIND_END, 0, 0, 0);
    emit(code, 27, XR_RBC_TASK_RELEASE, CANCELLED, 0, 0);
    emit(code, 28, XR_RBC_FAIL_RETURN, 0, 0, 0);
    /* A worker waits for one short task after another until it is cancelled. */
    emit(w->worker, 0, XR_RBC_MOV, 3, 0, 0);
    immediate(w->worker, 1, XR_RBC_TASK_SPAWN, 1, 2);
    emit(w->worker, 2, XR_RBC_TASK_AWAIT, 2, 1, 0);
    emit(w->worker, 3, XR_RBC_TASK_RELEASE, 1, 0, 0);
    CHECK(xr_rbc_jump(w->worker + 4, 4, 0, 5));
    emit(w->leaf, 0, XR_RBC_RET, 0, 0, 0);
    w->functions[0] = (XrRbcFunction){.code=code, .code_count=WAIT_WORDS, .constants=w->constants,
        .constant_count=2, .register_count=5, .register_kinds=w->kinds, .register_kind_count=5, .may_cancel=true};
    w->functions[1] = (XrRbcFunction){.code=w->worker, .code_count=5, .parameter_count=1, .register_count=4,
        .register_kinds=w->worker_kinds, .register_kind_count=4};
    w->functions[2] = (XrRbcFunction){.code=w->leaf, .code_count=1, .register_count=1, .parameter_count=1};
    w->module = (XrRbcModule){.functions=w->functions, .function_count=3};
}

static void count_line(void *context, bool acquire) {
    *(unsigned *)context += acquire;
}

/* Runs the program, which ends as cancelled, and returns how many lines it wrote. */
static unsigned cancelled_wait_lines(const XrRbcModule *module) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, NULL, 0, locations, &execution) == XR_RBC_OK);
    unsigned lines = 0;
    xrt_stdout_set_guard(count_line, &lines);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    xrt_stdout_set_guard(NULL, NULL);
    XrXirValueStatus fault = XR_XIR_VALUE_OK;
    uint32_t source = 0;
    const XrtLocationOwner *owner = NULL;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_VALUE_FAILURE &&
        xr_rbc_outcome_value_failure(outcome, &fault, &source, &owner) && fault == XR_XIR_VALUE_CANCELLED);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    xrt_locations_release(locations);
    return lines;
}

static void test_cancelled_wait_words(void) {
    const uint32_t nothing = XR_RBC_JMP; /* to the next word */
    CancelledWait wait;
    for (unsigned rest = 0; rest < 2; ++rest) {
        make_cancelled_wait(&wait);
        if (!rest) wait.code[22] = nothing;
        CHECK(cancelled_wait_lines(&wait.module) == 1);
    }

    const struct { uint32_t at, word; } refused[] = {
        {WAIT_LANDING, nothing}, /* a cancelled join, and an end, with no cancellation set aside */
        {WAIT_END, nothing}, /* leaving with one set aside */
        {27, XR_RBC_UNWIND_END}, /* ending it twice */
        {13, XR_RBC_UNWIND_END}, /* ending one on the path that was not cancelled */
        {13, XR_RBC_UNWIND_CONTINUE},
        {WAIT_ABORTED, XR_RBC_UNWIND_BEGIN}, /* two depths meet behind the first cleanup */
        {WAIT_ABORTED, XR_RBC_UNWIND_END},
        {16, nothing}, /* the group is still open */
    };
    for (size_t n = 0; n < sizeof(refused) / sizeof(refused[0]); ++n) {
        make_cancelled_wait(&wait);
        wait.code[refused[n].at] = refused[n].word;
        reject_prepare(&wait.module, 0, NULL, 0);
    }
    /* A join cannot be cancelled, so it has no landing, whether that landing
     * would find the group open or already joined. */
    for (unsigned joined = 0; joined < 2; ++joined) {
        make_cancelled_wait(&wait);
        wait.code[8] = wait.code[9] = nothing;
        emit(wait.code, 10, XR_RBC_CANCEL_MARK, 0, 0, 0);
        CHECK(xr_rbc_jump(wait.code + 11, 11, WAIT_LANDING, WAIT_WORDS));
        if (joined) wait.code[16] = nothing;
        reject_prepare(&wait.module, 0, NULL, 0);
    }
    /* The group ends before the cancellation it was open under. */
    make_cancelled_wait(&wait);
    uint32_t join = wait.code[16];
    wait.code[16] = wait.code[WAIT_END];
    wait.code[WAIT_END] = join;
    reject_prepare(&wait.module, 0, NULL, 0);

    /* The same rules hold where the function owns nothing at all. */
    for (uint32_t op = XR_RBC_UNWIND_BEGIN; op <= XR_RBC_UNWIND_END; ++op) {
        uint32_t code[2];
        emit(code, 0, op, 0, 0, 0);
        emit(code, 1, XR_RBC_RET0, 0, 0, 0);
        XrRbcFunction plain = {.code=code, .code_count=2, .register_count=1, .unit_result=true, .may_cancel=true};
        XrRbcModule module = {.functions=&plain, .function_count=1};
        reject_prepare(&module, 0, NULL, 0);
        code[0] = nothing;
        uint64_t bits = 0;
        CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK);
    }

    /* A mark opens an edit or ends one. */
    for (uint32_t open = 0; open < 3; ++open) {
        uint32_t code[2];
        code[0] = XR_RBC_EDIT_MARK | (open << 8);
        emit(code, 1, XR_RBC_RET0, 0, 0, 0);
        XrRbcFunction plain = {.code=code, .code_count=2, .register_count=1, .unit_result=true};
        XrRbcModule module = {.functions=&plain, .function_count=1};
        uint64_t bits = 0;
        if (open > 1) reject_prepare(&module, 0, NULL, 0);
        else CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK);
    }
}

static void test_loop_task_group_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    uint32_t code[11];
    XrRbcRegisterKind kinds[] = {XR_RBC_TASK_GROUP, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW};
    fixture.functions[0] = (XrRbcFunction){.code=code, .code_count=11, .register_count=4,
        .register_kinds=kinds, .register_kind_count=4};
    immediate(code, 0, XR_RBC_LOADI, 2, 0);
    emit(code, 1, XR_RBC_SCOPE_BEGIN, 0, 0, 0);
    emit(code, 2, XR_RBC_MOV, 3, 2, 0);
    immediate(code, 3, XR_RBC_TASK_SPAWN, 1, 1);
    emit(code, 4, XR_RBC_SCOPE_MEMBER, 0, 1, 0);
    emit(code, 5, XR_RBC_TASK_RELEASE, 1, 0, 0);
    CHECK(xr_rbc_encode(code + 6, (XrRbcOperands){XR_RBC_ADDI, 2, 2, 0, 1}));
    immediate(code, 7, XR_RBC_LTI, 2, 3);
    CHECK(xr_rbc_jump(code + 8, 8, 2, 11));
    emit(code, 9, XR_RBC_SCOPE_JOIN, 0, 0, 0);
    emit(code, 10, XR_RBC_RET, 2, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 3);

    CHECK(xr_rbc_jump(code + 8, 8, 1, 11)); /* A backedge cannot overwrite its still-live group. */
    reject_prepare(&fixture.module, 0, NULL, 0);
    CHECK(xr_rbc_jump(code + 8, 8, 10, 11)); /* One branch would return without joining. */
    reject_prepare(&fixture.module, 0, NULL, 0);
}

static void test_unit_task_words(void) {
    TaskWordFixture fixture;
    make_task_words(&fixture, true);
    fixture.kinds[0] = XR_RBC_TASK_UNIT;
    fixture.functions[1].unit_result = true;
    emit(fixture.worker, 0, XR_RBC_RET0, 0, 0, 0);
    emit(fixture.code, 2, XR_RBC_TASK_AWAIT, 0, 0, 1);
    emit(fixture.code, 3, XR_RBC_TASK_AWAIT, 0, 0, 1);
    emit(fixture.code, 5, XR_RBC_RET0, 0, 0, 0);
    uint64_t bits = 0;
    CHECK(execute(&fixture.module, 0, NULL, 0, &bits) == XR_RBC_OK);
    emit(fixture.code, 3, XR_RBC_TASK_AWAIT, 1, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0); /* Unit cannot initialize a result register. */
    emit(fixture.code, 3, XR_RBC_TASK_AWAIT, 0, 0, 1);
    fixture.functions[1].unit_result = false;
    reject_prepare(&fixture.module, 0, NULL, 0); /* The worker must declare the handle's result. */
    fixture.functions[1].unit_result = true;
    emit(fixture.worker, 0, XR_RBC_RET, 0, 0, 0);
    reject_prepare(&fixture.module, 0, NULL, 0);
}

static void test_worker_wait_chain(void) {
    /* Each worker waits for the next one, then awaits the same result again.
     * Only the leaf is ready to return when the runnable queue first drains. */
    enum { depth = 64 };
    uint32_t code[depth][7] = {{0}};
    XrRbcFunction functions[depth] = {{0}};
    const XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_TASK_I64, XR_RBC_BITS, XR_RBC_CALL_WINDOW};
    for (uint32_t n = 0; n + 1 < depth; ++n) {
        emit(code[n], 0, XR_RBC_MOV, 3, 0, 0);
        immediate(code[n], 1, XR_RBC_TASK_SPAWN, 1, n + 1);
        emit(code[n], 2, XR_RBC_TASK_AWAIT, 2, 1, 0);
        emit(code[n], 3, XR_RBC_TASK_AWAIT, 2, 1, 0);
        emit(code[n], 4, XR_RBC_TASK_RELEASE, 1, 0, 0);
        emit(code[n], 5, XR_RBC_ADD, 0, 0, 2);
        emit(code[n], 6, XR_RBC_RET, 0, 0, 0);
        functions[n] = (XrRbcFunction){.code=code[n], .code_count=7, .parameter_count=1, .register_count=4,
            .register_kinds=kinds, .register_kind_count=4};
    }
    emit(code[depth - 1], 0, XR_RBC_RET, 0, 0, 0);
    functions[depth - 1] = (XrRbcFunction){.code=code[depth - 1], .code_count=1, .parameter_count=1, .register_count=1};
    XrRbcModule module = {.functions=functions, .function_count=depth};
    uint64_t argument = 1, result = 0;
    CHECK(execute(&module, 0, &argument, 1, &result) == XR_RBC_OK && result == depth);
}

static void test_encoding(void) {
    uint32_t word = 0;
    CHECK(sizeof(word) == 4 && sizeof(uint64_t) == 8);
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_ADD, 254, 253, 252, 0}));
    CHECK(word == (uint32_t) XR_RBC_ADD + (254u << 8) + (253u << 16) + (252u << 24));
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_LOADK, 254, 0, 0, UINT16_MAX}));
    CHECK((word >> 16) == UINT16_MAX);
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_LOADI, 0, 0, 0, INT16_MIN}));
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_LOADI, 0, 0, 0, INT16_MAX}));
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_FLEK, 254, 253, 255, 0}));
    CHECK((word >> 24) == 255);
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_JMP, 0, 0, 0, XR_RBC_JUMP_MIN}));
    CHECK(xr_rbc_encode(&word, (XrRbcOperands) {XR_RBC_JMP, 0, 0, 0, XR_RBC_JUMP_MAX}));
    XrRbcOperands rejected[] = {
        {XR_RBC_ADD, 256, 0, 0, 0},
        {XR_RBC_ADD, 0, 255, 0, 0},
        {XR_RBC_ADD, 0, 0, UINT32_MAX, 0},
        {XR_RBC_OP_COUNT, 0, 0, 0, 0},
        {XR_RBC_LOADK, 0, 0, 0, 65536},
        {XR_RBC_LOADK, 0, 0, 0, -1},
        {XR_RBC_LOADI, 0, 0, 0, 32768},
        {XR_RBC_LOADI, 0, 0, 0, -32769},
        {XR_RBC_JMP, 0, 0, 0, XR_RBC_JUMP_MAX + 1},
        {XR_RBC_JMP, 0, 0, 0, XR_RBC_JUMP_MIN - 1},
        {XR_RBC_RET0, 1, 0, 0, 0},
        {XR_RBC_SCOPE_BEGIN, 0, 0, 1, 0},
        {XR_RBC_SCOPE_JOIN, 0, 0, 1, 0},
        {XR_RBC_MOV, 0, 0, 1, 0},
        {XR_RBC_FLEK, 255, 0, 0, 0},
        {XR_RBC_FLEK, 0, 255, 0, 0},
        {XR_RBC_FLEK, 0, 0, 256, 0},
        {XR_RBC_FLEK, 0, 0, 0, 1},
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
        word = UINT32_C(0xdeadbeef);
        CHECK(!xr_rbc_encode(&word, rejected[i]));
        CHECK(word == UINT32_C(0xdeadbeef));
    }
    CHECK(!xr_rbc_encode(NULL, (XrRbcOperands) {XR_RBC_RET0, 0, 0, 0, 0}));
    CHECK(!xr_rbc_jump(&word, 0, 2, 2));
    CHECK(!xr_rbc_jump(&word, 2, 0, 2));
    CHECK(!xr_rbc_jump(&word, 0, SIZE_MAX - 1, SIZE_MAX));
    CHECK(!xr_rbc_jump(&word, SIZE_MAX - 1, 0, SIZE_MAX));
    CHECK(xr_rbc_jump(&word, 0, 8388608, 8388609));
    CHECK(xr_rbc_jump(&word, 8388607, 0, 8388608));
}

static uint64_t run_function(XrRbcFunction function, const uint64_t *args, size_t count) {
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    uint64_t result = UINT64_MAX;
    CHECK(execute(&module, 0, args, count, &result) == XR_RBC_OK);
    return result;
}

static void test_immediates(void) {
    static const struct { uint64_t input, expected; int64_t immediate; XrRbcOp op; } cases[] = {
        {INT64_MAX, UINT64_C(0x8000000000000000), 1, XR_RBC_ADDI},
        {UINT64_C(0x8000000000000000), INT64_MAX, 1, XR_RBC_SUBI},
        {0, UINT64_MAX, -1, XR_RBC_ADDI},
        {0, 1, -1, XR_RBC_SUBI},
        {0, UINT64_C(0xffffffffffffff80), -128, XR_RBC_ADDI},
        {0, 128, -128, XR_RBC_SUBI},
        {UINT64_MAX, 126, 127, XR_RBC_ADDI},
        {127, 0, 127, XR_RBC_SUBI},
        {UINT64_MAX, UINT64_MAX, 0, XR_RBC_ADDI},
        {INT64_MAX, UINT64_MAX - 1, 2, XR_RBC_MULI},
        {UINT64_MAX, 1, -1, XR_RBC_MULI},
        {UINT64_C(0x8000000000000000), 0, -128, XR_RBC_MULI},
        {15, 1, -7, XR_RBC_REMI},
        {UINT64_MAX - 14, UINT64_MAX, 7, XR_RBC_REMI},
        {UINT64_C(0x8000000000000000), 0, -1, XR_RBC_REMI},
        {UINT64_MAX, UINT64_MAX, -128, XR_RBC_REMI}
    };
    uint32_t code[6];
    for (size_t n = 0; n < sizeof(cases) / sizeof(*cases); ++n) {
        for (unsigned destination = 0; destination < 2; ++destination) {
            uint32_t slot = destination ? 254 : 0;
            CHECK(xr_rbc_encode(code, (XrRbcOperands){cases[n].op, slot, 0, 0, cases[n].immediate}));
            emit(code, 1, XR_RBC_RET, slot, 0, 0);
            XrRbcFunction f = {.code=code, .code_count=2, .register_count=255, .parameter_count=1};
            CHECK(run_function(f, &cases[n].input, 1) == cases[n].expected);
        }
    }
    const XrRbcOperands invalid[] = {
        {XR_RBC_ADDI, 0, 0, 0, 128}, {XR_RBC_SUBI, 0, 0, 0, -129},
        {XR_RBC_ADDI, 0, 255, 0, 1}, {XR_RBC_SUBI, 255, 0, 0, 1},
        {XR_RBC_ADDI, 0, 0, 1, 1}, {XR_RBC_LTI, 0, 1, 0, 1},
        {XR_RBC_EQI, 0, 0, 0, 32768}, {XR_RBC_GEI, 0, 0, 0, -32769},
        {XR_RBC_MULI, 0, 0, 0, 128}, {XR_RBC_REMI, 0, 0, 0, -129},
        {XR_RBC_MULI, 0, 255, 0, 1}, {XR_RBC_REMI, 0, 0, 1, 1}
    };
    for (size_t n = 0; n < sizeof(invalid) / sizeof(*invalid); ++n) {
        uint32_t sentinel = UINT32_C(0xdeadbeef);
        CHECK(!xr_rbc_encode(&sentinel, invalid[n]) && sentinel == UINT32_C(0xdeadbeef));
    }
    const int64_t values[] = {INT64_MIN, -32769, -32768, -1, 0, 1, 32767, 32768, INT64_MAX};
    const int64_t limits[] = {INT16_MIN, -1, 0, 1, INT16_MAX};
    for (unsigned op = XR_RBC_LTI; op <= XR_RBC_EQI; ++op) {
        for (size_t v = 0; v < sizeof(values) / sizeof(*values); ++v) {
            for (size_t k = 0; k < sizeof(limits) / sizeof(*limits); ++k) {
                immediate(code, 0, (XrRbcOp)op, 0, limits[k]);
                CHECK(xr_rbc_jump(code + 1, 1, 4, 6));
                immediate(code, 2, XR_RBC_LOADI, 0, 0); emit(code, 3, XR_RBC_RET, 0, 0, 0);
                immediate(code, 4, XR_RBC_LOADI, 0, 1); emit(code, 5, XR_RBC_RET, 0, 0, 0);
                bool expected = op == XR_RBC_LTI ? values[v] < limits[k] :
                    op == XR_RBC_LEI ? values[v] <= limits[k] :
                    op == XR_RBC_GTI ? values[v] > limits[k] :
                    op == XR_RBC_GEI ? values[v] >= limits[k] : values[v] == limits[k];
                uint64_t input = (uint64_t)values[v];
                XrRbcFunction f = {.code=code, .code_count=6, .register_count=1, .parameter_count=1};
                CHECK(run_function(f, &input, 1) == (uint64_t)expected);
            }
        }
    }
    uint32_t root = XR_RBC_RET0;
    XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_BITS};
    XrRbcFunction functions[] = {{.code=&root,.code_count=1,.register_count=1},
        {.code=code,.code_count=6,.register_count=2,.register_kinds=kinds,.register_kind_count=2}};
    XrRbcModule module = {.functions=functions,.function_count=2};
    for (unsigned op = XR_RBC_LTI; op <= XR_RBC_EQI; ++op) {
        immediate(code, 0, (XrRbcOp)op, 2, -1); reject_prepare(&module, 0, NULL, 0);
        immediate(code, 0, (XrRbcOp)op, 0, -1);
        emit(code, 1, XR_RBC_RET0, 0, 0, 0); reject_prepare(&module, 0, NULL, 0);
        CHECK(xr_rbc_jump(code + 1, 1, 4, 6));
        kinds[0] = XR_RBC_STRING; reject_prepare(&module, 0, NULL, 0); kinds[0] = XR_RBC_BITS;
    }
    CHECK(xr_rbc_encode(code, (XrRbcOperands){XR_RBC_ADDI, 1, 2, 0, -128}));
    reject_prepare(&module, 0, NULL, 0);
    CHECK(xr_rbc_encode(code, (XrRbcOperands){XR_RBC_SUBI, 1, 0, 0, 127}));
    kinds[0] = XR_RBC_STRING; reject_prepare(&module, 0, NULL, 0);
    const XrRbcOp arithmetic[] = {XR_RBC_MULI, XR_RBC_REMI};
    for (size_t n = 0; n < sizeof(arithmetic) / sizeof(*arithmetic); ++n) {
        CHECK(xr_rbc_encode(code, (XrRbcOperands){arithmetic[n], 1, 0, 0, -128}));
        reject_prepare(&module, 0, NULL, 0);
        kinds[0] = XR_RBC_BITS;
        CHECK(xr_rbc_encode(code, (XrRbcOperands){arithmetic[n], 1, 2, 0, 7}));
        reject_prepare(&module, 0, NULL, 0);
        kinds[0] = XR_RBC_STRING;
    }
}

static void test_lane_normalization(void) {
    static const struct { uint64_t input, expected; int64_t width; XrRbcOp op; } cases[] = {
        {300, 44, 8, XR_RBC_ZEXT},
        {UINT64_MAX, 255, 8, XR_RBC_ZEXT},
        {255, 255, 8, XR_RBC_ZEXT},
        {UINT64_C(0x12345678), 0x5678, 16, XR_RBC_ZEXT},
        {UINT64_MAX, UINT32_MAX, 32, XR_RBC_ZEXT},
        {128, UINT64_MAX - 127, 8, XR_RBC_SEXT},
        {127, 127, 8, XR_RBC_SEXT},
        {384, UINT64_MAX - 127, 8, XR_RBC_SEXT},
        {UINT64_MAX, UINT64_MAX, 8, XR_RBC_SEXT},
        {0x8000, UINT64_MAX - 0x7fff, 16, XR_RBC_SEXT},
        {UINT64_C(0x180000000), UINT64_C(0xffffffff80000000), 32, XR_RBC_SEXT},
        {UINT64_C(0x7fffffff), 0x7fffffff, 32, XR_RBC_SEXT}
    };
    uint32_t code[2];
    for (size_t n = 0; n < sizeof(cases) / sizeof(*cases); ++n) {
        for (unsigned destination = 0; destination < 2; ++destination) {
            uint32_t slot = destination ? 254 : 0;
            CHECK(xr_rbc_encode(code, (XrRbcOperands){cases[n].op, slot, 0, 0, cases[n].width}));
            emit(code, 1, XR_RBC_RET, slot, 0, 0);
            XrRbcFunction f = {.code=code, .code_count=2, .register_count=255, .parameter_count=1};
            CHECK(run_function(f, &cases[n].input, 1) == cases[n].expected);
        }
    }
    // The width field is an immediate; only the three narrow lanes are admitted.
    uint32_t root = XR_RBC_RET0;
    XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_BITS};
    XrRbcFunction functions[] = {{.code=&root,.code_count=1,.register_count=1},
        {.code=code,.code_count=2,.register_count=2,.register_kinds=kinds,.register_kind_count=2}};
    XrRbcModule module = {.functions=functions,.function_count=2};
    const XrRbcOp ops[] = {XR_RBC_ZEXT, XR_RBC_SEXT};
    const int64_t widths[] = {0, 1, 7, 9, 24, 64, -8, 127};
    emit(code, 1, XR_RBC_RET0, 0, 0, 0);
    for (size_t o = 0; o < sizeof(ops) / sizeof(*ops); ++o) {
        for (size_t w = 0; w < sizeof(widths) / sizeof(*widths); ++w) {
            CHECK(xr_rbc_encode(code, (XrRbcOperands){ops[o], 1, 0, 0, widths[w]}));
            reject_prepare(&module, 0, NULL, 0);
        }
        CHECK(xr_rbc_encode(code, (XrRbcOperands){ops[o], 2, 0, 0, 8}));
        reject_prepare(&module, 0, NULL, 0);
        CHECK(xr_rbc_encode(code, (XrRbcOperands){ops[o], 0, 2, 0, 8}));
        reject_prepare(&module, 0, NULL, 0);
        CHECK(xr_rbc_encode(code, (XrRbcOperands){ops[o], 1, 0, 0, 8}));
        kinds[0] = XR_RBC_STRING; reject_prepare(&module, 0, NULL, 0); kinds[0] = XR_RBC_BITS;
        uint32_t sentinel = UINT32_C(0xdeadbeef);
        CHECK(!xr_rbc_encode(&sentinel, (XrRbcOperands){ops[o], 0, 0, 1, 8}) &&
            sentinel == UINT32_C(0xdeadbeef));
        CHECK(!xr_rbc_encode(&sentinel, (XrRbcOperands){ops[o], 0, 0, 0, 128}) &&
            sentinel == UINT32_C(0xdeadbeef));
    }
}

/* A caller passes 64 window arguments and three outgoing spill arguments.
 * The callee sums its spill parameters and the two window ends. */
enum { SPILL_CALL_WINDOW = XR_RBC_REGISTER_PARAMETER_MAX, SPILL_CALL_ROOT = SPILL_CALL_WINDOW + 8 };
typedef struct SpillCall {
    uint32_t root[SPILL_CALL_ROOT], callee[8];
    XrRbcRegisterKind callee_kinds[SPILL_CALL_WINDOW + 2];
    XrRbcFunction functions[2];
    XrRbcModule module;
} SpillCall;

static void spill_call_init(SpillCall *s, uint32_t references) {
    for (uint32_t k = 0; k < SPILL_CALL_WINDOW; ++k)
        immediate(s->root, k, XR_RBC_LOADI, 2 + k, k + 1);
    for (uint32_t j = 0; j < 3; ++j) {
        immediate(s->root, SPILL_CALL_WINDOW + j * 2, XR_RBC_LOADI, 0, (j + 1) * 100);
        immediate(s->root, SPILL_CALL_WINDOW + j * 2 + 1, XR_RBC_SPILL_ARG, 0, j);
    }
    immediate(s->root, SPILL_CALL_WINDOW + 6, XR_RBC_CALL, 1, 1);
    emit(s->root, SPILL_CALL_WINDOW + 7, XR_RBC_RET, 1, 0, 0);
    uint32_t window = SPILL_CALL_WINDOW;
    immediate(s->callee, 0, XR_RBC_RELOAD, window, references);
    immediate(s->callee, 1, XR_RBC_RELOAD, window + 1, references + 1);
    emit(s->callee, 2, XR_RBC_ADD, window, window, window + 1);
    immediate(s->callee, 3, XR_RBC_RELOAD, window + 1, references + 2);
    emit(s->callee, 4, XR_RBC_ADD, window, window, window + 1);
    emit(s->callee, 5, XR_RBC_ADD, window, window, 0);
    emit(s->callee, 6, XR_RBC_ADD, window, window, window - 1);
    emit(s->callee, 7, XR_RBC_RET, window, 0, 0);
    s->functions[0] = (XrRbcFunction){.code=s->root, .code_count=SPILL_CALL_ROOT,
        .register_count=SPILL_CALL_WINDOW + 2};
    // A reference prefix makes the callee managed, so it declares its registers.
    for (uint32_t r = 0; r < SPILL_CALL_WINDOW + 2; ++r) s->callee_kinds[r] = XR_RBC_BITS;
    s->functions[1] = (XrRbcFunction){.code=s->callee, .code_count=8,
        .register_count=SPILL_CALL_WINDOW + 2, .parameter_count=SPILL_CALL_WINDOW,
        .spill_count=references + 3, .reference_spill_count=references, .spill_parameter_count=3,
        .register_kinds=s->callee_kinds, .register_kind_count=SPILL_CALL_WINDOW + 2};
    s->module = (XrRbcModule){.functions=s->functions, .function_count=2};
}

static void test_spill_parameters(void) {
    // A reference prefix ahead of the spill parameters must be cleared, not
    // overwritten by the arguments CALL moves past it.
    for (uint32_t references = 0; references < 3; ++references) {
        SpillCall s;
        spill_call_init(&s, references);
        uint64_t result = 0;
        CHECK(execute(&s.module, 0, NULL, 0, &result) == XR_RBC_OK);
        CHECK(result == 100 + 200 + 300 + 1 + SPILL_CALL_WINDOW);
    }
    SpillCall s;
    spill_call_init(&s, 1);
    const size_t first = SPILL_CALL_WINDOW + 1, call = SPILL_CALL_WINDOW + 6;
    // Spill arguments run in order from zero and end at the matching CALL.
    immediate(s.root, first, XR_RBC_SPILL_ARG, 0, 1); reject_prepare(&s.module, 0, NULL, 0);
    immediate(s.root, first, XR_RBC_SPILL_ARG, 0, 0);
    s.root[first + 4] = s.root[first + 3]; reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    emit(s.root, first + 1, XR_RBC_ADD, 0, 0, 0); reject_prepare(&s.module, 0, NULL, 0);
    // A run admits no SPILL, even one whose value a RELOAD restores at once.
    spill_call_init(&s, 1);
    s.functions[0].spill_count = 1;
    immediate(s.root, first + 1, XR_RBC_SPILL, 0, 0);
    immediate(s.root, first + 2, XR_RBC_RELOAD, 0, 0);
    immediate(s.root, first + 3, XR_RBC_SPILL_ARG, 0, 1);
    immediate(s.root, first + 4, XR_RBC_SPILL_ARG, 0, 2);
    reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    emit(s.root, call, XR_RBC_RET, 1, 0, 0); reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    s.functions[1].spill_parameter_count = 2; reject_prepare(&s.module, 0, NULL, 0);
    s.functions[1].spill_parameter_count = 4; reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    // A run cannot cross a block boundary: a jump into it skips arguments.
    CHECK(xr_rbc_jump(s.root + first + 1, first + 1, first + 2, SPILL_CALL_ROOT));
    reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    s.functions[1].parameter_count = SPILL_CALL_WINDOW - 1; reject_prepare(&s.module, 0, NULL, 0);
    spill_call_init(&s, 1);
    s.functions[1].callable = 1; reject_prepare(&s.module, 0, NULL, 0);
    // The host passes an entry's arguments past the window as spill parameters.
    spill_call_init(&s, 1);
    uint64_t arguments[SPILL_CALL_WINDOW + 3] = {0};
    arguments[0] = 5; arguments[SPILL_CALL_WINDOW - 1] = 7;
    arguments[SPILL_CALL_WINDOW] = 10; arguments[SPILL_CALL_WINDOW + 1] = 20; arguments[SPILL_CALL_WINDOW + 2] = 30;
    uint64_t entered = 0;
    CHECK(execute(&s.module, 1, arguments, SPILL_CALL_WINDOW + 3, &entered) == XR_RBC_OK && entered == 72);
    reject_prepare(&s.module, 1, arguments, SPILL_CALL_WINDOW);
    // A spill argument reads initialized scalar bits. With a spill bank the
    // caller's registers start empty, so the unwritten window base is refused.
    spill_call_init(&s, 1);
    XrRbcRegisterKind kinds[SPILL_CALL_WINDOW + 2];
    for (uint32_t r = 0; r < SPILL_CALL_WINDOW + 2; ++r) kinds[r] = r < 1 ? XR_RBC_BITS : XR_RBC_CALL_WINDOW;
    s.functions[0].register_kinds = kinds; s.functions[0].register_kind_count = SPILL_CALL_WINDOW + 2;
    s.functions[0].spill_count = 1;
    uint64_t result = 0;
    CHECK(execute(&s.module, 0, NULL, 0, &result) == XR_RBC_OK && result == 665);
    immediate(s.root, first, XR_RBC_SPILL_ARG, 1, 0);
    reject_prepare(&s.module, 0, NULL, 0);
    uint32_t sentinel = UINT32_C(0xdeadbeef);
    CHECK(!xr_rbc_encode(&sentinel, (XrRbcOperands){XR_RBC_SPILL_ARG, 0, 0, 0, XR_RBC_SPILL_COUNT_MAX}) &&
        sentinel == UINT32_C(0xdeadbeef));
}

static void test_f64_negation(void) {
    static const uint64_t vectors[][2] = {
#define XR_FNEG(input, expected) {UINT64_C(0x##input),UINT64_C(0x##expected)},
#include "f64_negate_vectors.def"
#undef XR_FNEG
    };
    uint32_t code[4];
    emit(code,0,XR_RBC_FNEG,254,0,0); emit(code,1,XR_RBC_RET,254,0,0);
    XrRbcFunction f = {.code=code,.code_count=2,.register_count=255,.parameter_count=1};
    for (unsigned i=0;i<sizeof(vectors)/sizeof(*vectors);++i)
        CHECK(float_runtime_equal(run_function(f,&vectors[i][0],1), vectors[i][1]));
    // The result may reuse the operand or a typed scalar spill home.
    emit(code,0,XR_RBC_FNEG,0,0,0); immediate(code,1,XR_RBC_SPILL,0,0);
    immediate(code,2,XR_RBC_RELOAD,1,0); emit(code,3,XR_RBC_RET,1,0,0);
    f.code_count=4; f.register_count=2; f.spill_count=1;
    for (unsigned i=0;i<sizeof(vectors)/sizeof(*vectors);++i)
        CHECK(float_runtime_equal(run_function(f,&vectors[i][0],1), vectors[i][1]));
    f.spill_count=0; f.code_count=2;
    emit(code,1,XR_RBC_RET,0,0,0);
    XrRbcModule module = {.functions=&f,.function_count=1};
    uint64_t argument = 0;
    const uint32_t invalid[] = {XR_RBC_FNEG | (1u<<24),
        XR_RBC_FNEG | (2u<<8),XR_RBC_FNEG | (2u<<16),
        XR_RBC_FNEG | (255u<<8),XR_RBC_FNEG | (255u<<16)};
    for (unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        code[0]=invalid[i]; reject_prepare(&module,0,&argument,1);
    }
    uint32_t sentinel = UINT32_C(0xdeadbeef);
    const XrRbcOperands bad[] = {{XR_RBC_FNEG,255,0,0,0},{XR_RBC_FNEG,0,255,0,0},
        {XR_RBC_FNEG,0,0,1,0},{XR_RBC_FNEG,0,0,0,1}};
    for (unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        CHECK(!xr_rbc_encode(&sentinel,bad[i]) && sentinel==UINT32_C(0xdeadbeef));
    }
    // Invalid reference use in an unreachable callee rejects the entire module
    // before an execution or any guest effect can be published.
    uint32_t root = XR_RBC_RET0;
    XrRbcFunction functions[2] = {{.code=&root,.code_count=1,.register_count=1},f};
    XrRbcRegisterKind kinds[] = {XR_RBC_BITS,XR_RBC_BITS};
    functions[1].register_kinds=kinds; functions[1].register_kind_count=2;
    emit(code,0,XR_RBC_FNEG,1,0,0); emit(code,1,XR_RBC_RET,1,0,0);
    module.functions=functions; module.function_count=2;
    for (unsigned position=0;position<2;++position) {
        for (unsigned kind=XR_RBC_STRING;kind<=XR_RBC_STRING_CELL;++kind) {
            kinds[position]=(XrRbcRegisterKind)kind;
            reject_prepare(&module,0,NULL,0);
            kinds[position]=XR_RBC_BITS;
        }
    }

}

static void test_f32_widening(void) {
    static const uint64_t vectors[][2] = {
#define XR_WIDEN(input, expected) {UINT64_C(0x##input),UINT64_C(0x##expected)},
#include "f32_widen_vectors.def"
#undef XR_WIDEN
    };
    uint32_t code[4];
    emit(code,0,XR_RBC_F32_TO_F64,0,0,0);
    immediate(code,1,XR_RBC_SPILL,0,0);
    immediate(code,2,XR_RBC_RELOAD,1,0);
    emit(code,3,XR_RBC_RET,1,0,0);
    XrRbcFunction f = {.code=code,.code_count=4,.register_count=2,.parameter_count=1,.spill_count=1};
    for (size_t i=0;i<sizeof(vectors)/sizeof(*vectors);++i)
        CHECK(run_function(f,&vectors[i][0],1)==vectors[i][1]);
    XrRbcRegisterKind kinds[] = {XR_RBC_BITS,XR_RBC_BITS};
    f.code_count=2; f.spill_count=0; f.register_kinds=kinds; f.register_kind_count=2;
    XrRbcModule module = {.functions=&f,.function_count=1};
    emit(code,0,XR_RBC_F32_TO_F64,1,0,0); emit(code,1,XR_RBC_RET,1,0,0);
    uint64_t argument = 0;
    for (unsigned position=0;position<2;++position) {
        kinds[position]=XR_RBC_STRING;
        reject_prepare(&module,0,&argument,1);
        kinds[position]=XR_RBC_BITS;
    }
    code[0] |= 1u << 24;
    reject_prepare(&module,0,&argument,1);
}

static void test_f64_family(void) {
    const XrRbcOp arithmetic[]={XR_RBC_FADD,XR_RBC_FSUB,XR_RBC_FMUL,XR_RBC_FDIV};
    const XrRbcOp arithmetic32[]={XR_RBC_F32_ADD,XR_RBC_F32_SUB,XR_RBC_F32_MUL,XR_RBC_F32_DIV};
    const XrRbcOp comparisons[]={XR_RBC_FEQ,XR_RBC_FNE,XR_RBC_FLT,XR_RBC_FLE,XR_RBC_FGT,XR_RBC_FGE};
    const int modes[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};
    fenv_t original;CHECK(fegetenv(&original)==0);
#if defined(XR_ARCH_X86_64)
    unsigned original_control=_mm_getcsr();const unsigned controls=4;
#define KERNEL_FLOAT_ENV() (fetestexcept(FE_ALL_EXCEPT)==flags && fegetround()==modes[m] && _mm_getcsr()==control)
#else
    const unsigned controls=1;
#define KERNEL_FLOAT_ENV() (fetestexcept(FE_ALL_EXCEPT)==flags && fegetround()==modes[m])
#endif
    /* Integer CTFE retains its exact results and complete environment isolation. */
    for(unsigned m=0;m<4;++m)for(unsigned c=0;c<controls;++c) {
        CHECK(fesetround(modes[m])==0 && feclearexcept(FE_ALL_EXCEPT)==0 && feraiseexcept(FE_INEXACT)==0);
#if defined(XR_ARCH_X86_64)
        unsigned mask=(1u<<6)|(1u<<15);
        _mm_setcsr((_mm_getcsr()&~mask)|((c&1u)<<6)|(((c>>1)&1u)<<15));
        unsigned control=_mm_getcsr();
#endif
        int flags=fetestexcept(FE_ALL_EXCEPT);unsigned kernel_rows=0;
        for(unsigned i=0;i<sizeof(float_arithmetic_witnesses)/sizeof(*float_arithmetic_witnesses);++i) {
            uint64_t result=0;
            XrXirNumericStatus status=xr_xir_float_arithmetic(float_arithmetic_witnesses[i].width,
                float_arithmetic_witnesses[i].operation,float_arithmetic_witnesses[i].left,
                float_arithmetic_witnesses[i].right,&result);
            CHECK(KERNEL_FLOAT_ENV());CHECK(status==XR_XIR_NUMERIC_OK && result==float_arithmetic_witnesses[i].expected);
            ++kernel_rows;
        }
        CHECK(kernel_rows==6432);
    }
#undef KERNEL_FLOAT_ENV
    /* Hardware execution requires nearest-even rounding and gradual underflow.
     * Exception status flags and arithmetic NaN payloads may change. */
    CHECK(fesetround(FE_TONEAREST)==0 && feclearexcept(FE_ALL_EXCEPT)==0);
#if defined(XR_ARCH_X86_64)
    _mm_setcsr(_mm_getcsr()&~((1u<<6)|(1u<<15)));
    unsigned runtime_control=_mm_getcsr();
#define RUNTIME_FLOAT_ENV() (fegetround()==FE_TONEAREST && (_mm_getcsr()&~0x3fu)==(runtime_control&~0x3fu))
#else
#define RUNTIME_FLOAT_ENV() (fegetround()==FE_TONEAREST)
#endif
    unsigned raw_rows=0,raw_rows32=0;
    for(unsigned i=0;i<sizeof(float_arithmetic_witnesses)/sizeof(*float_arithmetic_witnesses);++i) {
        bool single=float_arithmetic_witnesses[i].width==32;
        const XrRbcOp *ops=single?arithmetic32:arithmetic;
        uint64_t args[]={float_arithmetic_witnesses[i].left,float_arithmetic_witnesses[i].right};
        for(unsigned destination=0;destination<3;++destination) {
            uint32_t code[2];emit(code,0,ops[float_arithmetic_witnesses[i].operation],destination,0,1);
            emit(code,1,XR_RBC_RET,destination,0,0);
            XrRbcFunction f={.code=code,.code_count=2,.register_count=3,.parameter_count=2};
            uint64_t actual=run_function(f,args,2);
            CHECK(single?actual==float_arithmetic_witnesses[i].expected:
                float_runtime_equal(actual,float_arithmetic_witnesses[i].expected));
            CHECK(RUNTIME_FLOAT_ENV());
        }
        if(single)++raw_rows32;else ++raw_rows;
    }
    CHECK(raw_rows==3216 && raw_rows32==3216);
    for(unsigned a=0;a<26;++a)for(unsigned b=0;b<26;++b)for(unsigned p=0;p<6;++p) {
        uint64_t args[]={float_order_witnesses[a].bits,float_order_witnesses[b].bits};
        for(unsigned destination=0;destination<3;++destination) {
            uint32_t code[2];emit(code,0,comparisons[p],destination,0,1);emit(code,1,XR_RBC_RET,destination,0,0);
            XrRbcFunction f={.code=code,.code_count=2,.register_count=3,.parameter_count=2};
            CHECK(run_function(f,args,2)==((float_relation_mask(a,b)>>p)&1u));
            CHECK(RUNTIME_FLOAT_ENV());
            uint32_t branch[8];
            emit(branch,0,comparisons[p],destination,0,1);
            CHECK(xr_rbc_encode(&branch[1],(XrRbcOperands){XR_RBC_EQI,destination,0,0,0}));
            CHECK(xr_rbc_jump(&branch[2],2,5,8));
            CHECK(xr_rbc_encode(&branch[3],(XrRbcOperands){XR_RBC_LOADI,3,0,0,17}));
            CHECK(xr_rbc_jump(&branch[4],4,6,8));
            CHECK(xr_rbc_encode(&branch[5],(XrRbcOperands){XR_RBC_LOADI,3,0,0,23}));
            emit(branch,6,XR_RBC_ADD,3,3,destination);
            emit(branch,7,XR_RBC_RET,3,0,0);
            f=(XrRbcFunction){.code=branch,.code_count=8,.register_count=4,.parameter_count=2};
            CHECK(run_function(f,args,2)==(((float_relation_mask(a,b)>>p)&1u)?18u:23u));
            CHECK(RUNTIME_FLOAT_ENV());
            CHECK(xr_rbc_encode(&branch[1],(XrRbcOperands){XR_RBC_EQI,destination,0,0,1}));
            CHECK(run_function(f,args,2)==(((float_relation_mask(a,b)>>p)&1u)?24u:17u));
            CHECK(RUNTIME_FLOAT_ENV());
        }
    }
#undef RUNTIME_FLOAT_ENV
    CHECK(fesetenv(&original)==0);
#if defined(XR_ARCH_X86_64)
    _mm_setcsr(original_control);
#endif
}

static void test_float_kinds_and_spills(void) {
    const XrRbcOp ops[]={XR_RBC_FADD,XR_RBC_FSUB,XR_RBC_FMUL,XR_RBC_FDIV,
        XR_RBC_F32_ADD,XR_RBC_F32_SUB,XR_RBC_F32_MUL,XR_RBC_F32_DIV,
        XR_RBC_F32_EQ,XR_RBC_F32_NE,XR_RBC_F32_LT,XR_RBC_F32_LE,
        XR_RBC_FEQ,XR_RBC_FNE,XR_RBC_FLT,XR_RBC_FLE,XR_RBC_FGT,XR_RBC_FGE};
    uint32_t code[4],root=XR_RBC_RET0;emit(code,1,XR_RBC_RET,2,0,0);
    XrRbcRegisterKind kinds[]={XR_RBC_BITS,XR_RBC_BITS,XR_RBC_BITS};
    XrRbcFunction functions[2]={{.code=&root,.code_count=1,.register_count=1},
        {.code=code,.code_count=2,.register_count=3,.parameter_count=2,
         .register_kinds=kinds,.register_kind_count=3}};
    XrRbcModule module={.functions=functions,.function_count=2};
    for(unsigned op=0;op<sizeof(ops)/sizeof(*ops);++op) {
        emit(code,0,ops[op],2,0,1);
        for(unsigned position=0;position<3;++position) {
            for(unsigned kind=XR_RBC_STRING;kind<=XR_RBC_STRING_CELL;++kind) {
                kinds[position]=(XrRbcRegisterKind)kind;reject_prepare(&module,0,NULL,0);kinds[position]=XR_RBC_BITS;
            }
            uint32_t original=code[0];code[0]=(original & ~(255u<<(8*(position+1)))) | (3u<<(8*(position+1)));
            reject_prepare(&module,0,NULL,0);code[0]=original;
            uint32_t sentinel=UINT32_C(0xdeadbeef);XrRbcOperands bad={ops[op],2,0,1,0};
            if(position==0)bad.a=255;else if(position==1)bad.b=255;else bad.c=255;
            CHECK(!xr_rbc_encode(&sentinel,bad) && sentinel==UINT32_C(0xdeadbeef));
        }
    }
    uint64_t args[]={UINT64_C(0x3ff0000000000000),UINT64_C(0x4000000000000000)},result=0;
    immediate(code,0,XR_RBC_SPILL,0,1);immediate(code,1,XR_RBC_RELOAD,0,1);
    emit(code,2,XR_RBC_FADD,2,0,1);emit(code,3,XR_RBC_RET,2,0,0);
    XrRbcFunction f={.code=code,.code_count=4,.register_count=3,.parameter_count=2,
        .register_kinds=kinds,.register_kind_count=3,.spill_count=2,.reference_spill_count=1};
    module=(XrRbcModule){.functions=&f,.function_count=1};
    CHECK(execute(&module,0,args,2,&result)==XR_RBC_OK && result==UINT64_C(0x4008000000000000));
    immediate(code,0,XR_RBC_SPILL,0,0);reject_prepare(&module,0,args,2);
    immediate(code,0,XR_RBC_SPILL,0,1);immediate(code,1,XR_RBC_RELOAD,0,0);reject_prepare(&module,0,args,2);

}

static void test_float_constant_comparison(void) {
    uint64_t constants[256] = {0};
    uint32_t code[8];
    XrRbcFunction function = {.code = code, .code_count = 2,
        .constants = constants, .constant_count = 256,
        .register_count = 3, .parameter_count = 1};
    for (unsigned left = 0; left < 26; ++left) {
        for (unsigned right = 0; right < 26; ++right) {
            for (unsigned index = 0; index <= 255; index += 255) {
                constants[index] = float_order_witnesses[right].bits;
                uint64_t argument = float_order_witnesses[left].bits;
                uint64_t expected = (float_relation_mask(left, right) >> 3) & 1u;
                // The destination may overwrite the input. The constant field
                // remains valid even when it exceeds every register index.
                for (unsigned destination = 0; destination < 2; ++destination) {
                    emit(code, 0, XR_RBC_FLEK, destination, 0, index);
                    emit(code, 1, XR_RBC_RET, destination, 0, 0);
                    function.code_count = 2;
                    CHECK(run_function(function, &argument, 1) == expected);
                    immediate(code, 1, XR_RBC_EQI, destination, 0);
                    CHECK(xr_rbc_jump(code + 2, 2, 5, 8));
                    immediate(code, 3, XR_RBC_LOADI, 2, 17);
                    CHECK(xr_rbc_jump(code + 4, 4, 6, 8));
                    immediate(code, 5, XR_RBC_LOADI, 2, 23);
                    emit(code, 6, XR_RBC_ADD, 2, 2, destination);
                    emit(code, 7, XR_RBC_RET, 2, 0, 0);
                    function.code_count = 8;
                    CHECK(run_function(function, &argument, 1) == (expected ? 18u : 23u));
                }
            }
        }
    }
    emit(code, 0, XR_RBC_FLEK, 1, 0, 255);
    emit(code, 1, XR_RBC_RET, 1, 0, 0);
    function.code_count = 2;
    function.parameter_count = 0;
    constants[255] = 0;
    // Entry clearing treats B as the only read, including a read before write.
    CHECK(run_function(function, NULL, 0) == 1);
    uint32_t root = XR_RBC_RET0;
    XrRbcFunction functions[] = {{.code = &root, .code_count = 1, .register_count = 1}, function};
    XrRbcModule module = {.functions = functions, .function_count = 2};
    functions[1].constant_count = 255;
    reject_prepare(&module, 0, NULL, 0);
    functions[1].constant_count = 256;
    emit(code, 0, XR_RBC_FLEK, 3, 0, 255);
    reject_prepare(&module, 0, NULL, 0);
    emit(code, 0, XR_RBC_FLEK, 1, 3, 255);
    reject_prepare(&module, 0, NULL, 0);
    XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_BITS, XR_RBC_BITS};
    functions[1].register_kinds = kinds;
    functions[1].register_kind_count = 3;
    emit(code, 0, XR_RBC_FLEK, 1, 0, 255);
    for (unsigned slot = 0; slot < 2; ++slot) {
        for (unsigned kind = XR_RBC_STRING; kind <= XR_RBC_STRING_CELL; ++kind) {
            kinds[slot] = (XrRbcRegisterKind)kind;
            reject_prepare(&module, 0, NULL, 0);
            kinds[slot] = XR_RBC_BITS;
        }
    }
}

static void test_workloads(bool timing) {
    uint32_t fib_code[13], loop_code[10], countdown_code[11];
    XrRbcFunction fib = make_fib(fib_code), loop = make_loop(loop_code);
    const uint64_t inputs[] = {0, 1, 2, 10, 20, 32};
    const uint64_t expected[] = {0, 1, 1, 55, 6765, 2178309};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        clock_t start = clock();
        CHECK(run_function(fib, inputs + i, 1) == expected[i]);
        if (timing && inputs[i] == 32)
            printf("fib(32),%s,%.3f ms (coarse)\n", xr_rbc_dispatch_name(),
                   (double) (clock() - start) * 1000.0 / CLOCKS_PER_SEC);
    }
    uint64_t count = 1000000;
    CHECK(run_function(loop, &count, 1) == UINT64_C(499999500000));
    count = 0;
    CHECK(run_function(loop, &count, 1) == 0);
    count = 10000;
    CHECK(run_function(make_countdown(countdown_code), &count, 1) == count);
}

static void test_arithmetic(void) {
    const struct {
        XrRbcOp op;
        uint64_t lhs, rhs, result;
    } cases[] = {
        {XR_RBC_ADD, INT64_MAX, 1, (uint64_t) INT64_MIN},
        {XR_RBC_SUB, (uint64_t) INT64_MIN, 1, INT64_MAX},
        {XR_RBC_MUL, UINT64_MAX, 2, UINT64_MAX - 1},
        {XR_RBC_DIV, (uint64_t) INT64_MIN, UINT64_MAX, (uint64_t) INT64_MIN},
        {XR_RBC_REM, (uint64_t) INT64_MIN, UINT64_MAX, 0},
        {XR_RBC_DIV, (uint64_t) -17, 5, (uint64_t) -3},
        {XR_RBC_REM, (uint64_t) -17, 5, (uint64_t) -2},
        {XR_RBC_AND, 0xf0, 0x3c, 0x30},
        {XR_RBC_OR, 0xf0, 0x3c, 0xfc},
        {XR_RBC_XOR, 0xf0, 0x3c, 0xcc},
        {XR_RBC_SHL, UINT64_MAX, 65, UINT64_MAX - 1},
        {XR_RBC_SHR, UINT64_C(0x8000000000000000), 63, UINT64_MAX},
        {XR_RBC_SHR, UINT64_MAX, 64, UINT64_MAX},
        {XR_RBC_USHR, UINT64_MAX, 63, 1},
        {XR_RBC_USHR, UINT64_MAX, 64, UINT64_MAX},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t code[2];
        uint64_t args[2] = {cases[i].lhs, cases[i].rhs};
        emit(code, 0, cases[i].op, 0, 0, 1);
        emit(code, 1, XR_RBC_RET, 0, 0, 0);
        CHECK(run_function((XrRbcFunction) {code, 2, NULL, 0, 2, 2, NULL, 0, 0}, args, 2) == cases[i].result);
    }
    uint32_t code[2];
    uint64_t arg = (uint64_t) INT64_MIN;
    emit(code, 0, XR_RBC_NEG, 0, 0, 0);
    emit(code, 1, XR_RBC_RET, 0, 0, 0);
    CHECK(run_function((XrRbcFunction) {code, 2, NULL, 0, 1, 1, NULL, 0, 0}, &arg, 1) == arg);
    immediate(code, 0, XR_RBC_LOADI, 0, INT16_MIN);
    CHECK(run_function((XrRbcFunction) {code, 2, NULL, 0, 1, 0, NULL, 0, 0}, NULL, 0) == (uint64_t) INT16_MIN);
}

static void test_branches(void) {
    for (int operation = XR_RBC_LT; operation <= XR_RBC_EQ; ++operation) {
        for (int64_t lhs = -1; lhs <= 1; ++lhs) {
            uint32_t code[6];
            uint64_t args[2] = {(uint64_t) lhs, 0};
            emit(code, 0, (XrRbcOp) operation, 0, 1, 0);
            CHECK(xr_rbc_jump(code + 1, 1, 4, 6));
            immediate(code, 2, XR_RBC_LOADI, 0, 0);
            emit(code, 3, XR_RBC_RET, 0, 0, 0);
            immediate(code, 4, XR_RBC_LOADI, 0, 1);
            emit(code, 5, XR_RBC_RET, 0, 0, 0);
            bool expected = operation == XR_RBC_LT   ? lhs < 0
                            : operation == XR_RBC_LE ? lhs <= 0
                                                     : lhs == 0;
            CHECK(run_function((XrRbcFunction) {code, 6, NULL, 0, 2, 2, NULL, 0, 0}, args, 2) ==
                  (uint64_t) expected);
        }
    }
}

static void test_call_windows(void) {
    uint32_t caller[7], callee[3];
    // A multi-argument call overlaps only the caller's two top slots.
    immediate(caller, 0, XR_RBC_LOADI, 0, 1000);
    immediate(caller, 1, XR_RBC_LOADI, 2, 17);
    immediate(caller, 2, XR_RBC_LOADI, 3, 25);
    immediate(caller, 3, XR_RBC_CALL, 1, 1);
    emit(caller, 4, XR_RBC_ADD, 0, 0, 1);
    emit(caller, 5, XR_RBC_RET, 0, 0, 0);
    emit(caller, 6, XR_RBC_RET0, 0, 0, 0);
    emit(callee, 0, XR_RBC_ADD, 2, 0, 1);
    immediate(callee, 1, XR_RBC_LOADI, 254, -10);
    emit(callee, 2, XR_RBC_RET, 2, 0, 0);
    XrRbcFunction functions[] = {{caller, 7, NULL, 0, 4, 0, NULL, 0, 0}, {callee, 3, NULL, 0, 255, 2, NULL, 0, 0}};
    XrRbcModule module = {functions, 2, NULL, 0, NULL, 0};
    uint64_t result = 0;
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && result == 1042);
    // Zero arguments place the callee just beyond the last caller register.
    functions[0].register_count = 2;
    functions[1].parameter_count = 0;
    immediate(caller, 1, XR_RBC_CALL, 1, 1);
    emit(caller, 2, XR_RBC_ADD, 0, 0, 1);
    emit(caller, 3, XR_RBC_RET, 0, 0, 0);
    immediate(callee, 0, XR_RBC_LOADI, 254, 42);
    emit(callee, 1, XR_RBC_RET, 254, 0, 0);
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && result == 1042);
}

static void test_frame_constant_pools(void) {
    uint32_t outer[6], middle[6], leaf[2];
    for (unsigned f = 0; f < 2; ++f) {
        uint32_t *code = f ? middle : outer;
        uint32_t destination = f ? 254 : 2;
        immediate(code, 0, XR_RBC_LOADK, 0, 0);
        immediate(code, 1, XR_RBC_CALL, destination, f + 1);
        immediate(code, 2, XR_RBC_LOADK, 1, 0);
        emit(code, 3, XR_RBC_ADD, 0, 0, destination);
        emit(code, 4, XR_RBC_ADD, 0, 0, 1);
        emit(code, 5, XR_RBC_RET, 0, 0, 0);
    }
    immediate(leaf, 0, XR_RBC_LOADK, 0, 0);
    emit(leaf, 1, XR_RBC_RET, 0, 0, 0);
    const uint64_t pools[] = {100000, 20000, 300};
    XrRbcFunction functions[] = {
        {.code=outer, .code_count=6, .constants=pools, .constant_count=1, .register_count=3},
        {.code=middle, .code_count=6, .constants=pools+1, .constant_count=1, .register_count=255},
        {.code=leaf, .code_count=2, .constants=pools+2, .constant_count=1, .register_count=255}
    };
    XrRbcModule module = {.functions=functions, .function_count=3};
    const uint64_t expected[] = {240300, 40300, 300};
    for (uint32_t entry = 0; entry < 3; ++entry) {
        uint64_t result = 0;
        XrRbcStatus status = execute(&module, entry, NULL, 0, &result);
        if (status != XR_RBC_OK || result != expected[entry])
            fprintf(stderr, "frame pools entry%u status%u result%" PRIu64 " expected%" PRIu64 "\n",
                entry, status, result, expected[entry]);
        CHECK(status == XR_RBC_OK && result == expected[entry]);
    }
}

static void test_rejections(void) {
    uint32_t code[2];
    uint64_t args[2] = {1, 0}, result = 42;
    emit(code, 0, XR_RBC_DIV, 0, 0, 1);
    emit(code, 1, XR_RBC_RET, 0, 0, 0);
    XrRbcFunction function = {code, 2, NULL, 0, 2, 2, NULL, 0, 0};
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    VM_FATAL(execute(&module, 0, args, 2, &result), VM_DIV_ZERO);
    CHECK(result == 42);
    reject_prepare(&module, 1, args, 2);
    reject_prepare(&module, 0, NULL, 2);
    reject_prepare(&module, 0, args, 1);
    function.register_count = 256;
    reject_prepare(&module, 0, args, 2);
    function.register_count = 2;
    immediate(code, 0, XR_RBC_JMP, 0, -2);
    reject_prepare(&module, 0, args, 2);
    immediate(code, 0, XR_RBC_JMP, 0, 1);
    reject_prepare(&module, 0, args, 2);
    immediate(code, 0, XR_RBC_CALL, 0, 99);
    reject_prepare(&module, 0, args, 2);
    immediate(code, 0, XR_RBC_CALL, 0, 0);
    reject_prepare(&module, 0, args, 2);
    immediate(code, 0, XR_RBC_CALLN, 0, 0);
    reject_prepare(&module, 0, args, 2);
    immediate(code, 0, XR_RBC_LOADK, 0, 0);
    reject_prepare(&module, 0, args, 2);
    emit(code, 0, XR_RBC_MOV, 0, 2, 0);
    reject_prepare(&module, 0, args, 2);
    emit(code, 0, XR_RBC_LT, 0, 1, 0);
    reject_prepare(&module, 0, args, 2);
    // Kept Map read words exist only in compiler-owned code.
    emit(code, 0, XR_RBC_MAP_MEMO, 0, 1, 0);
    reject_prepare(&module, 0, args, 2);
    emit(code, 0, XR_RBC_MAP_MEMO_KEEP, 0, 1, 0);
    reject_prepare(&module, 0, args, 2);
    code[0] = 255;
    reject_prepare(&module, 0, args, 2);
    emit(code, 0, XR_RBC_RET0, 0, 0, 0);
    CHECK(execute(&module, 0, args, 2, &result) == XR_RBC_OK && result == 0);
}

static void test_prepare_unreachable(void) {
    uint32_t root = XR_RBC_RET0, code[] = {XR_RBC_RET0, XR_RBC_RET0, XR_RBC_RET0, XR_RBC_RET0};
    uint64_t constant = 42;
    XrRbcFunction functions[] = {
        {&root, 1, NULL, 0, 1, 0, NULL, 0, 0},
        {code, 4, &constant, 1, 3, 0, NULL, 0, 0}};
    const XrRbcNativeKind native = native_entry_find("xrt_clock_utc_offset_at");
    XrRbcModule module = {functions, 2, &native, 1, NULL, 0};
    const uint32_t invalid[] = {
        /* Only sealed compiler code yields. */
        XR_RBC_SLEEP, XR_RBC_SLEEP | (1u << 24),
        XR_RBC_CANCEL_CLEAR,
        255, XR_RBC_MOV | (3u << 8), XR_RBC_MOV | (3u << 16), XR_RBC_MOV | (1u << 24),
        XR_RBC_ADD | (3u << 8), XR_RBC_ADD | (3u << 16), XR_RBC_ADD | (3u << 24),
        XR_RBC_NEG | (3u << 16), XR_RBC_LOADI | (3u << 8), XR_RBC_LOADK | (1u << 16),
        XR_RBC_CALL | (2u << 8) | (2u << 16), XR_RBC_CALL | (1u << 16),
        XR_RBC_CALLN | (1u << 8), XR_RBC_CALLN | (1u << 16),
        XR_RBC_RET | (3u << 8), XR_RBC_RET | (1u << 16), XR_RBC_RET0 | (1u << 8),
        XR_RBC_JMP | (UINT32_C(0xfffffe) << 8), XR_RBC_JMP | (3u << 8),
        XR_RBC_LT | (3u << 8), XR_RBC_LE | (3u << 16), XR_RBC_EQ | (1u << 24)};
    // The root never calls this function. Every malformed instruction must
    // still fail at preparation, without entering the dispatch loop.
    for (size_t n = 0; n < sizeof(invalid) / sizeof(invalid[0]); ++n) {
        code[0] = invalid[n];
        reject_prepare(&module, 0, NULL, 0);
    }
    /* Even in a cancellable function, clearing the continuation has no
     * encoded register or immediate operands. Check all reserved fields. */
    functions[1].may_cancel = true;
    for (unsigned shift = 8; shift <= 24; shift += 8) {
        code[0] = XR_RBC_CANCEL_CLEAR | (1u << shift);
        reject_prepare(&module, 0, NULL, 0);
    }
    functions[1].may_cancel = false;
    for (uint32_t op = XR_RBC_LT; op <= XR_RBC_EQ; ++op) {
        code[0] = op;
        reject_prepare(&module, 0, NULL, 0); // The next word is not JMP.
        code[0] = XR_RBC_RET0;
        code[2] = op;
        immediate(code, 3, XR_RBC_JMP, 0, -4);
        reject_prepare(&module, 0, NULL, 0); // False continuation falls off.
        code[2] = code[3] = XR_RBC_RET0;
    }
    immediate(code, 3, XR_RBC_LOADI, 0, 0);
    reject_prepare(&module, 0, NULL, 0); // Unreachable ordinary fallthrough.
    code[3] = XR_RBC_RET0;
    XrRbcFunction valid = functions[1];
    for (unsigned kind = 0; kind < 6; ++kind) {
        functions[1] = valid;
        if (kind == 0) functions[1].code = NULL;
        if (kind == 1) functions[1].code_count = 0;
        if (kind == 2) functions[1].register_count = 0;
        if (kind == 3) functions[1].register_count = 256;
        if (kind == 4) functions[1].parameter_count = 4;
        if (kind == 5) functions[1].constants = NULL;
        reject_prepare(&module, 0, NULL, 0);
    }
    functions[1] = valid;
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK);
    XrRbcExecution *execution = NULL;
    immediate(code, 3, XR_RBC_JMP, 0, -4);
    CHECK(xr_rbc_module_prepare(&module, 0, NULL, 0, owner, &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution); // A valid unreachable loop is admitted.
    code[0] = XR_RBC_LT;
    immediate(code, 1, XR_RBC_JMP, 0, 1);
    CHECK(xr_rbc_module_prepare(&module, 0, NULL, 0, owner, &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    xrt_locations_release(owner);
}

/* One PRINT word writes a line of scalars: an i64, a bool, a rune and -0.0. */
static void test_print_word(void) {
    uint32_t code[6];
    const uint64_t constants[] = {(uint64_t)INT64_MIN, UINT64_C(0x8000000000000000), 4,
        252u | (uint64_t)XR_RBC_PRINT_I64 << 8, 253u | (uint64_t)XR_RBC_PRINT_BOOL << 8,
        254u | (uint64_t)XR_RBC_PRINT_RUNE << 8, 251u | (uint64_t)XR_RBC_PRINT_F64 << 8};
    immediate(code, 0, XR_RBC_LOADK, 252, 0);
    immediate(code, 1, XR_RBC_LOADI, 253, 1);
    immediate(code, 2, XR_RBC_LOADI, 254, 'x');
    immediate(code, 3, XR_RBC_LOADK, 251, 1);
    immediate(code, 4, XR_RBC_PRINT, 0, 2);
    emit(code, 5, XR_RBC_RET0, 0, 0, 0);
    XrRbcFunction function = {code, 6, constants, 7, 255, 0, NULL, 0, 0};
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    uint64_t result;
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK);
}


static void test_owned_execution(void) {
    uint32_t code[2];
    emit(code, 0, XR_RBC_RET, 0, 0, 0);
    XrRbcFunction function = {code, 1, NULL, 0, 1, 1, NULL, 0, 0};
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK);
    uint64_t argument = UINT64_C(0x7ff0000000000001), bits = 123;
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(&module, 0, &argument, 1, owner, &execution) == XR_RBC_OK);
    XrRbcExecution *same = execution;
    CHECK(xr_rbc_module_prepare(&module, 0, &argument, 1, owner, &execution) == XR_RBC_INVALID);
    CHECK(execution == same);
    argument = 0;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && !xr_rbc_execution_run(execution) && !xr_rbc_execution_run(NULL));
    xr_rbc_execution_free(&execution);
    CHECK(!execution && xr_rbc_outcome_bits(outcome, &bits) && bits == UINT64_C(0x7ff0000000000001));
    const XrtLocationOwner *borrowed = owner;
    XrXirValueStatus fault = XR_XIR_VALUE_BOUNDS;
    uint32_t source = 77;
    CHECK(!xr_rbc_outcome_value_failure(outcome, &fault, &source, &borrowed));
    CHECK(!xr_rbc_outcome_value_failure(NULL, &fault, &source, &borrowed));
    CHECK(fault == XR_XIR_VALUE_BOUNDS && source == 77 && borrowed == owner);
    xr_rbc_outcome_free(&outcome);
    CHECK(!outcome && !xr_rbc_outcome_bits(NULL, &bits));
    CHECK(bits == UINT64_C(0x7ff0000000000001));
    CHECK(xr_rbc_module_prepare(&module, 0, &argument, 1, owner, &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution); // Unrun preparation owns and frees its pending result.
    CHECK(!execution);
    const XrRbcNativeKind native[] = {XR_RBC_NATIVE_LIMIT};
    module.natives = native;
    module.native_count = 1;
    CHECK(xr_rbc_module_prepare(&module, 0, &argument, 1, owner, &execution) == XR_RBC_INVALID);
    CHECK(!execution);
    const XrRbcNativeKind actual[] = {native_entry_find("xrt_clock_utc_offset_at")};
    module.natives = actual;
    function.parameter_count = function.register_count = 3;
    function.code_count = 2;
    immediate(code, 0, XR_RBC_CALLN, 0, 0);
    emit(code, 1, XR_RBC_RET0, 0, 0, 0);
    uint64_t args[] = {0, 55, UINT64_C(1) << 32};
    CHECK(xr_rbc_module_prepare(&module, 0, args, 3, owner, &execution) == XR_RBC_OK);
    outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_INVALID);
    xr_rbc_execution_free(&execution);
    xr_rbc_outcome_free(&outcome);
    args[2] = 1; // Nonzero ID is invalid for a genuine empty image, never unknown.
    CHECK(execute(&module, 0, args, 3, &bits) == XR_RBC_INVALID);
    function.register_count = function.parameter_count = 2;
    CHECK(execute(&module, 0, args, 2, &bits) == XR_RBC_INVALID);
    function.register_count = 255;
    immediate(code, 0, XR_RBC_CALLN, 253, 0);
    CHECK(execute(&module, 0, args, 2, &bits) == XR_RBC_INVALID);
    xrt_locations_release(owner);
}

static void test_unknown_arithmetic_panic(void) {
    uint32_t code[2];
    emit(code, 1, XR_RBC_RET, 0, 0, 0);
    XrRbcFunction function = {code, 2, NULL, 0, 2, 2, NULL, 0, 0};
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    uint64_t arguments[] = {42, 0};
    for (unsigned op = 0; op < 3; ++op) {
        if (op == 2) CHECK(xr_rbc_encode(code, (XrRbcOperands){XR_RBC_REMI, 0, 0, 0, 0}));
        else emit(code, 0, op ? XR_RBC_REM : XR_RBC_DIV, 0, 0, 1);
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_module_prepare(&module, 0, arguments, 2, NULL, &execution) == XR_RBC_INVALID);
        CHECK(!execution);
        XrtLocationOwner *owner = NULL;
        CHECK(xrt_locations_create(NULL, 0, &owner) == XRT_LOCATION_OK && owner);
        CHECK(xr_rbc_module_prepare(&module, 0, arguments, 2, owner, &execution) == XR_RBC_OK);
        CHECK(!xrt_locations_count(owner) && !xrt_locations_get(owner, 0));
        xrt_locations_release(owner);
        VM_FATAL(xr_rbc_execution_run(execution), op ? VM_REM_ZERO : VM_DIV_ZERO);
        xr_rbc_execution_free(&execution);
    }
}

static void test_rune_predicate_panic(void) {
    uint32_t code[2];
    const uint32_t ids[] = {1, 0};
    XrRbcFunction function = {
        .code = code, .code_count = 2, .register_count = 1, .parameter_count = 1,
        .source_ids = ids, .source_id_count = 2,
    };
    XrRbcModule module = {.functions = &function, .function_count = 1};
    const XrtSourceLocation source = {"rune.xr", 7, 4, 8, 4, 18};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(&source, 1, &owner) == XRT_LOCATION_OK);
    emit(code, 1, XR_RBC_RET, 0, 0, 0);
    const XrRbcOp ops[] = {XR_RBC_RUNE_IS_NUMBER, XR_RBC_RUNE_IS_ALPHANUMERIC};
    const uint64_t invalid[] = {0xd800, 0x110000, UINT64_MAX, UINT64_C(0x100000032)};
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        emit(code, 0, ops[i], 0, 0, 0);
        for (size_t j = 0; j < sizeof(invalid) / sizeof(invalid[0]); ++j) {
            XrRbcExecution *execution = NULL;
            CHECK(xr_rbc_module_prepare(&module, 0, &invalid[j], 1, owner, &execution) == XR_RBC_OK);
            CHECK(ids[0] == 1 && xrt_locations_get(owner, 1)->line == 4 && xrt_locations_get(owner, 1)->column == 8);
            VM_FATAL(xr_rbc_execution_run(execution), VM_OUT_OF_RANGE);
            xr_rbc_execution_free(&execution);
        }
    }
    xrt_locations_release(owner);
}

static void test_source_maps(void) {
    uint32_t caller[5], callee[2], ids[5] = {0}, callee_ids[] = {1, 0}, bad_ids[] = {2, 0};
    immediate(caller, 0, XR_RBC_LOADI, 1, 17);
    immediate(caller, 1, XR_RBC_LOADI, 2, 0);
    immediate(caller, 2, XR_RBC_CALLN, 0, 0);
    immediate(caller, 3, XR_RBC_CALL, 0, 1);
    emit(caller, 4, XR_RBC_RET, 0, 0, 0);
    emit(callee, 0, XR_RBC_DIV, 0, 0, 1);
    emit(callee, 1, XR_RBC_RET, 0, 0, 0);
    XrRbcFunction functions[] = {
        {caller, 5, NULL, 0, 3, 0, ids, 5, 0},
        {callee, 2, NULL, 0, 2, 2, callee_ids, 2, 0},
        {callee, 2, NULL, 0, 2, 2, callee_ids, 2, 0}};
    XrRbcNativeKind native = native_entry_find("xrt_clock_utc_offset_at");
    XrRbcModule module = {functions, 3, &native, 1, NULL, 0};
    XrtSourceLocation location = {"raw.xr", 6, 7, 3, 7, 4};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(&location, 1, &owner) == XRT_LOCATION_OK);
    // A native call precedes CALL; even an unreachable callee's bad metadata must reject preparation.
    for (size_t f = 0; f < 3; ++f) {
        XrRbcFunction original = functions[f];
        for (unsigned kind = 0; kind < 4; ++kind) {
            functions[f].source_ids = kind == 0 ? NULL : kind == 3 ? bad_ids : callee_ids;
            functions[f].source_id_count = kind == 0 ? 1 : kind == 1 ? 0 : kind == 2 ? 1 : 2;
            // For the root, ensure the ID test has a full map rather than a shape error.
            uint32_t full_bad[] = {0, 0, 0, 0, 2};
            if (kind == 3 && !f) {
                functions[f].source_ids = full_bad;
                functions[f].source_id_count = 5;
            }
            XrRbcExecution *execution = NULL;
            CHECK(xr_rbc_module_prepare(&module, 0, NULL, 0, owner, &execution) == XR_RBC_INVALID);
            CHECK(!execution);
        }
        functions[f] = original;
    }
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(&module, 0, NULL, 0, owner, &execution) == XR_RBC_OK);
    xr_rbc_execution_free(&execution);
    // Dispatch copies follow the base opcodes; the first byte past them and the
    // last byte name no handler.
    uint32_t invalid[] = {XR_RBC_WORD_OP_COUNT, 255};
    for (size_t i = 0; i < 2; ++i) {
        functions[0] = (XrRbcFunction) {&invalid[i], 1, NULL, 0, 1, 0, NULL, 0, 0};
        module.function_count = 1;
        CHECK(xr_rbc_module_prepare(&module, 0, NULL, 0, owner, &execution) == XR_RBC_INVALID);
        CHECK(!execution);
    }
    xrt_locations_release(owner);
}


static void test_cells(void) {
    uint32_t code[7];
    immediate(code, 0, XR_RBC_LOADI, 0, 7);
    immediate(code, 1, XR_RBC_CELL_NEW, 0, 0);
    emit(code, 2, XR_RBC_MOV, 1, 0, 0);
    immediate(code, 3, XR_RBC_LOADI, 2, 42);
    emit(code, 4, XR_RBC_CELL_WRITE, 1, 2, 0);
    emit(code, 5, XR_RBC_CELL_READ, 2, 0, 0);
    emit(code, 6, XR_RBC_RET, 2, 0, 0);
    XrRbcFunction function = {code, 7, NULL, 0, 3, 0, NULL, 0, 1};
    CHECK(run_function(function, NULL, 0) == 42);
    emit(code, 4, XR_RBC_CELL_READ, 2, 1, 0);
    CHECK(run_function(function, NULL, 0) == 7);
    CHECK(run_function(function, NULL, 0) == 7);
    XrRbcModule module = {&function, 1, NULL, 0, NULL, 0};
    uint64_t bits = 999;
    function.cell_count = 2;
    immediate(code, 2, XR_RBC_LOADI, 1, 2);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_INVALID && bits == 999);
    emit(code, 2, XR_RBC_MOV, 1, 0, 0);
    function.cell_count = 1;
    // Capacity alone cannot initialize a cell. Nor can an earlier retired
    // activation authorize a later read of its numeric index.
    immediate(code, 1, XR_RBC_LOADI, 0, 1);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_INVALID && bits == 999);
    const int64_t handles[] = {0, 2, -1};
    for (size_t i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
        immediate(code, 0, XR_RBC_LOADI, 0, handles[i]);
        emit(code, 1, XR_RBC_MOV, 1, 0, 0);
        CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_INVALID && bits == 999);
    }
    immediate(code, 0, XR_RBC_LOADI, 0, 7);
    immediate(code, 1, XR_RBC_CELL_NEW, 0, 1);
    reject_prepare(&module, 0, NULL, 0); // Ordinal is outside its descriptor.
    CHECK(bits == 999);
    function.cell_count = 2;
    // A real NEW at ordinal one may leave ordinal zero reserved and unready.
    // Transporting its actual handle reads the initialized value, not a prefix.
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 7);
    immediate(code, 2, XR_RBC_LOADI, 1, 1);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_INVALID && bits == 7);
    emit(code, 2, XR_RBC_MOV, 1, 0, 0);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && bits == 7);
    function.cell_count = 65537;
    reject_prepare(&module, 0, NULL, 0);
    uint32_t parent[5], child[3];
    immediate(parent, 0, XR_RBC_LOADI, 0, 7);
    immediate(parent, 1, XR_RBC_CELL_NEW, 0, 0);
    immediate(parent, 2, XR_RBC_CALL, 2, 1);
    emit(parent, 3, XR_RBC_CELL_READ, 1, 2, 0);
    emit(parent, 4, XR_RBC_RET, 1, 0, 0);
    immediate(child, 0, XR_RBC_LOADI, 0, 17);
    immediate(child, 1, XR_RBC_CELL_NEW, 0, 0);
    emit(child, 2, XR_RBC_RET, 0, 0, 0);
    XrRbcFunction functions[] = {{parent, 5, NULL, 0, 3, 0, NULL, 0, 1},
        {child, 3, NULL, 0, 1, 0, NULL, 0, 1}};
    module = (XrRbcModule) {functions, 2, NULL, 0, NULL, 0};
    bits = 999;
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_INVALID && bits == 999);
    uint32_t word = 919;
    CHECK(xr_rbc_encode(&word, (XrRbcOperands){XR_RBC_CELL_NEW, 254, 0, 0, UINT16_MAX}));
    CHECK(!xr_rbc_encode(&word, (XrRbcOperands){XR_RBC_CELL_NEW, 0, 0, 0, 65536}));
    CHECK(!xr_rbc_encode(&word, (XrRbcOperands){XR_RBC_CELL_READ, 0, 0, 1, 0}));
}


#include "register_sparse_cell_cases.h"

static void test_print_validation(void) {
    uint32_t root = XR_RBC_RET0, code[4];
    uint64_t constants[] = {2, 0u | (uint64_t)XR_RBC_PRINT_I64 << 8, 1u | (uint64_t)XR_RBC_PRINT_F64 << 8};
    immediate(code, 0, XR_RBC_LOADI, 0, 5);
    immediate(code, 1, XR_RBC_LOADI, 1, 7);
    immediate(code, 2, XR_RBC_PRINT, 0, 0);
    emit(code, 3, XR_RBC_RET0, 0, 0, 0);
    XrRbcFunction functions[] = {{&root, 1, NULL, 0, 1, 0, NULL, 0, 0},
        {code, 4, constants, 3, 2, 0, NULL, 0, 0}};
    XrRbcModule module = {functions, 2, NULL, 0, NULL, 0};
    uint64_t bits = 99;
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && !bits);
    // Even an unreachable line's shape is checked before publication.
    const uint64_t counts[] = {0, 3}, operands[] = {2, (uint64_t)XR_RBC_PRINT_STRING << 8,
        (uint64_t)XR_RBC_PRINT_KIND_COUNT << 8, 1u << 16};
    for (size_t n = 0; n < sizeof(counts) / sizeof(counts[0]); ++n) {
        constants[0] = counts[n];
        reject_prepare(&module, 0, NULL, 0);
    }
    constants[0] = 2;
    for (size_t n = 0; n < sizeof(operands) / sizeof(operands[0]); ++n) {
        constants[1] = operands[n];
        reject_prepare(&module, 0, NULL, 0);
    }
    constants[1] = (uint64_t)XR_RBC_PRINT_I64 << 8;
    immediate(code, 2, XR_RBC_PRINT, 1, 0);
    reject_prepare(&module, 0, NULL, 0);
    immediate(code, 2, XR_RBC_PRINT, 0, 3);
    reject_prepare(&module, 0, NULL, 0);
    immediate(code, 2, XR_RBC_PRINT, 0, 0);
    CHECK(execute(&module, 0, NULL, 0, &bits) == XR_RBC_OK && !bits);
    uint32_t word = 719;
    CHECK(xr_rbc_encode(&word, (XrRbcOperands){XR_RBC_PRINT, 0, 0, 0, UINT16_MAX}));
    uint32_t saved = word;
    CHECK(!xr_rbc_encode(&word, (XrRbcOperands){XR_RBC_PRINT, 0, 0, 0, 65536}));
    CHECK(word == saved);
}

static void test_offset_window(void) {
    uint32_t code[4];const uint64_t timestamp=1700000000;
    immediate(code,0,XR_RBC_LOADK,253,0);immediate(code,1,XR_RBC_LOADI,254,0);
    immediate(code,2,XR_RBC_CALLN,252,0);emit(code,3,XR_RBC_RET,252,0,0);
    XrRbcFunction f={code,4,&timestamp,1,255,0,NULL,0,0};
    XrRbcNativeKind native=native_entry_find("xrt_clock_utc_offset_at");
    XrRbcModule module={&f,1,&native,1,NULL,0};int64_t expected=0;uint64_t result=UINT64_MAX;
    CHECK(xr_time_utc_offset_at((int64_t)timestamp,&expected));
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && result==(uint64_t)expected);
    immediate(code,2,XR_RBC_CALLN,253,0);reject_prepare(&module,0,NULL,0);
    immediate(code,2,XR_RBC_CALLN,252,0);native=(XrRbcNativeKind)UINT32_MAX;reject_prepare(&module,0,NULL,0);
    native=native_entry_find("xrt_clock_utc_offset_at");immediate(code,1,XR_RBC_LOADI,254,1);result=91;
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_INVALID && result==91);
}

static const char math_lerp_symbol[] = "xray_stdlib_math_lerp";
static const XrLirType math_lerp_parameters[] = {XR_LIR_F64, XR_LIR_F64, XR_LIR_F64};

static XrLirFunctionSpec math_lerp_spec(void) {
    return (XrLirFunctionSpec){.name = math_lerp_symbol, .name_length = sizeof(math_lerp_symbol) - 1,
        .parameters = math_lerp_parameters, .parameter_count = 3, .result = XR_LIR_F64,
        .kind = XR_LIR_FUNCTION_EXTERNAL, .extern_kind = XR_LIR_EXTERN_LIBRARY_F64_TERNARY};
}

static void test_reject_math_lerp_signature(void) {
    static const XrLirType wrong_parameters[] = {XR_LIR_F64, XR_LIR_I64, XR_LIR_F64};
    static const char wrong_symbol[] = "xray stdlib";
    XrLirFunctionSpec wrong_name = math_lerp_spec();
    wrong_name.name = wrong_symbol;
    wrong_name.name_length = sizeof(wrong_symbol) - 1;
    XrLirFunctionSpec wrong_arity = math_lerp_spec();
    wrong_arity.parameter_count = 2;
    XrLirFunctionSpec wrong_parameter = math_lerp_spec();
    wrong_parameter.parameters = wrong_parameters;
    XrLirFunctionSpec wrong_result = math_lerp_spec();
    wrong_result.result = XR_LIR_I64;
    const XrLirFunctionSpec rejected[] = {wrong_name, wrong_arity, wrong_parameter, wrong_result};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        XrLirModule *module = NULL;
        XrLirFunction external = {0};
        CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
        CHECK(xr_lir_declare_function(module, &rejected[i], &external) != XR_LIR_OK && !external.id);
        xr_lir_module_destroy(module);
    }
}

#if defined(XR_RBC_LINKED_MATH_LERP)
static const XrXirBuiltinScalarBinding *math_lerp_archive_binding(void) {
    const XrXirBuiltinStdlibModule *module = &xray_stdlib_math_interface;
    const XrXirBuiltinScalarBinding *binding = NULL;
    for (uint32_t i = 0; i < module->binding_count; ++i) {
        const XrXirBuiltinScalarBinding *candidate = &module->bindings[i];
        CHECK(candidate->function_row < module->function_count);
        const XrXirBuiltinFunction *function = &module->functions[candidate->function_row];
        if (function->name.length != sizeof("lerp") - 1 ||
            memcmp(function->name.bytes, "lerp", sizeof("lerp") - 1)) continue;
        CHECK(!binding && candidate->abi == XR_XIR_BUILTIN_F64_TERNARY && candidate->entry.ternary);
        CHECK(function->parameter_count == 3 && !function->result.array && function->result.scalar == XR_XIR_F64);
        for (uint32_t p = 0; p < function->parameter_count; ++p)
            CHECK(!function->parameters[p].type.array && function->parameters[p].type.scalar == XR_XIR_F64);
        binding = candidate;
    }
    CHECK(binding);
    return binding;
}

static uint64_t read_math_lerp_archive(const XrXirBuiltinScalarBinding *binding, const uint64_t bits[3]) {
    double arguments[3];
    memcpy(arguments, bits, sizeof(arguments));
    double result = binding->entry.ternary(arguments[0], arguments[1], arguments[2]);
    uint64_t output;
    memcpy(&output, &result, sizeof(output));
    return output;
}
#endif

static XrRbcProgram *compile_math_lerp(void) {
    XrLirModule *module = NULL;
    CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    XrLirFunction external = {0}, entry = {0};
    XrLirFunctionSpec spec = math_lerp_spec();
    CHECK(xr_lir_declare_function(module, &spec, &external) == XR_LIR_OK);
    spec = (XrLirFunctionSpec){.name = "entry", .name_length = sizeof("entry") - 1,
        .parameters = math_lerp_parameters, .parameter_count = 3, .result = XR_LIR_F64};
    CHECK(xr_lir_declare_function(module, &spec, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    XrLirBlock block = {0};
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirValue arguments[3] = {0}, result = {0};
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(xr_lir_function_parameter(module, entry, i, &arguments[i]) == XR_LIR_OK);
    const XrLirInstruction call = {.op = XR_LIR_CALL, .type = XR_LIR_F64,
        .operands = arguments, .operand_count = 3, .callee = external,
        .source = {.path = "math/math.xr", .path_length = sizeof("math/math.xr") - 1,
            .line = 1, .column = 1, .end_line = 1, .end_column = 1}};
    CHECK(xr_lir_emit_value(module, block, &call, &result) == XR_LIR_OK);
    const XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT, .operands = &result, .operand_count = 1};
    CHECK(xr_lir_set_terminator(module, block, &ret) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_OK);

    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
#if defined(XR_RBC_LINKED_MATH_LERP)
    CHECK(xr_rbc_compile(module, entry, &program, &diagnostic) == XR_RBC_COMPILE_OK && program);
    const XrRbcModule *view = xr_rbc_program_view(program);
    CHECK(view && view->function_count == 1);
    const XrRbcFunction *function = &view->functions[0];
    size_t calls = 0;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc];
        if (xr_rbc_word_op(word) != XR_RBC_CALLN) continue;
        uint32_t native = word >> 16, base = (word >> 8) & 255u;
        CHECK(native < view->native_count && view->natives[native] == XR_RBC_NATIVE_MATH_LERP);
        CHECK(base + 5 == function->register_count);
        for (uint32_t n = 0; n < 5; ++n)
            CHECK(function->register_kinds[base + n] == XR_RBC_CALL_WINDOW);
        ++calls;
    }
    CHECK(calls == 1);
#else
    CHECK(xr_rbc_compile(module, entry, &program, &diagnostic) == XR_RBC_COMPILE_UNSUPPORTED && !program);
    CHECK(strstr(diagnostic.message, "native call has no registered runtime leaf"));
#endif
    xr_lir_module_destroy(module);
    return program;
}

static void test_stdlib_math_lerp(void) {
    test_reject_math_lerp_signature();
    XrRbcProgram *program = compile_math_lerp();
    uint32_t code[7];
    emit(code, 0, XR_RBC_MOV, 251, 0, 0);
    emit(code, 1, XR_RBC_MOV, 252, 1, 0);
    emit(code, 2, XR_RBC_MOV, 253, 2, 0);
    immediate(code, 3, XR_RBC_LOADI, 254, 0);
    immediate(code, 4, XR_RBC_CALLN, 250, 0);
    emit(code, 5, XR_RBC_MOV, 0, 250, 0);
    emit(code, 6, XR_RBC_RET, 0, 0, 0);
    XrRbcNativeKind native = XR_RBC_NATIVE_MATH_LERP;
    XrRbcFunction function = {.code = code, .code_count = 7,
        .parameter_count = 3, .register_count = 255};
    XrRbcModule module = {.functions = &function, .function_count = 1,
        .natives = &native, .native_count = 1};
    const uint64_t arguments[] = {UINT64_C(0x4000000000000000),
        UINT64_C(0x4024000000000000), UINT64_C(0x3fd0000000000000)};
    XrRbcRegisterKind kinds[255] = {XR_RBC_BITS};
    for (size_t lane = 250; lane < 255; ++lane) kinds[lane] = XR_RBC_CALL_WINDOW;
    function.register_kinds = kinds;
    function.register_kind_count = 255;
#if defined(XR_RBC_LINKED_MATH_LERP)
    const XrXirBuiltinScalarBinding *binding = math_lerp_archive_binding();
    static const struct {
        uint64_t inputs[3], result;
        bool nan;
    } vectors[] = {
        {{UINT64_C(0x4000000000000000), UINT64_C(0x4024000000000000), UINT64_C(0x3fd0000000000000)},
            UINT64_C(0x4010000000000000), false},
        {{UINT64_C(0x4014000000000000), UINT64_C(0xc008000000000000), UINT64_C(0x3ff8000000000000)},
            UINT64_C(0xc01c000000000000), false},
        /* -0.3 to 0.2 at 0.6 is zero, and 0.1 to 0.2 at 0.1 ends in an even bit.
         * Fusing either product into the final add changes both results. */
        {{UINT64_C(0xbfd3333333333333), UINT64_C(0x3fc999999999999a), UINT64_C(0x3fe3333333333333)}, 0, false},
        {{UINT64_C(0x3fb999999999999a), UINT64_C(0x3fc999999999999a), UINT64_C(0x3fb999999999999a)},
            UINT64_C(0x3fbc28f5c28f5c2a), false},
        {{UINT64_C(0x8000000000000000), UINT64_C(0x8000000000000000), UINT64_C(0xbff0000000000000)}, 0, false},
        {{0, 1, UINT64_C(0x3ff0000000000000)}, 1, false},
        {{UINT64_C(0x3ff0000000000000), UINT64_C(0x7ff0000000000000), UINT64_C(0x3ff0000000000000)},
            UINT64_C(0x7ff0000000000000), false},
        {{UINT64_C(0x3ff0000000000000), UINT64_C(0x7ff0000000000000), 0}, 0, true},
    };
    uint64_t result = 0;
    for (size_t n = 0; n < sizeof(vectors) / sizeof(*vectors); ++n) {
        CHECK(execute(&module, 0, vectors[n].inputs, 3, &result) == XR_RBC_OK);
        CHECK(vectors[n].nan
            ? (result & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000)
            : result == vectors[n].result);
        CHECK(result == read_math_lerp_archive(binding, vectors[n].inputs));
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, vectors[n].inputs, 3, &execution) == XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        uint64_t lowered = 0;
        CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
            xr_rbc_outcome_bits(outcome, &lowered) && lowered == result);
        xr_rbc_outcome_free(&outcome);
        CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
    }
    kinds[250] = XR_RBC_BITS;
    reject_prepare(&module, 0, arguments, 3);
    kinds[250] = XR_RBC_CALL_WINDOW;
    kinds[253] = XR_RBC_BITS;
    reject_prepare(&module, 0, arguments, 3);
    kinds[253] = XR_RBC_CALL_WINDOW;
    function.register_kinds = NULL;
    function.register_kind_count = 0;
    reject_prepare(&module, 0, arguments, 3);
    function.register_kinds = kinds;
    function.register_kind_count = 255;

    immediate(code, 4, XR_RBC_CALLN, 251, 0);
    reject_prepare(&module, 0, arguments, 3);
    immediate(code, 4, XR_RBC_CALLN, 250, 0);
    immediate(code, 2, XR_RBC_LOADI, 250, 0);
    reject_prepare(&module, 0, arguments, 3);
    emit(code, 2, XR_RBC_MOV, 253, 2, 0);
    immediate(code, 3, XR_RBC_LOADI, 250, 0);
    reject_prepare(&module, 0, arguments, 3);
    immediate(code, 3, XR_RBC_LOADI, 254, 0);
    emit(code, 5, XR_RBC_MOV, 0, 253, 0);
    reject_prepare(&module, 0, arguments, 3);
    emit(code, 5, XR_RBC_MOV, 0, 250, 0);
    immediate(code, 3, XR_RBC_LOADI, 254, 1);
    result = 91;
    CHECK(execute(&module, 0, arguments, 3, &result) == XR_RBC_INVALID && result == 91);
    immediate(code, 3, XR_RBC_LOADI, 254, 0);

    native = XR_RBC_NATIVE_LIMIT;
    reject_prepare(&module, 0, arguments, 3);
#else
    reject_prepare(&module, 0, arguments, 3);
#endif
    xr_rbc_program_destroy(program);
}

static void test_spills(void) {
    uint32_t code[5];
    immediate(code,0,XR_RBC_LOADI,0,42);
    immediate(code,1,XR_RBC_SPILL,0,0);
    immediate(code,2,XR_RBC_LOADI,0,7);
    immediate(code,3,XR_RBC_RELOAD,1,0);
    emit(code,4,XR_RBC_RET,1,0,0);
    XrRbcFunction function={.code=code,.code_count=5,.register_count=2,.spill_count=1};
    XrRbcModule module={.functions=&function,.function_count=1};
    uint64_t result=0;
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && result==42);
    uint32_t saved=code[1];
    immediate(code,1,XR_RBC_RELOAD,0,0);reject_prepare(&module,0,NULL,0);code[1]=saved;
    saved=code[3];immediate(code,3,XR_RBC_RELOAD,1,1);reject_prepare(&module,0,NULL,0);code[3]=saved;
    function.reference_spill_count=2;reject_prepare(&module,0,NULL,0);function.reference_spill_count=0;
    function.spill_count=65536;reject_prepare(&module,0,NULL,0);function.spill_count=1;
    uint32_t word=73;
    CHECK(!xr_rbc_encode(&word,(XrRbcOperands){XR_RBC_SPILL,0,0,0,65535}) && word==73);
    CHECK(!xr_rbc_encode(&word,(XrRbcOperands){XR_RBC_RELOAD,0,0,0,65535}) && word==73);
    saved=code[1];code[1]=(uint32_t)XR_RBC_SPILL+(UINT32_C(65535)<<16);
    reject_prepare(&module,0,NULL,0);code[1]=saved;
    function.spill_count=65535;
    immediate(code,1,XR_RBC_SPILL,0,65534);immediate(code,3,XR_RBC_RELOAD,1,65534);
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && result==42);
    /* An unused scalar spill is permitted; reference-bank ownership is not. */
    emit(code,3,XR_RBC_RET0,0,0,0);function.code_count=4;
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && !result);
    XrRbcRegisterKind kinds[]={XR_RBC_STRING,XR_RBC_BITS};
    function.register_kinds=kinds;function.register_kind_count=2;
    reject_prepare(&module,0,NULL,0);
    uint32_t edge[4];immediate(edge,0,XR_RBC_LOADI,0,0);
    CHECK(xr_rbc_jump(edge+1,1,3,4));emit(edge,2,XR_RBC_RET0,0,0,0);emit(edge,3,XR_RBC_RET0,0,0,0);
    function=(XrRbcFunction){.code=edge,.code_count=4,.register_count=1,.spill_count=1};
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && !result);
    CHECK(xr_rbc_jump(edge+1,1,1,4));
    /* Admission must terminate even though this guest loop intentionally does not. */
    XrRbcExecution *loop=NULL; XrtLocationOwner *locations=NULL;
    CHECK(xrt_locations_create(NULL,0,&locations)==XRT_LOCATION_OK);
    CHECK(xr_rbc_module_prepare(&module,0,NULL,0,locations,&loop)==XR_RBC_OK && loop);
    xr_rbc_execution_free(&loop);xrt_locations_release(locations);
}

static void test_spill_branches(void) {
    uint32_t scalar[11];
    immediate(scalar,0,XR_RBC_LOADI,1,0);emit(scalar,1,XR_RBC_EQ,0,1,0);
    CHECK(xr_rbc_jump(scalar+2,2,6,11));
    immediate(scalar,3,XR_RBC_LOADI,1,42);immediate(scalar,4,XR_RBC_SPILL,1,0);
    CHECK(xr_rbc_jump(scalar+5,5,9,11));
    immediate(scalar,6,XR_RBC_LOADI,1,43);immediate(scalar,7,XR_RBC_SPILL,1,0);
    CHECK(xr_rbc_jump(scalar+8,8,9,11));
    immediate(scalar,9,XR_RBC_RELOAD,1,0);emit(scalar,10,XR_RBC_RET,1,0,0);
    XrRbcFunction f={.code=scalar,.code_count=11,.register_count=2,.parameter_count=1,.spill_count=1};
    XrRbcModule module={.functions=&f,.function_count=1};
    uint64_t flag;
    for (flag=0; flag<2; ++flag) {
        uint64_t result=99;
        CHECK(execute(&module,0,&flag,1,&result)==XR_RBC_OK && result==(flag?42u:43u));
    }
    uint32_t saved=scalar[7];immediate(scalar,7,XR_RBC_LOADI,1,0);
    reject_prepare(&module,0,&flag,1);scalar[7]=saved;
}
static void test_spill_layout_and_overwrite(void) {
    uint32_t code[9];
    CHECK(xr_rbc_jump(code,0,6,9));emit(code,1,XR_RBC_RET,1,0,0);
    emit(code,2,XR_RBC_RET0,0,0,0);immediate(code,3,XR_RBC_RELOAD,1,0);
    CHECK(xr_rbc_jump(code+4,4,1,9));emit(code,5,XR_RBC_RET0,0,0,0);
    immediate(code,6,XR_RBC_LOADI,0,42);immediate(code,7,XR_RBC_SPILL,0,0);
    CHECK(xr_rbc_jump(code+8,8,3,9));
    XrRbcFunction f={.code=code,.code_count=9,.register_count=2,.spill_count=1};
    XrRbcModule m={.functions=&f,.function_count=1};uint64_t result=0;
    for(unsigned entry=0;entry<2;++entry)
        CHECK(execute(&m,0,NULL,0,&result)==XR_RBC_OK && result==42);
    uint32_t overwrite[7];
    immediate(overwrite,0,XR_RBC_LOADI,0,1);immediate(overwrite,1,XR_RBC_SPILL,0,0);
    immediate(overwrite,2,XR_RBC_LOADI,0,42);immediate(overwrite,3,XR_RBC_SPILL,0,0);
    immediate(overwrite,4,XR_RBC_LOADI,1,99);immediate(overwrite,5,XR_RBC_RELOAD,1,0);
    emit(overwrite,6,XR_RBC_RET,1,0,0);f.code=overwrite;f.code_count=7;
    CHECK(execute(&m,0,NULL,0,&result)==XR_RBC_OK && result==42);
    emit(overwrite,6,XR_RBC_RET,0,0,0);reject_prepare(&m,0,NULL,0);
}

static void test_scalar_reload_copies(void) {
    uint32_t code[6];
    immediate(code,0,XR_RBC_LOADI,0,42);
    immediate(code,1,XR_RBC_SPILL,0,0);
    immediate(code,2,XR_RBC_RELOAD,1,0);
    immediate(code,3,XR_RBC_RELOAD,2,0);
    emit(code,4,XR_RBC_ADD,0,1,2);
    emit(code,5,XR_RBC_RET,0,0,0);
    XrRbcFunction function={.code=code,.code_count=6,.register_count=3,.spill_count=1};
    XrRbcModule module={.functions=&function,.function_count=1};
    uint64_t result=0;
    CHECK(execute(&module,0,NULL,0,&result)==XR_RBC_OK && result==84);
}

static void test_spill_loop(void) {
    uint32_t code[16];
    immediate(code,0,XR_RBC_LOADI,1,0);immediate(code,1,XR_RBC_SPILL,1,0);
    immediate(code,2,XR_RBC_LOADI,3,1);immediate(code,3,XR_RBC_LOADI,2,0);
    emit(code,4,XR_RBC_EQ,0,2,0);CHECK(xr_rbc_jump(code+5,5,14,16));
    immediate(code,6,XR_RBC_RELOAD,1,0);emit(code,7,XR_RBC_ADD,1,1,0);
    immediate(code,8,XR_RBC_SPILL,1,0);emit(code,9,XR_RBC_SUB,0,0,3);
    immediate(code,10,XR_RBC_SPILL,0,1);immediate(code,11,XR_RBC_LOADI,0,99);
    immediate(code,12,XR_RBC_RELOAD,0,1);CHECK(xr_rbc_jump(code+13,13,3,16));
    immediate(code,14,XR_RBC_RELOAD,1,0);emit(code,15,XR_RBC_RET,1,0,0);
    XrRbcFunction f={.code=code,.code_count=16,.register_count=4,.parameter_count=1,.spill_count=2};
    XrRbcModule m={.functions=&f,.function_count=1};uint64_t result=99;
    const uint64_t counts[]={0,1,5,0};
    for(unsigned i=0;i<4;++i)
        CHECK(execute(&m,0,&counts[i],1,&result)==XR_RBC_OK && result==counts[i]*(counts[i]+1)/2);
    uint64_t count=5;uint32_t saved=code[12],overwritten=code[11];
    immediate(code,11,XR_RBC_LOADI,2,0);immediate(code,12,XR_RBC_LOADI,2,0);
    reject_prepare(&m,0,&count,1);code[12]=saved;code[11]=overwritten;
    saved=code[8];immediate(code,8,XR_RBC_LOADI,1,0);
    CHECK(execute(&m,0,&count,1,&result)==XR_RBC_OK && result==0);code[8]=saved;
    saved=code[1];immediate(code,1,XR_RBC_LOADI,1,0);reject_prepare(&m,0,&count,1);code[1]=saved;
    // A definition on a later iteration cannot initialize the first entry.
    uint32_t entry[4];immediate(entry,0,XR_RBC_RELOAD,0,0);
    immediate(entry,1,XR_RBC_LOADI,0,42);immediate(entry,2,XR_RBC_SPILL,0,0);
    CHECK(xr_rbc_jump(entry+3,3,0,4));
    f=(XrRbcFunction){.code=entry,.code_count=4,.register_count=1,.spill_count=1};
    reject_prepare(&m,0,NULL,0);
}

static void test_spill_late_predecessor(void) {
    uint32_t code[17];
    immediate(code,0,XR_RBC_LOADI,2,0);emit(code,1,XR_RBC_EQ,0,2,0);
    CHECK(xr_rbc_jump(code+2,2,4,17));CHECK(xr_rbc_jump(code+3,3,8,17));
    immediate(code,4,XR_RBC_LOADI,1,42);immediate(code,5,XR_RBC_SPILL,1,0);
    CHECK(xr_rbc_jump(code+6,6,10,17));emit(code,7,XR_RBC_RET0,0,0,0);
    CHECK(xr_rbc_jump(code+8,8,12,17));emit(code,9,XR_RBC_RET0,0,0,0);
    immediate(code,10,XR_RBC_RELOAD,1,0);emit(code,11,XR_RBC_RET,1,0,0);
    CHECK(xr_rbc_jump(code+12,12,14,17));emit(code,13,XR_RBC_RET0,0,0,0);
    immediate(code,14,XR_RBC_LOADI,1,43);immediate(code,15,XR_RBC_SPILL,1,0);
    CHECK(xr_rbc_jump(code+16,16,10,17));
    XrRbcFunction f={.code=code,.code_count=17,.register_count=3,.parameter_count=1,.spill_count=1};
    XrRbcModule m={.functions=&f,.function_count=1};uint64_t flag=0,result=0;
    CHECK(execute(&m,0,&flag,1,&result)==XR_RBC_OK && result==42);
    flag=1;CHECK(execute(&m,0,&flag,1,&result)==XR_RBC_OK && result==43);
    // The longer arm arrives after the join was already evaluated successfully.
    immediate(code,14,XR_RBC_LOADI,2,7);immediate(code,15,XR_RBC_LOADI,2,7);
    reject_prepare(&m,0,&flag,1);flag=0;reject_prepare(&m,0,&flag,1);
}


static void test_borrowed_class_array_channel_admission(void) {
    const size_t offset = 0;
    const XrtValueImageSlot field = {.type=1,.name_length=4};
    const size_t size = sizeof(XrtManagedHeader *), align = _Alignof(XrtManagedHeader *);
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_SENDER_I64,.size=size,.alignment=align,.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=size,.alignment=align,.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=size,.alignment=align,.owned_count=1,.element=2},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=size,.alignment=align,.owned_count=1,.element=3},
    };
    XrtValueImage image = {.types=types,.type_count=4,.slots=&field,.slot_count=1,
        .names="send",.name_bytes=4,.owned_offsets=&offset,.owned_count=1};
    const struct XrRbcValueCode *codes[] = {NULL};
    uint32_t code[1];
    emit(code, 0, XR_RBC_RET0, 0, 0, 0);
    const XrRbcFunction function = {.code=code,.code_count=1,.register_count=1};
    const XrRbcModule module = {.functions=&function,.function_count=1,
        .borrowed_value_codes=codes,.borrowed_value_code_count=1,.borrowed_value_image=&image};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_OK);
    /* Raw images have neither a compiler layout proof nor a trusted type order. */
    types[1].first_owned = 1;
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_INVALID);
    types[1].first_owned = 0;
    types[1].alignment = 0;
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_INVALID);
    types[1].alignment = align;
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_OK);
    /* An endpoint without a builtin message names the earlier row of its own. */
    types[0].kind = XRT_VALUE_SENDER;
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_INVALID);
    types[0].element = 1;
    CHECK(xr_rbc_module_admit(&module, locations) == XR_RBC_INVALID);
    xrt_locations_release(locations);
}

static void test_module_capabilities(void) {
    XrtValueImageType type = {.kind=XRT_VALUE_I64, .size=8, .alignment=8};
    XrtValueImage values = {.types=&type, .type_count=1};
    XrtModuleSpec owner = {0, 0};
    XrtModuleSlotSpec slot = {0, 1, XRT_MODULE_SLOT_MUTABLE, 0, 8, 8};
    XrtModuleLayoutSpec layout = {.values=&values, .modules=&owner,
        .module_count=1, .slots=&slot, .slot_count=1, .payload_size=8,
        .payload_alignment=8};
    XrRbcStateAccess accesses[] = {{0, 0, 1}, {0, 0, 0}};
    XrRbcRegisterKind kinds[] = {XR_RBC_STATE, XR_RBC_BITS, XR_RBC_STATE_REF,
        XR_RBC_BITS, XR_RBC_STATE_REF};
    uint32_t code[18];
    immediate(code, 0, XR_RBC_MODULE_BEGIN, 0, 0);
    immediate(code, 1, XR_RBC_LOADI, 1, 42);
    immediate(code, 2, XR_RBC_STATE_CONSTRUCT, 2, 0);
    emit(code, 3, XR_RBC_STATE_PUBLISH, 2, 0, 0);
    immediate(code, 4, XR_RBC_MODULE_READY, 0, 0);
    immediate(code, 5, XR_RBC_LOADI, 3, 0);
    emit(code, 6, XR_RBC_EQ, 3, 3, 0);
    CHECK(xr_rbc_jump(code + 7, 7, 10, 18));
    CHECK(xr_rbc_jump(code + 8, 8, 12, 18));
    emit(code, 9, XR_RBC_RET0, 0, 0, 0);
    immediate(code, 10, XR_RBC_STATE_REFERENCE, 4, 1);
    CHECK(xr_rbc_jump(code + 11, 11, 14, 18));
    immediate(code, 12, XR_RBC_LOADI, 1, 0);
    CHECK(xr_rbc_jump(code + 13, 13, 14, 18));
    immediate(code, 14, XR_RBC_STATE_REFERENCE, 4, 1);
    immediate(code, 15, XR_RBC_STATE_REFERENCE, 4, 1);
    emit(code, 16, XR_RBC_STATE_READ, 1, 4, XRT_VALUE_I64);
    emit(code, 17, XR_RBC_RET, 1, 0, 0);
    XrRbcFunction function = {.code=code, .code_count=18, .register_count=5,
        .parameter_count=1, .register_kinds=kinds, .register_kind_count=5,
        .state_accesses=accesses, .state_access_count=2};
    XrRbcModule module = {.functions=&function, .function_count=1, .state_spec=&layout};
    uint64_t result = 0;
    for (unsigned i = 0; i < 2; ++i)
        CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && result == 42);
    /* A definition on only one incoming arm cannot authorize the join's read. */
    uint32_t saved14 = code[14], saved15 = code[15], saved16 = code[16];
    immediate(code, 14, XR_RBC_LOADI, 1, 0);
    immediate(code, 15, XR_RBC_LOADI, 1, 0);
    reject_prepare(&module, 0, NULL, 0);
    code[14] = saved14;
    code[15] = saved15;
    emit(code, 16, XR_RBC_STATE_READ, 1, 4, XRT_VALUE_F64);
    reject_prepare(&module, 0, NULL, 0);
    code[16] = saved16;
    emit(code, 14, XR_RBC_MOV, 4, 1, 0);
    reject_prepare(&module, 0, NULL, 0);
    code[14] = saved14;
    uint64_t forged = 0;
    reject_prepare(&module, 0, &forged, 1);
    accesses[1].slot = UINT32_MAX;
    reject_prepare(&module, 0, NULL, 0);
    accesses[1].slot = 0;
    module.state_spec = NULL;
    reject_prepare(&module, 0, NULL, 0);
    module.state_spec = &layout;
    /* INITIALIZE cannot replace the construction/publication of a mutable slot. */
    immediate(code, 2, XR_RBC_STATE_INITIALIZE, 0, 0);
    emit(code, 3, XR_RBC_RET0, 0, 0, 0);
    function.code_count = 4;
    reject_prepare(&module, 0, NULL, 0);

}

#include "register_state_cases.h"

#include "register_fixed_type_cases.h"
#include "register_nullable_cases.h"
#include "register_fixed_value_cases.h"
#include "register_fixed_call_cases.h"
#include "register_range_cases.h"
#include "register_callable_contract_cases.h"

int main(int argc, char **argv) {
    if (vm_death_child(argc, argv)) {
        VM_REPLAY(test_bool_task_words());
        VM_REPLAY(test_raw_range_checks());
        VM_REPLAY(test_raw_fixed_failures());
        VM_REPLAY(test_raw_fixed_no_value_callee());
        VM_REPLAY(test_raw_state_deferred_publication());
        VM_REPLAY(test_rejections());
        VM_REPLAY(test_unknown_arithmetic_panic());
        VM_REPLAY(test_rune_predicate_panic());
        return 2;
    }
    if (argc == 2 && strcmp(argv[1], "--print") == 0) {
        test_print_word();
        return 0;
    }
    test_raw_callable_contracts();
    test_raw_range_checks();
    test_raw_fixed_calls();
    test_raw_fixed_no_value_callee();
    test_raw_state_deferred_publication();
    test_raw_callable_state_requires_typed_transport();
    test_raw_state_spill_transport();
    test_raw_state_spill_shapes();
    test_raw_state_bool_bits();
    test_raw_state_fused_read_entries();
    test_raw_fixed_state_frontier();
    test_raw_aggregate_types();
    test_raw_nullable_boundaries();
    test_raw_fixed_aggregate_execution();
    test_borrowed_class_array_channel_admission();
    test_module_capabilities();
    test_float_constant_comparison();
    test_immediates();
    test_lane_normalization();
    test_spill_parameters();
    test_scalar_reload_copies();
    test_spill_layout_and_overwrite();
    test_spill_loop();
    test_spill_late_predecessor();
    test_f64_family();
    test_float_kinds_and_spills();
    test_f64_negation();
    test_f32_widening();
    test_spill_branches();
    test_spills();
    test_offset_window();
    test_stdlib_math_lerp();
    test_print_validation();
    test_cells(); test_sparse_cell_ordinals();
    test_encoding();
    test_task_words();
    test_bool_task_words();
    test_task_group_words();
    test_task_group_wait_words();
    test_cancel_mask_words();
    test_cancelled_wait_words();
    test_loop_task_group_words();
    test_nested_task_group_words();
    test_unit_task_words();
    test_worker_wait_chain();
    test_arithmetic();
    test_branches();
    test_call_windows();
    test_frame_constant_pools();
    test_rejections();
    test_prepare_unreachable();
    test_owned_execution();
    test_source_maps();
    test_unknown_arithmetic_panic();
    test_rune_predicate_panic();
    test_workloads(argc == 2 && strcmp(argv[1], "--timing") == 0);
    printf("register_vm: passed (%s)\n", xr_rbc_dispatch_name());
    return 0;
}
