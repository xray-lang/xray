/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_task_scope_exit_cases.h - Every way out of a task scope joins its group
 */
#ifndef XIR_TASK_SCOPE_EXIT_CASES_H
#define XIR_TASK_SCOPE_EXIT_CASES_H
#include "xir_construction_fixture.h"
#include "xir_lower_fixture.h"
typedef enum TaskScopeExit {
    TASK_SCOPE_JOINED, TASK_SCOPE_JOIN_WAITS, TASK_SCOPE_RETURNS_OPEN, TASK_SCOPE_REPEATS_OPEN,
    TASK_SCOPE_JOINS_TWICE, TASK_SCOPE_WAITS_WITHOUT_TREE, TASK_SCOPE_JOINS_WITHOUT_TREE,
    TASK_SCOPE_TREE_WITHOUT_WAIT, TASK_SCOPE_UNWINDS_OPEN,
    TASK_SCOPE_EXITS
} TaskScopeExit;
/* One arm waits and then joins the children, and the other abandons them. A
 * cancelled wait joins them on its own path, which ends cancelled or with their
 * error. The join of the first arm is such a wait by itself, and the join that
 * abandons them is none. */
static XrXirStatus task_scope_exit_check(TaskScopeExit mode, XrXirArtifact **checked, XrXirDiagnostic *diagnostic) {
    const XrXirType group = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE, parameter = XR_XIR_BOOL;
    XrXirTypeNode node = {.kind = XR_XIR_TYPE_TASK, .element = XR_XIR_UNIT, .result = XR_XIR_NEVER};
    XrXirTypes types = {.nodes = &node, .count = 1};
    XrXirInstruction ops[] = {
        {.op = XR_XIR_JUMP, .targets = {1}},
        {.op = XR_XIR_SCOPE_BEGIN, .type = group},
        {.op = XR_XIR_BRANCH, .args = {0}, .targets = {2, 3}},
        {.op = XR_XIR_TASK_YIELD},
        {.op = XR_XIR_SCOPE_JOIN, .args = {2}, .targets = {4, 5}},
        {.op = XR_XIR_SCOPE_JOIN, .args = {2}, .targets = {6, 7}, .immediate = 1},
        {.op = XR_XIR_JUMP, .targets = {8}},
        {.op = XR_XIR_INVOKE_ERROR, .type = XR_XIR_ERROR, .immediate = 4},
        {.op = XR_XIR_JUMP, .targets = {8}},
        {.op = XR_XIR_JUMP, .targets = {8}},
        {.op = XR_XIR_INVOKE_ERROR, .type = XR_XIR_ERROR, .immediate = 5},
        {.op = XR_XIR_JUMP, .targets = {8}},
        {.op = XR_XIR_RETURN},
        {.op = XR_XIR_SCOPE_JOIN, .args = {2}, .targets = {10, 11}, .immediate = 2},
        {.op = XR_XIR_JUMP, .targets = {12}},
        {.op = XR_XIR_INVOKE_ERROR, .type = XR_XIR_ERROR, .immediate = 13},
        {.op = XR_XIR_JUMP, .targets = {8}},
        {.op = XR_XIR_UNWIND}};
    XrXirBlock blocks[] = {{.count = 1}, {.first = 1, .count = 2}, {.first = 3, .count = 2, .unwind = 10},
        {.first = 5, .count = 1}, {.first = 6, .count = 1}, {.first = 7, .count = 2},
        {.first = 9, .count = 1}, {.first = 10, .count = 2}, {.first = 12, .count = 1},
        {.first = 13, .count = 1}, {.first = 14, .count = 1}, {.first = 15, .count = 2}, {.first = 17, .count = 1}};
    if (mode == TASK_SCOPE_RETURNS_OPEN || mode == TASK_SCOPE_REPEATS_OPEN) {
        ops[5] = (XrXirInstruction){.op = XR_XIR_BRANCH, .args = {0}, .targets = {6, 7}};
        ops[10] = (XrXirInstruction){.op = XR_XIR_COPY, .type = XR_XIR_BOOL, .args = {0}};
    }
    if (mode == TASK_SCOPE_REPEATS_OPEN) ops[9].targets[0] = ops[11].targets[0] = 1;
    if (mode == TASK_SCOPE_JOINS_TWICE) ops[6].targets[0] = 3;
    if (mode == TASK_SCOPE_UNWINDS_OPEN) {
        ops[13] = (XrXirInstruction){.op = XR_XIR_BRANCH, .args = {0}, .targets = {10, 11}};
        ops[15] = (XrXirInstruction){.op = XR_XIR_COPY, .type = XR_XIR_BOOL, .args = {0}};
        ops[16].targets[0] = 12;
    }
    if (mode == TASK_SCOPE_JOIN_WAITS || mode == TASK_SCOPE_JOINS_WITHOUT_TREE)
        ops[3] = (XrXirInstruction){.op = XR_XIR_COPY, .type = XR_XIR_BOOL, .args = {0}};
    if (mode == TASK_SCOPE_TREE_WITHOUT_WAIT) blocks[3].unwind = 10;
    bool tree = mode != TASK_SCOPE_WAITS_WITHOUT_TREE && mode != TASK_SCOPE_JOINS_WITHOUT_TREE;
    if (!tree) blocks[2].unwind = 0;
    XrXirFunction function = {.name = "scoped", .name_length = 6, .parameters = &parameter,
        .parameter_count = 1, .result = XR_XIR_UNIT, .blocks = blocks, .block_count = tree ? 13 : 9,
        .instructions = ops, .instruction_count = tree ? 18 : 13, .error_type = XR_XIR_NEVER};
    XrXirModule module = {.stage = XR_XIR_BUILT, .functions = &function, .function_count = 1,
        .types = &types, .linkage_kind = XR_XIR_PROGRAM};
    return xir_fixture_check(suite_context, &module, checked, diagnostic);
}
static void task_scope_exit_cases(void) {
    static const struct { XrXirStatus status; uint32_t instruction; } refused[TASK_SCOPE_EXITS] = {
        [TASK_SCOPE_RETURNS_OPEN] = {XR_XIR_BAD_TYPE, 12},
        [TASK_SCOPE_REPEATS_OPEN] = {XR_XIR_BAD_TYPE, 1},
        [TASK_SCOPE_JOINS_TWICE] = {XR_XIR_BAD_VALUE, 5},
        [TASK_SCOPE_WAITS_WITHOUT_TREE] = {XR_XIR_BAD_TYPE, 3},
        [TASK_SCOPE_JOINS_WITHOUT_TREE] = {XR_XIR_BAD_TYPE, 4},
        [TASK_SCOPE_TREE_WITHOUT_WAIT] = {XR_XIR_BAD_STRUCTURE, 5},
        [TASK_SCOPE_UNWINDS_OPEN] = {XR_XIR_BAD_TYPE, 17}};
    XrXirArtifact *checked = NULL, *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirDiagnostic diagnostic = {0};
    for (TaskScopeExit mode = TASK_SCOPE_RETURNS_OPEN; mode < TASK_SCOPE_EXITS; ++mode) {
        XrXirStatus status = task_scope_exit_check(mode, &checked, &diagnostic);
        if (status != refused[mode].status || diagnostic.instruction != refused[mode].instruction)
            fprintf(stderr, "scope exit %u status%u i%u\n", (unsigned)mode, (unsigned)status, diagnostic.instruction);
        CHECK(status == refused[mode].status && !checked && diagnostic.instruction == refused[mode].instruction);
    }
    CHECK(task_scope_exit_check(TASK_SCOPE_JOIN_WAITS, &checked, &diagnostic) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);
    checked = NULL;
    CHECK(task_scope_exit_check(TASK_SCOPE_JOINED, &checked, &diagnostic) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xir_fixture_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
    CHECK(xir_artifact_verify(lowered, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);
    puts("Task scope exits: joined on every path, never open at an end or a wait and never joined twice passed");
}
#endif // XIR_TASK_SCOPE_EXIT_CASES_H
