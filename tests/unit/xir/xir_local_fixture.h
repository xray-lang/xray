#include "xir_construction_fixture.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_local_fixture.h - Owned local snapshots across a branch and suspension
 *
 * KEY CONCEPT:
 *   A local place can be updated without changing an earlier read.
 */
#ifndef XIR_LOCAL_FIXTURE_H
#define XIR_LOCAL_FIXTURE_H
static XrXirArtifact *local_fixture(const XrXirCompileContext *context) {
    const XrXirType parameters[] = {XR_XIR_STRING, XR_XIR_STRING, XR_XIR_BOOL};
    const XrXirInstruction ops[] = {
        {XR_XIR_COPY, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_LOCAL_NEW, XR_XIR_STRING, {3}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {4}, {0}, 0, {0}},
        {XR_XIR_BRANCH, XR_XIR_UNIT, {2}, {1, 2}, 0, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {4, 1}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {3}, 0, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {4, 5}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {3}, 0, {0}},
        {XR_XIR_TASK_YIELD, XR_XIR_UNIT, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {4}, {0}, 0, {0}},
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {5, 12}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {13}, {0}, 0, {0}}
    };
    const XrXirBlock blocks[] = {{.count=4}, {.first=4,.count=2}, {.first=6,.count=2}, {.first=8,.count=4}};
    const XrXirFunction function = {"local", 5, parameters, 3, XR_XIR_STRING, blocks, 4, ops, 12, NULL, 0, .error_type=XR_XIR_NEVER};
    const XrXirType fault_parameters[] = {XR_XIR_STRING, XR_XIR_STRING, XR_XIR_I64};
    const XrXirInstruction fault_ops[] = {
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {0, 1}, {0}, 0, {0}},
        {XR_XIR_LOCAL_NEW, XR_XIR_STRING, {3}, {0}, 0, {0}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 7, {0}},
        {XR_XIR_DIV_INT, XR_XIR_I64, {5, 2}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {6}, {0}, 0, {0}}
    };
    const XrXirBlock fault_block = {.count=5};
    const XrXirInstruction phi_ops[] = {
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 1, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {1}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_STRING, {0, 4}, {0}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_STRING, {4, 4}, {0}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_I64, {8, 4}, {0}, 0, {0}},
        {XR_XIR_LT_INT, XR_XIR_BOOL, {8, 2}, {0}, 0, {0}},
        {XR_XIR_BRANCH, XR_XIR_UNIT, {9}, {2, 3}, 0, {0}},
        {XR_XIR_TASK_YIELD, XR_XIR_UNIT, {0}, {0}, 0, {0}},
        {XR_XIR_ADD_INT, XR_XIR_I64, {8, 4}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {1}, 0, {0}},
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {6, 7}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {14}, {0}, 0, {0}}
    };
    const uint32_t phi_inputs[] = {0, 0, 2, 7, 0, 1, 2, 6, 0, 3, 2, 12};
    const XrXirBlock phi_blocks[] = {{.count=3}, {.first=3,.count=5}, {.first=8,.count=3}, {.first=11,.count=2}};
    const XrXirInstruction initialization_ops[] = {
        {XR_XIR_LOCAL_UNINIT, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_BRANCH, XR_XIR_UNIT, {2}, {1, 2}, 0, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {3, 1}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {3}, 0, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {3, 0}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {3}, 0, {0}},
        {XR_XIR_TASK_YIELD, XR_XIR_UNIT, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {3}, {0}, 0, {0}},
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {0, 10}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {11}, {0}, 0, {0}}
    };
    const XrXirBlock initialization_blocks[] = {{.count=2},{.first=2,.count=2},{.first=4,.count=2},{.first=6,.count=4}};
    const XrXirInstruction reset_ops[] = {
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 1, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {1}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_STRING, {0, 4}, {0}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_STRING, {4, 4}, {0}, 0, {0}},
        {XR_XIR_PHI, XR_XIR_I64, {8, 4}, {0}, 0, {0}},
        {XR_XIR_LT_INT, XR_XIR_BOOL, {8, 2}, {0}, 0, {0}},
        {XR_XIR_BRANCH, XR_XIR_UNIT, {9}, {2, 3}, 0, {0}},
        {XR_XIR_LOCAL_UNINIT, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {6, 7}, {0}, 0, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {11, 12}, {0}, 0, {0}},
        {XR_XIR_TASK_YIELD, XR_XIR_UNIT, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {11}, {0}, 0, {0}},
        {XR_XIR_ADD_INT, XR_XIR_I64, {8, 4}, {0}, 0, {0}},
        {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {1}, 0, {0}},
        {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {6, 7}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {18}, {0}, 0, {0}}
    };
    const uint32_t reset_inputs[] = {0, 0, 2, 7, 0, 1, 2, 6, 0, 3, 2, 16};
    const XrXirBlock reset_blocks[] = {{.count=3}, {.first=3,.count=5}, {.first=8,.count=7}, {.first=15,.count=2}};
    const XrXirFunction functions[] = {function,
        {"fault", 5, fault_parameters, 3, XR_XIR_I64, &fault_block, 1, fault_ops, 5, NULL, 0, .error_type=XR_XIR_NEVER},
        {"swap", 4, fault_parameters, 3, XR_XIR_STRING, phi_blocks, 4, phi_ops, 13, phi_inputs, 12, .error_type=XR_XIR_NEVER},
        {"initialize", 10, parameters, 3, XR_XIR_STRING, initialization_blocks, 4, initialization_ops, 10, NULL, 0, .error_type=XR_XIR_NEVER},
        {"reset", 5, fault_parameters, 3, XR_XIR_STRING, reset_blocks, 4, reset_ops, 17, reset_inputs, 12, .error_type=XR_XIR_NEVER}};
    const XrXirModule built = {XR_XIR_BUILT, functions, 5, NULL, NULL, NULL, NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL;
    CHECK(xir_fixture_check(context, &built, &checked, NULL) == XR_XIR_OK);
    return checked;
}
#endif
