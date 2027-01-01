/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "base/xresource_limits.h"
#include "xir/xxir_channel_select_arm.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_construction_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include "xir/xxir_internal.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

#define CONSTRUCTED(index) ((XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + (index)))
static const XrXirType TX = CONSTRUCTED(0), RX = CONSTRUCTED(1), CLOSED = CONSTRUCTED(2), SEND = CONSTRUCTED(3),
    NULLABLE = CONSTRUCTED(4), RESULT = CONSTRUCTED(5);
typedef enum SelectCase { VALID, RECV_ON_TX, SEND_ON_RX, CLOSED_ON_TX, CLOSED_ON_I64, WRONG_MESSAGE, LEGACY } SelectCase;

static void check_case(XrXirCompileContext *context, SelectCase variant) {
    XrXirCallableParameter closed[] = {{.type = RX}};
    XrXirCallableParameter send[] = {{.type = TX}, {.type = XR_XIR_I64}};
    XrXirCallableParameter result[] = {{.type = XR_XIR_I64}, {.type = NULLABLE},
        {.type = NULLABLE}, {.type = NULLABLE}};
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_SENDER, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_RECEIVER, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_TUPLE, .parameters = closed, .parameter_count = 1},
        {.kind = XR_XIR_TYPE_TUPLE, .parameters = send, .parameter_count = 2},
        {.kind = XR_XIR_TYPE_NULLABLE, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_TUPLE, .parameters = result, .parameter_count = 4}
    };
    XrXirType parameters[] = {RX, CLOSED, SEND};
    switch (variant) {
        case VALID: break;
        case RECV_ON_TX: parameters[0] = TX; break;
        case SEND_ON_RX: send[0].type = RX; break;
        case CLOSED_ON_TX: closed[0].type = TX; break;
        case CLOSED_ON_I64: closed[0].type = XR_XIR_I64; break;
        case WRONG_MESSAGE: send[1].type = XR_XIR_BOOL; break;
        case LEGACY: nodes[1].kind = XR_XIR_TYPE_CHANNEL; break;
    }
    XrXirTypes types = {.nodes = nodes, .count = 6};
    uint32_t operands[] = {0, 1, 2};
    XrXirInstruction ops[] = {
        {.op = XR_XIR_CHANNEL_SELECT, .type = RESULT, .args = {0, 3}},
        {.op = XR_XIR_RETURN, .args = {3}}
    };
    XrXirBlock block = {.count = 2};
    XrXirFunction function = {.name = "choose", .name_length = 6, .parameters = parameters,
        .parameter_count = 3, .result = RESULT, .error_type = XR_XIR_NEVER, .instructions = ops,
        .instruction_count = 2, .blocks = &block, .block_count = 1, .operands = operands, .operand_count = 3};
    XrXirModule module = {.stage = XR_XIR_BUILT, .functions = &function, .function_count = 1, .types = &types};
    XrXirConstruction *facts = NULL;
    XrXirArtifact *checked = NULL;
    XrXirStatus status = xr_xir_compile_types_structure_verify(context, &types);
    if (status == XR_XIR_OK) status = xir_construction_project(context, &types, &(XrXirSlotFacts){0}, &facts, NULL);
    if (status == XR_XIR_OK) status = xir_check(context, &module, facts, &checked, NULL, NULL);
    if (variant == VALID || variant == CLOSED_ON_TX) {
        CHECK(status == XR_XIR_OK && checked);
        XrXirCheckedPacket packet = {0};
        XrXirArtifact *read = NULL;
        CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &read, NULL) == XR_XIR_OK);
        const XrXirModule *received = xr_xir_compile_artifact_module(read);
        const XirChannelSelectOperandKind expected[] = {
            XIR_SELECT_OPERAND_RECEIVE, XIR_SELECT_OPERAND_CLOSED, XIR_SELECT_OPERAND_SEND};
        for (uint32_t i = 0; i < 3; ++i) {
            XirChannelSelectOperandKind kind;
            CHECK(xir_channel_select_operand_type(received->types, received->functions[0].parameters[i], &kind)
                == (i == 2 || (i == 1 && variant == CLOSED_ON_TX) ? TX : RX));
            CHECK(kind == expected[i]);
        }
        xr_xir_compile_checked_packet_free(&packet);
        xr_xir_compile_artifact_free(read);
    } else {
        CHECK(status == XR_XIR_BAD_TYPE && !checked);
    }
    xr_xir_compile_artifact_free(checked);
    xr_xir_compile_construction_free(facts);
}

int main(void) {
    XrXirCompileContext context = {.limits = xr_xir_compile_default_limits()};
    const XrCompileResourceLimits limits = XR_RESOURCE_DEFAULT_COMPILER_LIMITS;
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    for (int variant = VALID; variant <= LEGACY; ++variant) check_case(&context, (SelectCase)variant);
    xr_compile_resources_release(context.resources);
    return 0;
}
