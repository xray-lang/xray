#include "xir_construction_fixture.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_nested_instance_fixture.h - A chain of generic calls in two instances
 */
#ifndef XIR_NESTED_INSTANCE_FIXTURE_H
#define XIR_NESTED_INSTANCE_FIXTURE_H
static XrXirArtifact *nested_instance_fixture(const XrXirCompileContext *context) {
    XrXirInstruction done = {.op = XR_XIR_RETURN};
    XrXirInstruction main_ops[] = {
        {.op = XR_XIR_CALL, .immediate = 2, .type_arguments = {0, 1}},
        {.op = XR_XIR_CALL, .immediate = 2, .type_arguments = {1, 1}},
        {.op = XR_XIR_CONST_INT, .type = XR_XIR_I64},
        {.op = XR_XIR_RETURN, .args = {2}}};
    XrXirInstruction owner_ops[] = {
        {.op = XR_XIR_CALL, .immediate = 3, .type_arguments = {0, 1}}, {.op = XR_XIR_RETURN}};
    XrXirInstruction middle_ops[] = {
        {.op = XR_XIR_CALL, .immediate = 4, .type_arguments = {0, 1}}, {.op = XR_XIR_RETURN}};
    XrXirBlock one = {.count = 1}, two = {.count = 2}, four = {.count = 4};
    XrXirFunction functions[] = {
        {"init", 4, NULL, 0, XR_XIR_UNIT, &one, 1, &done, 1, NULL, 0, .error_type = XR_XIR_NEVER},
        {"main", 4, NULL, 0, XR_XIR_I64, &four, 1, main_ops, 4, NULL, 0, .error_type = XR_XIR_NEVER},
        {"owner", 5, NULL, 0, XR_XIR_UNIT, &two, 1, owner_ops, 2, NULL, 0, .error_type = XR_XIR_NEVER},
        {"middle", 6, NULL, 0, XR_XIR_UNIT, &two, 1, middle_ops, 2, NULL, 0, .error_type = XR_XIR_NEVER},
        {"leaf", 4, NULL, 0, XR_XIR_UNIT, &one, 1, &done, 1, NULL, 0, .error_type = XR_XIR_NEVER}};
    XrXirFunctionIdentity identities[5] = {{0}};
    XrXirSourceModule source = {.name = "root", .name_length = 4};
    XrXirDeclarations declarations = {.modules = &source, .module_count = 1,
        .functions = identities, .entry_function = 1};
    const XrXirConstraint constraint = {0};
    const XrXirType arguments[] = {XR_XIR_I64, XR_XIR_U8}, argument = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    XrXirGeneric generics[5] = {{0},
        {.arguments = arguments, .argument_count = 2},
        {&constraint, 1, &argument, 1, NULL}, {&constraint, 1, &argument, 1, NULL},
        {&constraint, 1, NULL, 0, NULL}};
    XrXirModule module = {.stage = XR_XIR_BUILT, .functions = functions, .function_count = 5,
        .declarations = &declarations, .generics = generics, .linkage_kind = XR_XIR_PROGRAM};
    XrXirArtifact *checked = NULL;
    CHECK(xir_fixture_check(context, &module, &checked, NULL) == XR_XIR_OK);
    memset(identities, 0xCC, sizeof(identities));
    return checked;
}
#endif // XIR_NESTED_INSTANCE_FIXTURE_H
