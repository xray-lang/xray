/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_array_stage_cases.h - Array roles, frozen layouts and hostile metadata
 *
 * KEY CONCEPT:
 *   Logical places never gain ordinary ownership through a forged use.
 */
#ifndef XIR_ARRAY_STAGE_CASES_H
#define XIR_ARRAY_STAGE_CASES_H
#include "xir_construction_fixture.h"
#include "xir_array_metadata_fixture.h"
#include "xir/xxir_operand_roles.h"

static void array_stage_immutable_slot(XirArrayMetadataFixture *f) {
    XrXirType array = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    f->slot.mutable = 0;
    f->ops[10] = (XrXirInstruction){XR_XIR_PLACE_READ, array, {5}, {0}, 0, {0}};
}

static void array_stage_slot_place(void) {
    XirArrayMetadataFixture f; xir_array_metadata_init(&f); array_stage_immutable_slot(&f);
    XrXirCompileContext context = stage_context_default();
    CHECK(xir_fixture_verify(&context, &f.module, NULL) == XR_XIR_OK);
    CHECK(xr_xir_place_kind(&f.functions[1], 5) == XR_XIR_PLACE_SLOT);
    CHECK(xr_xir_place_kind(&f.functions[1], 10) == XR_XIR_PLACE_NONE);
}

static void array_stage_layout(void) {
    XirArrayMetadataFixture f; xir_array_metadata_init(&f);
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
    CHECK(xr_xir_place_kind(&f.functions[1], 3) == XR_XIR_PLACE_LOCAL);
    CHECK(xr_xir_place_kind(&f.functions[1], 4) == XR_XIR_PLACE_NONE);
    CHECK(xr_xir_is_cell_root(&f.types, &f.functions[1], 4));
    CHECK(xr_xir_place_kind(&f.functions[1], 5) == XR_XIR_PLACE_SLOT);
    CHECK(!xr_xir_is_cell_root(&f.types, &f.functions[1], 5));
    for (uint32_t place = 4; place <= 5; ++place)
        CHECK(xr_xir_place_type(&f.types, &f.functions[1], place) == (XrXirType) 256);
    CHECK(!xr_xir_is_cell_root(&f.types, &f.functions[1], 3));
    array_stage_slot_place();
    CHECK(xr_xir_place_kind(&f.functions[1], UINT32_MAX) == XR_XIR_PLACE_NONE);
    CHECK(xr_xir_place_kind(&f.functions[2], 0) == XR_XIR_PLACE_NONE);
    XrXirArtifact *checked = NULL, *lowered = NULL;
    CHECK(xir_fixture_check(&stage_context, &f.module, &checked, NULL) == XR_XIR_OK);
    memset(&f, 0xCC, sizeof(f));
    CHECK(xr_xir_compile_lower(checked, &fixture_target, NULL, &lowered, NULL) == XR_XIR_OK);
    const XrXirFunctionLayout *layout = xr_xir_compile_artifact_layout(lowered, 1);
    const XrXirModule *module = xr_xir_compile_artifact_module(lowered);
    const XrXirFunction *function = &module->functions[1];
    CHECK(layout->slot_count == function->parameter_count + function->instruction_count);
    CHECK(layout->outgoing_count == function->instructions[2].args[1]);
    uint32_t owned_values = 0;
    uint64_t storage_end = 0;
    for (uint32_t value = 0; value < layout->slot_count; ++value) {
        XrXirPlaceKind place = xr_xir_place_kind(function, value);
        if (place != XR_XIR_PLACE_NONE && place != XR_XIR_PLACE_LOCAL) {
            CHECK(layout->offsets[value] == UINT32_MAX); continue;
        }
        XrXirType type = xr_xir_operand_type(function, value);
        XrXirLayout physical = {0};
        CHECK(xr_xir_compile_layout(&stage_context, module->types, type,
            &fixture_target, XR_XIR_LAYOUT_FRAME, &physical) == XR_XIR_OK);
        uint32_t offset = layout->offsets[value];
        if (physical.size) {
            CHECK(offset != UINT32_MAX && physical.alignment && offset % physical.alignment == 0);
            CHECK(offset <= layout->frame_bytes && physical.size <= layout->frame_bytes - offset);
            CHECK(offset >= storage_end);
            storage_end = (uint64_t) offset + physical.size;
        } else CHECK(offset == UINT32_MAX);
        if (xr_xir_type_is_owned(module->types, type)) {
            CHECK(owned_values < layout->owned_count && layout->owned_offsets[owned_values] == offset);
            ++owned_values;
        }
    }
    CHECK(owned_values == layout->owned_count && owned_values);
    CHECK(xr_xir_compile_artifact_module(lowered)->functions[1].instructions[3].op == XR_XIR_LOCAL_NEW);
    uint32_t *offsets = (uint32_t *) layout->offsets;
    uint32_t saved_place = offsets[5], saved_owned = layout->owned_offsets[0];
    offsets[5] = offsets[0];
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_BAD_LAYOUT);
    offsets[5] = saved_place;
    uint32_t *owned = (uint32_t *) layout->owned_offsets;
    owned[0] = UINT32_MAX;
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_BAD_LAYOUT);
    owned[0] = saved_owned;
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered); lowered = NULL;
    xr_xir_compile_artifact_free(checked);
}

static void array_stage_frame_limits(void) {
    XirArrayMetadataFixture f;
    XrXirArtifact *checked = NULL, *lowered = NULL;
    for (uint64_t frame = 103; frame <= 104; ++frame) {
        xir_array_metadata_init(&f);
        XrXirCompileContext context = stage_context_default(); context.limits.frame_bytes = frame;
        CHECK(xir_fixture_check(&context, &f.module, &checked, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_artifact_context(checked)->limits.frame_bytes == frame);
        CHECK(xr_xir_compile_lower(checked, &fixture_target, NULL, &lowered, NULL) ==
            (frame == 103 ? XR_XIR_BUDGET : XR_XIR_OK));
        CHECK((lowered != NULL) == (frame == 104));
        xr_xir_compile_artifact_free(lowered); lowered = NULL;
        xr_xir_compile_artifact_free(checked); checked = NULL;
    }
}

static void array_stage_attacks(void) {
    for (uint32_t attack = 0; attack < 30; ++attack) {
        XirArrayMetadataFixture f; xir_array_metadata_init(&f);
        XrXirType array = (XrXirType) 256;
        if (attack == 0) f.ops[2].type = XR_XIR_STRING;
        if (attack == 1) f.ops[4].type = array;
        if (attack == 2) f.ops[4].args[0] = 2;
        if (attack == 3) f.ops[5].immediate = 1;
        if (attack == 4) f.ops[5].type = (XrXirType) 258;
        if (attack == 5) f.ops[7].args[1] = 2;
        if (attack == 6) f.ops[2].args[0] = 1;
        if (attack == 7) f.ops[7].args[0] = 1;
        if (attack == 8) f.functions[1].operand_count = 6;
        if (attack == 9) f.operands[2] = 2;
        if (attack == 10) f.operands[0] = 5;
        if (attack == 11) f.ops[9].args[0] = 2;
        if (attack == 12) f.ops[5] = (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 0, {0}};
        if (attack == 13) f.ops[6].type = XR_XIR_BOOL;
        if (attack == 14) f.operands[4] = 2;
        if (attack == 15) f.ops[5].targets[0] = 1;
        if (attack == 16) f.ops[11].args[1] = 1;
        if (attack == 17) { array_stage_immutable_slot(&f); f.operands[2] = 5; }
        if (attack == 18) f.ops[9] = (XrXirInstruction) {XR_XIR_COPY, array, {3}, {0}, 0, {0}};
        if (attack == 19) f.ops[9] = (XrXirInstruction) {XR_XIR_PLACE_READ, array, {2}, {0}, 0, {0}};
        if (attack == 20) {
            f.functions[1].operand_count = 2;
            f.ops[7] = (XrXirInstruction) {XR_XIR_PLACE_READ, array, {3}, {0}, 0, {0}};
            f.ops[8] = (XrXirInstruction) {XR_XIR_COPY, array, {7}, {0}, 0, {0}};
            f.ops[9] = (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {5, 8}, {0}, 0, {0}};
            CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
            f.ops[9].op = XR_XIR_PLACE_INIT; /* Only the module initializer publishes. */
        }
        if (attack == 21) {
            f.ops[11] = (XrXirInstruction) {XR_XIR_LOCAL_NEW, XR_XIR_I64, {0}, {0}, 0, {0}};
            f.ops[12].args[0] = 0;
            XrXirArtifact *valid = NULL;
            CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
            CHECK(xir_fixture_check(&stage_context, &f.module, &valid, NULL) == XR_XIR_OK && valid);
            xr_xir_compile_artifact_free(valid);
            f.ops[12].args[0] = 11;
        }
        if (attack == 22) f.ops[9] = (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {4, 3}, {0}, 0, {0}};
        if (attack == 23) f.ops[9] = (XrXirInstruction) {XR_XIR_LOCAL_NEW, array, {3}, {0}, 0, {0}};
        if (attack == 24 || attack == 25) {
            f.functions[1].operand_count = 6; f.operands[5] = 3;
            f.ops[9] = (XrXirInstruction) {attack == 24 ? XR_XIR_CALL : XR_XIR_FUNCTION_REF,
                attack == 24 ? XR_XIR_I64 : (XrXirType) 258, {5, 1}, {0}, 2, {0}};
        }
        if (attack == 26) f.operands[4] = 10;
        if (attack == 27) f.ops[6].args[1] = UINT32_MAX;
        if (attack == 28) f.ops[2].immediate = 1;
        if (attack == 29) f.init[0].args[0] = 1;
        XrXirStatus status = xir_fixture_verify(&stage_context, &f.module, NULL);
        if (status == XR_XIR_OK) fprintf(stderr, "array metadata attack accepted: %u\n", attack);
        CHECK(status != XR_XIR_OK);
        XrXirArtifact *artifact = NULL;
        CHECK(xir_fixture_check(&stage_context, &f.module, &artifact, NULL) != XR_XIR_OK && !artifact);
    }
    XirArrayMetadataFixture f; xir_array_metadata_init(&f);
    f.operands[2] = 5; /* The mutable slot is a writable receiver itself. */
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
    f.ops[7].args[0] = 2; /* The binding took this owner. */
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_BAD_VALUE);
    f.ops[7].args[0] = 4;
    array_stage_immutable_slot(&f); f.operands[2] = 3;
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
    f.ops[11].args[0] = 10; /* Ordinary values remain readable snapshots. */
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
}

static void array_phi_place_rejection(void) {
    XirArrayMetadataFixture f; xir_array_metadata_init(&f);
    XrXirBlock blocks[] = {{.count=4}, {.first=4,.count=1}, {.first=5,.count=1}, {.first=6,.count=3}};
    f.ops[0] = (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}};
    f.ops[1] = (XrXirInstruction) {XR_XIR_ARRAY_NEW, (XrXirType) 256, {0}, {0}, 0, {0}};
    f.ops[2] = (XrXirInstruction) {XR_XIR_LOCAL_UNINIT, (XrXirType) 256, {0}, {0}, 0, {0}};
    f.ops[3] = (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {0}, {1, 2}, 0, {0}};
    f.ops[4] = (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {3}, 0, {0}};
    f.ops[5] = f.ops[4];
    f.ops[6] = (XrXirInstruction) {XR_XIR_PHI, (XrXirType) 256, {0, 4}, {0}, 0, {0}};
    f.ops[7] = (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {6}, {0}, 0, {0}};
    f.ops[8] = (XrXirInstruction) {XR_XIR_RETURN, XR_XIR_UNIT, {7}, {0}, 0, {0}};
    f.functions[1].blocks = blocks; f.functions[1].block_count = 4;
    f.functions[1].instruction_count = 9; f.functions[1].operand_count = 4;
    f.operands[0] = 1; f.operands[1] = 1; f.operands[2] = 2; f.operands[3] = 1;
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_OK);
    f.operands[1] = 2;
    CHECK(xir_fixture_verify(&stage_context, &f.module, NULL) == XR_XIR_BAD_VALUE);
}

static void array_compact_layout(void) {
    const XrXirType types[] = {XR_XIR_BOOL, XR_XIR_I8, XR_XIR_U8, XR_XIR_I16, XR_XIR_U16,
        XR_XIR_I32, XR_XIR_U32, XR_XIR_I64, XR_XIR_U64, XR_XIR_F32, XR_XIR_F64,
        XR_XIR_STRING, (XrXirType) 259, (XrXirType) 256, (XrXirType) 258};
    const uint32_t widths[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 8, 8, 8, 8};
    XirArrayMetadataFixture f; xir_array_metadata_init(&f);
    XrXirTypeNode nodes[4]; memcpy(nodes, f.nodes, sizeof(f.nodes));
    nodes[3] = (XrXirTypeNode) {XR_XIR_TYPE_ATOMIC, XR_XIR_I64, NULL, 0, XR_XIR_UNIT, 0, 0, {0}};
    f.types.nodes = nodes; f.types.count = 4;
    CHECK(xr_xir_compile_types_structure_verify(&stage_context, &f.types) == XR_XIR_OK);
    XrXirLayout retired = {77, 88};
    CHECK(xr_xir_compile_layout(&stage_context, &f.types, (XrXirType) 4,
        &fixture_target, XR_XIR_LAYOUT_STORAGE, &retired) == XR_XIR_BAD_LAYOUT);
    CHECK(retired.size == 77 && retired.alignment == 88);
    for (uint32_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        XrXirLayout layout = {0};
        CHECK(xr_xir_compile_layout(&stage_context, &f.types, types[i], &fixture_target, XR_XIR_LAYOUT_STORAGE, &layout) == XR_XIR_OK);
        CHECK(layout.size == widths[i] && layout.alignment == widths[i]);
        CHECK(xr_xir_compile_layout(&stage_context, &f.types, types[i], &fixture_target, XR_XIR_LAYOUT_BOXED, &layout) == XR_XIR_OK);
        CHECK(layout.size == 16 && layout.alignment == 8);
    }
}

static void array_metadata_cases(void) {
    array_stage_layout(); array_stage_attacks(); array_phi_place_rejection(); array_compact_layout();
}
#endif // XIR_ARRAY_STAGE_CASES_H
