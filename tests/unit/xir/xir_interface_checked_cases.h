/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_interface_checked_cases.h - Owned interface packets and hostile metadata
 */
#ifndef XIR_INTERFACE_CHECKED_CASES_H
#define XIR_INTERFACE_CHECKED_CASES_H
#include "xir_construction_fixture.h"
#include "types/xty_interface.h"
#include "xir_lower_fixture.h"

static XrXirArtifact *interface_checked_fixture(const XrXirCompileContext *context) {
    XrXirConstraint constraint = {0};
    XrXirType parameter = (XrXirType) XR_XIR_TYPE_PARAMETER_BASE, concrete = XR_XIR_I64;
    XrXirTypeNode signature = {0};
    signature.kind = XR_XIR_TYPE_CALLABLE;signature.element=XR_XIR_NEVER;signature.flags = XR_XIR_CALLABLE_NO_SUSPEND; signature.result = parameter; signature.parameter_span = 1;
    XrXirInterfaceMethod method = {{"measure",7}, (XrXirType) XR_XIR_CONSTRUCTED_TYPE_BASE, 0,0,NULL};
    XrXirInterfaceApplication parents[] = {{0,&parameter,1}, {0,&concrete,1}};
    XrXirInterfaceDeclaration declarations[] = {
        {{"alpha",5},{"Measure",7},1,&constraint,1,NULL,0,&method,1},
        {{"alpha",5},{"Child",5},1,&constraint,1,parents,1,NULL,0},
        {{"other",5},{"Concrete",8},1,NULL,0,parents+1,1,NULL,0}};
    XrXirInterfaceTable table = {declarations,3};
    XrXirTypes types = {&signature,1,NULL,&table};
    XrXirInstruction ops[] = {
        {XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},41,{0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0,{0}}};
    XrXirBlock block = {.count=2};
    XrXirInstruction init = {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0,{0}};
    XrXirBlock init_block = {.count=1};
    XrXirFunction functions[] = {
        {"main",4,NULL,0,XR_XIR_I64,&block,1,ops,2,NULL,0,.error_type=XR_XIR_NEVER},
        {"init",4,NULL,0,XR_XIR_UNIT,&init_block,1,&init,1,NULL,0,.error_type=XR_XIR_NEVER},
        {"init",4,NULL,0,XR_XIR_UNIT,&init_block,1,&init,1,NULL,0,.error_type=XR_XIR_NEVER}};
    uint32_t dependency = 0;
    XrXirSourceModule modules[] = {{"alpha",5,NULL,0,1, 0,XR_XIR_MODULE_FRESH_STORAGE},{"other",5,&dependency,1,2, 0,XR_XIR_MODULE_FRESH_STORAGE}};
    XrXirFunctionIdentity identities[] = {{.exported=1},{0},{.module=1}};
    XrXirDeclarations program = {.modules=modules, .module_count=2, .functions=identities, .slots=NULL, .slot_count=0, .literals=NULL, .literal_count=0, .root_module=0, .entry_function=0, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    XrXirModule module = {XR_XIR_BUILT,functions,3,&program,NULL,&types,NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *artifact = NULL;
    CHECK(xir_fixture_check(context, &module, &artifact, NULL) == XR_XIR_OK);
    return artifact;
}
static size_t interface_packet_name_end(const XrXirCheckedPacket *packet,
    const char *name, size_t length) {
    size_t end = 0; unsigned matches = 0;
    for (size_t at = 64; at + length <= packet->length; ++at)
        if (!memcmp(packet->bytes + at,name,length)) { end = at + length; ++matches; }
    CHECK(matches == 1); return end;
}
static void interface_packet_attack(XrXirCheckedPacket *packet, size_t at, uint32_t value) {
    CHECK(at + 4 <= packet->length);
    uint8_t saved[4]; memcpy(saved,packet->bytes + at,4);
    put32(packet->bytes + at,value); digest_packet(packet);
    rejected(packet->bytes,packet->length);
    memcpy(packet->bytes + at,saved,4); digest_packet(packet);
}
static void interface_checked_cases(void) {
    XrXirArtifact *source = interface_checked_fixture(suite_context), *decoded = NULL;
    XrXirCheckedPacket packet = {0}, second = {0};
    CHECK(xr_xir_compile_checked_write(source, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(source);source=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(decoded, &second, NULL) == XR_XIR_OK);
    CHECK(packet.length == second.length && !memcmp(packet.bytes,second.bytes,packet.length));
    xr_xir_compile_checked_packet_free(&second);
    size_t measure = interface_packet_name_end(&packet,"Measure",7);
    size_t child = interface_packet_name_end(&packet,"Child",5);
    size_t concrete = interface_packet_name_end(&packet,"Concrete",8);
    size_t method = interface_packet_name_end(&packet,"measure",7);
    interface_packet_attack(&packet,8,XR_XIR_CHECKED_SCHEMA - 1);
    interface_packet_attack(&packet,12,XR_XIR_CHECKED_CONTRACT - 1);
    interface_packet_attack(&packet,measure,2);
    interface_packet_attack(&packet,measure + 8,UINT32_MAX);
    interface_packet_attack(&packet,child + 20,UINT32_MAX);
    interface_packet_attack(&packet,child + 20,1);
    interface_packet_attack(&packet,concrete + 20,XR_XIR_UNIT);
    interface_packet_attack(&packet,method,XR_XIR_I64);
    interface_packet_attack(&packet,method + 4,1);
    for (size_t length = 64; length < packet.length; ++length) {
        size_t original = packet.length; packet.length = length;
        put32(packet.bytes + 24,(uint32_t)(length - 64)); digest_packet(&packet);
        rejected(packet.bytes,length); packet.length = original;
    }
    put32(packet.bytes + 24,(uint32_t)(packet.length - 64)); digest_packet(&packet);
    for (unsigned i = 0; i < 2; ++i) {
        XrXirCompileContext budget = consumer_context_default(); XrXirArtifact *failed = NULL;
        if (i == 0) budget.limits.parameters = 1;
        if (i == 1) budget = consumer_context_limits((XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE,consumer_context_stats(&budget).held_bytes,true});
        CHECK(xr_xir_compile_checked_read(&budget, packet.bytes, packet.length, &failed, NULL) == (i?XR_XIR_MEMORY_LIMIT:XR_XIR_BUDGET));
        CHECK(!failed);
    }
    memset(packet.bytes,0xcc,packet.length); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xir_artifact_verify(decoded, NULL, NULL) == XR_XIR_OK);
    const XrXirInterfaceTable *table = xr_xir_compile_artifact_module(decoded)->types->interfaces;
    CHECK(table && table->count == 3);
    const XrXirTypeNode *signature = xr_xir_callable_signature(
        xr_xir_compile_artifact_module(decoded)->types, table->declarations[0].methods[0].signature);
    CHECK(signature && signature->flags == XR_XIR_CALLABLE_NO_SUSPEND);
    CHECK(table->declarations[0].name.length == 7 && !memcmp(table->declarations[0].name.bytes,"Measure",7));
    CHECK(table->declarations[0].methods[0].name.length == 7);
    CHECK(!memcmp(table->declarations[0].methods[0].name.bytes,"measure",7));
    CHECK(table->declarations[1].parents[0].arguments[0] == XR_XIR_TYPE_PARAMETER_BASE);
    CHECK(table->declarations[2].parents[0].arguments[0] == XR_XIR_I64);
    XrXirArtifact *closed = NULL, *lowered = NULL;
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    const XrXirModule *projected = xr_xir_compile_artifact_module(closed);
    CHECK(!projected->types || !projected->types->interfaces);
    CHECK(projected->provenance && projected->functions[0].instructions[0].immediate == 41);
    CHECK(xir_artifact_verify(closed, NULL, NULL) == XR_XIR_OK);
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xir_fixture_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    CHECK(xir_artifact_verify(lowered, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);lowered=NULL; xr_xir_compile_artifact_free(closed);closed=NULL;
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
}
#endif // XIR_INTERFACE_CHECKED_CASES_H
