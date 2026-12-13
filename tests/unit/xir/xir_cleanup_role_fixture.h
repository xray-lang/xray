#include "xir_construction_fixture.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_cleanup_role_fixture.h - Nested cleanup bodies in two generic instances
 */
#ifndef XIR_CLEANUP_ROLE_FIXTURE_H
#define XIR_CLEANUP_ROLE_FIXTURE_H
static XrXirArtifact *cleanup_role_fixture(const XrXirCompileContext *context) {
    XrXirInstruction done = {XR_XIR_RETURN, XR_XIR_UNIT, {0}, {0}, 0, {0}};
    XrXirInstruction main_ops[] = {
        {XR_XIR_CALL, XR_XIR_UNIT, {0}, {0}, 2, {0, 1}},
        {XR_XIR_CALL, XR_XIR_UNIT, {0}, {0}, 2, {1, 1}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {2}, {0}, 0, {0}}};
    XrXirBlock one = {.count=1}, four = {.count=4};
    XrXirBlock registration_blocks[] = {{.count=1}, {.first=1,.count=1,.frontier=1}};
    XrXirInstruction owner_ops[] = {
        {XR_XIR_CLEANUP_REGISTER, XR_XIR_UNIT, {0}, {1}, 3, {0, 1}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {0}, {0}, 0, {0}}};
    XrXirInstruction cleanup_ops[] = {
        {XR_XIR_CLEANUP_REGISTER, XR_XIR_UNIT, {0}, {1}, 4, {0, 1}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {0}, {0}, 0, {0}}};
    XrXirFunction functions[] = {
        {"init", 4, NULL, 0, XR_XIR_UNIT, &one, 1, &done, 1, NULL, 0,.error_type=XR_XIR_NEVER},
        {"main", 4, NULL, 0, XR_XIR_I64, &four, 1, main_ops, 4, NULL, 0,.error_type=XR_XIR_NEVER},
        {"owner", 5, NULL, 0, XR_XIR_UNIT, registration_blocks, 2, owner_ops, 2, NULL, 0,.error_type=XR_XIR_NEVER},
        {"cleanup", 7, NULL, 0, XR_XIR_UNIT, registration_blocks, 2, cleanup_ops, 2, NULL, 0,.error_type=XR_XIR_NEVER},
        {"nested", 6, NULL, 0, XR_XIR_UNIT, &one, 1, &done, 1, NULL, 0,.error_type=XR_XIR_NEVER}};
    XrXirFunctionIdentity identities[5] = {{0}};
    identities[3].cleanup_owner = 3; identities[4].cleanup_owner = 4;
    XrXirSourceModule source = {"root", 4, NULL, 0, 0, 0,XR_XIR_MODULE_FRESH_STORAGE};
    XrXirDeclarations declarations = {.modules=&source, .module_count=1, .functions=identities, .slots=NULL, .slot_count=0, .literals=NULL, .literal_count=0, .root_module=0, .entry_function=1, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    const XrXirConstraint constraint = {0}; const XrXirType arguments[] = {XR_XIR_I64, XR_XIR_U8};
    XrXirGeneric generics[5] = {{0}};
    generics[1] = (XrXirGeneric){NULL, 0, arguments, 2, NULL};
    for (uint32_t f = 2; f < 5; ++f) generics[f] = (XrXirGeneric){&constraint, 1, NULL, 0, NULL};
    const XrXirType argument = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    generics[2].arguments = &argument; generics[2].argument_count = 1;
    generics[3].arguments = &argument; generics[3].argument_count = 1;
    XrXirModule module = {XR_XIR_BUILT, functions, 5, &declarations, generics, NULL, NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL;
    CHECK(xir_fixture_check(context, &module, &checked, NULL) == XR_XIR_OK);
    memset(identities, 0xCC, sizeof(identities));
    return checked;
}
#endif // XIR_CLEANUP_ROLE_FIXTURE_H
