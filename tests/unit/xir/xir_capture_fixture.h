/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_capture_fixture.h - Generic capture prefixes and nested resumable closures
 *
 * KEY CONCEPT:
 *   Captured values cross Checked serialization before any runtime owner exists.
 */
#ifndef XIR_CAPTURE_FIXTURE_H
#define XIR_CAPTURE_FIXTURE_H
#include "xir_construction_fixture.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_generic.h"
#include "types/xty_pool.h"
#include "xir_error_fixture.h"
static XrXirArtifact *capture_checked(const XrXirCompileContext *context, bool throwing) {
    XrXirType fn = (XrXirType) 256, t = (XrXirType) XR_XIR_TYPE_PARAMETER_BASE;
    XrXirCallableParameter input = {XR_XIR_STRING,0,0};
    XrXirTypeNode signature = {XR_XIR_TYPE_CALLABLE, throwing?XR_XIR_ERROR:XR_XIR_NEVER,
        &input,1,XR_XIR_STRING,XR_XIR_CALLABLE_ROOT_UNRESOLVED,0, {0}};
    ErrorFixture error; error_fixture_init(&error,false);
    error.declaration.module = (XrXirLiteral){"root",4};
    XrXirTypeNode nodes[] = {signature,error.node};
    XrXirTypes types = {nodes,2,&error.table, NULL};
    XrXirInstruction init[] = {{XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0, {0}}};
    XrXirInstruction root[] = {{XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},17, {0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0, {0}}};
    XrXirInstruction make[] = {{XR_XIR_CONST_STRING,XR_XIR_STRING,{0},{0},0, {0}},
        {XR_XIR_FUNCTION_REF,fn,{0,1},{0},5, {0,1}},
        {XR_XIR_FUNCTION_REF,fn,{1,1},{0},3, {0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{2},{0},0, {0}}};
    XrXirInstruction wrap[] = {{XR_XIR_TASK_YIELD,XR_XIR_UNIT,{0},{0},0, {0}},
        {XR_XIR_CALL_INDIRECT,XR_XIR_STRING,{0,1},{0},0, {0}},
        {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{3,1},{0},0, {0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{4},{0},0, {0}}};
    XrXirInstruction throwing_wrap[] = {
        {XR_XIR_TASK_YIELD,XR_XIR_UNIT,{0},{0},0,{0}},
        {XR_XIR_INVOKE_INDIRECT,XR_XIR_STRING,{0,1},{1,2},0,{0}},
        {XR_XIR_INVOKE_RESULT,XR_XIR_STRING,{0},{0},1,{0}},
        {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{4,1},{0},0,{0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{5},{0},0,{0}},
        {XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},1,{0}},
        {XR_XIR_THROW,XR_XIR_UNIT,{7},{0},0,{0}}};
    XrXirBlock throwing_wrap_blocks[] = {{.count=2},{.first=2,.count=3},{.first=5,.count=2}};
    XrXirInstruction pure_invoke[] = {
        {XR_XIR_CALL_INDIRECT,XR_XIR_STRING,{0,1},{0},0,{0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{2},{0},0,{0}}};
    XrXirBlock pure_invoke_block = {.count=2};
    XrXirInstruction invoke[] = {
        {XR_XIR_INVOKE_INDIRECT,XR_XIR_STRING,{0,1},{1,2},0,{0}},
        {XR_XIR_INVOKE_RESULT,XR_XIR_STRING,{0},{0},0,{0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{3},{0},0,{0}},
        {XR_XIR_INVOKE_ERROR,XR_XIR_ERROR,{0},{0},0,{0}},
        {XR_XIR_THROW,XR_XIR_UNIT,{5},{0},0,{0}}};
    XrXirBlock invoke_blocks[] = {{.count=1},{.first=1,.count=2},{.first=3,.count=2}};
    XrXirInstruction target[] = {{XR_XIR_TASK_YIELD,XR_XIR_UNIT,{0},{0},0, {0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0, {0}}};
    XrXirInstruction failure[] = {{XR_XIR_TASK_YIELD,XR_XIR_UNIT,{0},{0},0,{0}},
        {XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},91,{0}},
        {XR_XIR_ENUM_NEW,(XrXirType)257,{0,1},{0},0,{0}},
        {XR_XIR_THROW,XR_XIR_UNIT,{4},{0},0,{0}}};
    uint32_t error_argument = 3;
    XrXirType parameters[] = {fn,XR_XIR_STRING,t,XR_XIR_STRING}, concrete = XR_XIR_STRING;
    uint32_t captures[] = {0,1}, argument = 1;
    XrXirConstraint constraint = {0};
    XrXirBlock blocks[] = {{.count=1},{.count=2},{.count=4}};
    XrXirFunction functions[] = {
        {"init",4,NULL,0,XR_XIR_UNIT,blocks,1,init,1,NULL,0,.error_type=XR_XIR_NEVER},
        {"root",4,NULL,0,XR_XIR_I64,blocks+1,1,root,2,NULL,0,.error_type=XR_XIR_NEVER},
        {"make",4,NULL,0,fn,blocks+2,1,make,4,captures,2,.error_type=XR_XIR_NEVER},
        {"wrap",4,parameters,2,XR_XIR_STRING,blocks+2,1,wrap,4,&argument,1,.error_type=signature.element},
        {"invoke",6,parameters,2,XR_XIR_STRING,invoke_blocks,3,invoke,5,&argument,1,.error_type=XR_XIR_ERROR},
        {"capture",7,parameters+2,2,t,blocks+1,1,target,2,NULL,0,.error_type=signature.element}
    };
    if (throwing) {
        functions[3].instructions=throwing_wrap;functions[3].instruction_count=7;
        functions[3].blocks=throwing_wrap_blocks;functions[3].block_count=3;
        functions[5].instructions = failure; functions[5].instruction_count = 4;
        functions[5].blocks = blocks+2; functions[5].operands = &error_argument; functions[5].operand_count = 1;
    }
    if (!throwing) {
        functions[4].instructions=pure_invoke;functions[4].instruction_count=2;
        functions[4].blocks=&pure_invoke_block;functions[4].block_count=1;
        functions[4].error_type=XR_XIR_NEVER;
    }
    XrXirGeneric generics[] = {{0},{0},{NULL,0,&concrete,1, NULL},{0},{0},{&constraint,1,NULL,0, NULL}};
    XrXirSourceModule source = {"root",4,NULL,0,0, 0,XR_XIR_MODULE_FRESH_STORAGE};
    XrXirFunctionIdentity identities[] = {
        {.method_kind=XR_XIR_NON_MEMBER},
        {.exported=1,.method_kind=XR_XIR_NON_MEMBER},
        {.exported=1,.method_kind=XR_XIR_NON_MEMBER},
        {.method_kind=XR_XIR_NON_MEMBER,.capture_owner=3,.capture_count=1},
        {.exported=1,.method_kind=XR_XIR_NON_MEMBER},
        {.method_kind=XR_XIR_NON_MEMBER,.capture_owner=3,.capture_count=1}};
    XrXirLiteral literal = {"captured",8};
    XrXirDeclarations declarations = {.modules=&source, .module_count=1, .functions=identities, .slots=NULL, .slot_count=0, .literals=&literal, .literal_count=1, .root_module=0, .entry_function=1, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    XrXirModule built = {XR_XIR_BUILT,functions,6,&declarations,generics,&types, NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL;
    CHECK(xir_fixture_check(context, &built, &checked, NULL) == XR_XIR_OK && checked);
    memset(make,0xcc,sizeof(make)); memset(captures,0xcc,sizeof(captures));
    return checked;
}
static XrXirArtifact *capture_fixture(const XrXirCompileContext *context, bool throwing) {
    XrXirArtifact *checked = capture_checked(context, throwing), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    memset(packet.bytes,0xcc,packet.length); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirModule *m = xr_xir_compile_artifact_module(closed);
    CHECK(m->function_count == 6);
    uint32_t capture = (uint32_t)m->functions[2].instructions[1].immediate, origin = UINT32_MAX;
    CHECK(capture < m->function_count &&
        xr_xir_compile_specialization_origin(closed,capture,&origin) == XR_XIR_OK && origin == 5);
    CHECK(m->functions[capture].parameters[0] == XR_XIR_STRING && !m->generics);
    const XrXirTypeNode *signature = xr_xir_callable_signature(m->types, m->functions[2].result);
    CHECK(signature && signature->flags == 8u);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL; return lowered;
}
#endif // XIR_CAPTURE_FIXTURE_H
