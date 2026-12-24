/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_array_checked_cases.h - Rehashed Array packets do not grant place authority
 *
 * KEY CONCEPT:
 *   Fixed wire offsets attack the semantic reader independently of producers.
 */
#ifndef XIR_ARRAY_CHECKED_CASES_H
#define XIR_ARRAY_CHECKED_CASES_H
#include "xir_construction_fixture.h"
#include "xir_array_metadata_fixture.h"

static void array_checked_const_slot(XrXirCheckedPacket *packet, size_t entry, size_t slot) {
    /* A valid const Array slot must precede the hostile write; a Cell with
     * mutable=0 would fail declaration admission before testing authority. */
    size_t init=packet_function(packet,0).instructions;
    put32(packet->bytes + init + 40, XR_XIR_COPY);
    put32(packet->bytes + init + 40 + 4, 256);
    put32(packet->bytes + slot + 4, 256);
    put32(packet->bytes + slot + 8, 0);
    for (uint32_t i = 6; i <= 7; ++i) {
        put32(packet->bytes + entry + i * 40, XR_XIR_SLOT_PLACE);
        put32(packet->bytes + entry + i * 40 + 4, 256);
        put32(packet->bytes + entry + i * 40 + 8, 0);
    }
    digest_packet(packet);
    XrXirCompileContext probe = consumer_context_ephemeral(
        (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true});
    const XrCompileResourceStats baseline = consumer_context_stats(&probe);
    XrXirArtifact *decoded = NULL;
    CHECK(xr_xir_compile_checked_read(&probe, packet->bytes, packet->length, &decoded, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded); decoded = NULL;
    consumer_context_ephemeral_free(&probe, baseline);
}

static void array_checked_cases(void) {
    XirArrayMetadataFixture f; xir_array_metadata_init(&f);
    XrXirArtifact *checked = NULL, *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xir_fixture_check(suite_context, &f.module, &checked, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL; memset(&f, 0xCC, sizeof(f));
    CheckedPacketFunction init_row=packet_function(&packet,0),entry_row=packet_function(&packet,1);
    CHECK(init_row.instruction_count==4 && entry_row.instruction_count==15 && entry_row.operand_count==5);
    const size_t init=init_row.instructions,entry=entry_row.instructions,operands=entry_row.operands,slot=packet_slots(&packet);
    CHECK(packet.bytes[entry] == XR_XIR_CONST_INT && packet.bytes[init + 40] == XR_XIR_CELL_NEW &&
        packet.bytes[entry + 2 * 40] == XR_XIR_ARRAY_NEW && packet.bytes[operands + 8] == 3);
    CHECK(packet.bytes[entry + 6 * 40] == XR_XIR_SLOT_LOAD &&
        packet.bytes[entry + 7 * 40] == XR_XIR_CELL_PLACE && packet32(&packet, slot + 4) == 257);
    uint8_t *original=xr_malloc(packet.length);CHECK(original);memcpy(original,packet.bytes,packet.length);
    for (uint32_t attack = 0; attack < 19; ++attack) {
        if (attack == 0) put32(packet.bytes + entry + 2 * 40, XR_XIR_OP_COUNT);
        if (attack == 1) put32(packet.bytes + entry + 2 * 40 + 4, 257);
        if (attack == 2) put32(packet.bytes + entry + 2 * 40 + 8, 1);
        if (attack == 3) put32(packet.bytes + entry + 10 * 40 + 12, 2);
        if (attack == 4) put32(packet.bytes + operands + 8, 2);
        if (attack == 5) put32(packet.bytes + operands + 16, 13);
        if (attack == 6) put32(packet.bytes + entry + 5 * 40 + 8, 2);
        if (attack == 7) put32(packet.bytes + entry + 6 * 40 + 24, 999);
        if (attack == 8) put32(packet.bytes + entry + 13 * 40 + 12, 1);
        if (attack == 9) put32(packet.bytes + entry + 9 * 40 + 4, XR_XIR_BOOL);
        if (attack == 10) put32(packet.bytes + entry + 9 * 40 + 12, UINT32_MAX);
        if (attack == 11 || attack == 12) {
            put32(packet.bytes + entry + 12 * 40, attack == 11 ? XR_XIR_COPY : XR_XIR_PLACE_READ);
            put32(packet.bytes + entry + 12 * 40 + 4, 256);
            /* A place is not a value to copy, and a value is not a place to read. */
            put32(packet.bytes + entry + 12 * 40 + 8, attack == 11 ? 5 : 2);
            put32(packet.bytes + entry + 12 * 40 + 12, 0);
        }
        if (attack == 13) {
            put32(packet.bytes + entry + 12 * 40, XR_XIR_PLACE_WRITE);
            put32(packet.bytes + entry + 12 * 40 + 4, XR_XIR_UNIT);
            put32(packet.bytes + entry + 12 * 40 + 8, 4);
            put32(packet.bytes + entry + 12 * 40 + 12, 5);
        }
        if (attack == 14) put32(packet.bytes + entry + 14 * 40 + 8, 5);
        if (attack == 15) put32(packet.bytes + slot + 8, 257);
        if (attack == 16) {
            array_checked_const_slot(&packet, entry, slot);
            put32(packet.bytes + operands + 8, 6);
        }
        if (attack == 17) put32(packet.bytes + entry + 6 * 40 + 8, 1);
        if (attack == 18) put32(packet.bytes + init + 8, 1);
        digest_packet(&packet);
        rejected(packet.bytes, packet.length);
        memcpy(packet.bytes,original,packet.length);
    }
    xr_free(original);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    memset(packet.bytes, 0xCC, packet.length); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_specialize(decoded,&closed,NULL, NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL;
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirFunctionLayout *layout = xr_xir_compile_artifact_layout(lowered, 1);
    CHECK(layout->offsets[5] == UINT32_MAX && layout->offsets[7] == UINT32_MAX &&
        layout->offsets[6] != UINT32_MAX && layout->owned_count == 4 && layout->outgoing_count == 2);
    xr_xir_compile_artifact_free(lowered);lowered=NULL;
}
#endif // XIR_ARRAY_CHECKED_CASES_H
