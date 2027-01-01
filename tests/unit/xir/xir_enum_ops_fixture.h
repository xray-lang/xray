/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_enum_ops_fixture.h - Owned enum instructions through the sole artifact pipeline
 */
#ifndef XIR_ENUM_OPS_FIXTURE_H
#define XIR_ENUM_OPS_FIXTURE_H
#include "xir_construction_fixture.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_generic.h"
#include "types/xty_nominal.h"
#include "xir_lower_fixture.h"
static XrXirArtifact *enum_ops_checked(const XrXirCompileContext *context, unsigned invalid, bool wrong_variant) {
    XrXirNominalVariant variants[] = {{{"Empty",5},0,0},{{"Some",4},0,2}};
    XrXirNominalField fields[] = {{{"value",5},XR_XIR_I64,0},{{"note",4},XR_XIR_STRING,0}};
    XrXirNominalDeclaration declaration = {{"alpha",5},{"Choice",6},1,NULL,0,fields,2,XR_XIR_NOMINAL_ENUM,variants,2, 0, {0},.parent=0};
    XrXirNominalTable table = {&declaration,1,NULL};
    XrXirTypeNode node = {0}; node.kind = XR_XIR_TYPE_NOMINAL;
    XrXirTypes types = {&node,1,&table, NULL};
    XrXirInstruction init = {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0, {0}};
    XrXirInstruction entry[] = {
        {XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},23, {0}},
        {XR_XIR_CONST_STRING,XR_XIR_STRING,{0},{0},0, {0}},
        {XR_XIR_ENUM_NEW,(XrXirType)256,{0,2},{0},1, {0}},
        {XR_XIR_ENUM_TAG,XR_XIR_I64,{2},{0},0, {0}},
        {XR_XIR_ENUM_GET,XR_XIR_I64,{2,0},{0},1, {0}},
        {XR_XIR_ENUM_GET,XR_XIR_STRING,{2,1},{0},1, {0}},
        {XR_XIR_ENUM_NEW,(XrXirType)256,{0},{0},0, {0}},
        {XR_XIR_ENUM_TAG,XR_XIR_I64,{6},{0},0, {0}},
        {XR_XIR_PRINT,XR_XIR_UNIT,{2,4},{0},0, {0}},
        {XR_XIR_TASK_YIELD,XR_XIR_UNIT,{0},{0},0, {0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{2},{0},0, {0}}};
    uint32_t operands[] = {0,1,3,4,7,5};
    XrXirInstruction main_ops[] = {{XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0, {0}},{XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0, {0}}};
    XrXirBlock one = {.count=1}, two = {.count=2}, block = {.count=11};
    XrXirFunction functions[] = {{"init",4,NULL,0,XR_XIR_UNIT,&one,1,&init,1,NULL,0,.error_type=XR_XIR_NEVER},
        {"entry",5,NULL,0,XR_XIR_I64,&two,1,main_ops,2,NULL,0,.error_type=XR_XIR_NEVER},
        {"make",4,NULL,0,(XrXirType)256,&block,1,entry,11,operands,6,.error_type=XR_XIR_NEVER}};
    XrXirSourceModule source = {"alpha",5,NULL,0,0, 0,XR_XIR_MODULE_FRESH_STORAGE};
    XrXirFunctionIdentity identities[] = {
        {.method_kind=XR_XIR_NON_MEMBER},
        {.exported=1,.method_kind=XR_XIR_NON_MEMBER},
        {.exported=1,.method_kind=XR_XIR_NON_MEMBER}};
    XrXirLiteral literal = {"constructed",11};
    XrXirDeclarations declarations = {.modules=&source, .module_count=1, .functions=identities, .slots=NULL, .slot_count=0, .literals=&literal, .literal_count=1, .root_module=0, .entry_function=1, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    XrXirModule built = {XR_XIR_BUILT,functions,3,&declarations,NULL,&types,NULL, XR_XIR_PROGRAM, NULL};
    if (wrong_variant) {
        entry[2].immediate = 0; entry[2].args[1] = 0; entry[8].args[0] = 0;
        operands[0] = 3; operands[1] = 4; operands[2] = 7; operands[3] = 5; functions[2].operand_count = 4;
    }
    if (invalid == 1) entry[2].immediate = 2;
    if (invalid == 2) entry[4].immediate = -1;
    if (invalid == 3) entry[4].args[1] = 2;
    if (invalid == 4) entry[5].type = XR_XIR_BOOL;
    if (invalid == 5) entry[2].args[1] = 1;
    if (invalid == 6) operands[0] = 1;
    if (invalid == 7) entry[3].args[1] = 1;
    if (invalid == 8) entry[4].args[0] = 5;
    if (invalid == 9) entry[2].targets[0] = 1;
    if (invalid == 10) entry[3].immediate = 1;
    if (invalid == 11) entry[5].immediate = 0;
    if (invalid == 12) entry[3].args[0] = 0;
    if (invalid == 13) entry[2].op = XR_XIR_STRUCT_NEW;
    XrXirArtifact *checked = NULL; XrXirStatus status = xir_fixture_check(context, &built, &checked, NULL);
    if (invalid) CHECK(status != XR_XIR_OK && !checked);
    else CHECK(status == XR_XIR_OK && checked);
    return checked;
}
static XrXirArtifact *enum_ops_lowered(const XrXirCompileContext *context, bool wrong_variant) {
    XrXirArtifact *checked = enum_ops_checked(context, 0, wrong_variant), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK); xr_xir_compile_artifact_free(checked);checked=NULL;
    CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK); xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xir_fixture_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK); xr_xir_compile_artifact_free(closed);closed=NULL;
    return lowered;
}
#endif // XIR_ENUM_OPS_FIXTURE_H
