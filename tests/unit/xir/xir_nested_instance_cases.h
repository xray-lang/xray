/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_nested_instance_cases.h - Instances keep the promises of their definitions
 */
#ifndef XIR_NESTED_INSTANCE_CASES_H
#define XIR_NESTED_INSTANCE_CASES_H
#include "xir_construction_fixture.h"
#include "xir_nested_instance_fixture.h"
#include "xir_lower_fixture.h"
static XrXirStatus nested_instance_verify(const XrXirArtifact *closed) {
    return xir_fixture_verify_facts(suite_context, &closed->module,
        xr_xir_compile_artifact_construction(closed), NULL);
}
static void nested_instance_cases(void) {
    XrXirArtifact *checked = nested_instance_fixture(suite_context), *decoded = NULL, *closed = NULL, *lowered = NULL;
    /* A definition's bound applies to a caller that forwards its own parameter. */
    XrXirConstraint *constraint = (XrXirConstraint *)checked->module.generics[3].constraints;
    constraint->markers = XR_XIR_CONSTRAINT_SENDABLE;
    CHECK(xir_fixture_verify(suite_context, &checked->module, NULL) == XR_XIR_BAD_TYPE);
    constraint->markers = 0;
    ((XrXirFunctionIdentity *)checked->module.declarations->functions)[2].promises = XR_XIR_FUNCTION_NO_SUSPEND;
    CHECK(xir_artifact_verify(checked, NULL, NULL) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);
    uint8_t identities[5 * 48] = {0};
    put32(identities + 2 * 48 + 16, XR_XIR_FUNCTION_NO_SUSPEND);
    size_t at = 0; uint32_t matches = 0;
    for (size_t i = 64; i + sizeof(identities) <= packet.length; ++i)
        if (!memcmp(packet.bytes + i, identities, sizeof(identities))) { at = i; ++matches; }
    CHECK(matches == 1);
    /* A function that returns no iterator is not a generator. */
    put32(packet.bytes + at + 2 * 48 + 16, XR_XIR_FUNCTION_GENERATOR); digest_packet(&packet);
    rejected(packet.bytes, packet.length);
    put32(packet.bytes + at + 2 * 48 + 16, XR_XIR_FUNCTION_NO_SUSPEND); digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);
    CHECK(closed->module.function_count == 8);
    for (uint32_t f = 2; f < 6; ++f) CHECK(closed->module.functions[f].instructions[0].immediate == f + 2);
    XrXirFunctionIdentity *ids = (XrXirFunctionIdentity *)closed->module.declarations->functions;
    for (uint32_t f = 2; f < 8; ++f) {
        uint32_t promises = f < 4 ? XR_XIR_FUNCTION_NO_SUSPEND : 0;
        CHECK(ids[f].promises == promises);
        ids[f].promises ^= XR_XIR_FUNCTION_NO_SUSPEND;
        CHECK(nested_instance_verify(closed) == XR_XIR_BAD_STRUCTURE);
        ids[f].promises = promises;
    }
    XrXirProvenance *proof = (XrXirProvenance *)closed->module.provenance;
    --closed->module.function_count; --proof->count;
    CHECK(nested_instance_verify(closed) == XR_XIR_BAD_STRUCTURE);
    ++closed->module.function_count; ++proof->count;
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xir_fixture_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
    CHECK(xir_artifact_verify(lowered, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);
    puts("Nested instances: definition bounds, promises, packets and provenance passed");
}
#endif // XIR_NESTED_INSTANCE_CASES_H
