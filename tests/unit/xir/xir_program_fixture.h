/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_program_fixture.h - Three module program with private synchronized state
 *
 * KEY CONCEPT:
 *   Construction buffers expire before either execution consumer is invoked.
 */
#ifndef XIR_PROGRAM_FIXTURE_H
#define XIR_PROGRAM_FIXTURE_H
#include "xir_construction_fixture.h"
#include "xir/xxir.h"
#include "xir/xxir_generic.h"
#include "xir_error_fixture.h"
#include "xir_lower_fixture.h"
static XrXirArtifact *program_fixture_checked(const XrXirCompileContext *context,uint32_t mode) {
    const XrXirType atomic=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+(mode==2));
    const uint32_t atomic_operands[]={1,2};
    XrXirInstruction alpha[] = {
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 10, {0}},
        {XR_XIR_ATOMIC_NEW, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_SLOT_PLACE, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_INIT, XR_XIR_UNIT, {2, 1}, {0}, 0, {0}},
        {XR_XIR_CONST_STRING, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {4}, {0}, 2, {0}},
        {XR_XIR_SLOT_PLACE, XR_XIR_STRING, {0}, {0}, 2, {0}},
        {XR_XIR_PLACE_INIT, XR_XIR_UNIT, {6, 4}, {0}, 0, {0}},
        {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 91, {0}},
        {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {0}, {0}, 0, {0}}
    };
    XrXirInstruction beta[12]; memcpy(beta, alpha, sizeof(beta));
    beta[0].immediate = 20; beta[2].immediate = 1; beta[4].immediate = 1; beta[6].immediate = 3;
    if (mode) alpha[8] = (XrXirInstruction) {XR_XIR_TASK_YIELD, XR_XIR_UNIT, {0}, {0}, 0, {0}};
    const uint32_t error_operand=9;
    if (mode == 2) {
        alpha[10]=(XrXirInstruction){XR_XIR_ENUM_NEW,(XrXirType)256,{0,1},{0},0, {0}};
        alpha[11]=(XrXirInstruction){XR_XIR_THROW,XR_XIR_UNIT,{10},{0},0, {0}};
    }
    XrXirInstruction init[] = {
        {XR_XIR_CONST_STRING, XR_XIR_STRING, {0}, {0}, 2, {0}},
        {XR_XIR_COPY, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_SLOT_PLACE, XR_XIR_STRING, {0}, {0}, 4, {0}},
        {XR_XIR_PLACE_INIT, XR_XIR_UNIT, {2, 1}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {0}, {0}, 2, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {0}, {0}, 0, {0}}
    };
    XrXirInstruction get_alpha[] = {
        {XR_XIR_SLOT_PLACE, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 1, {0}},
        {XR_XIR_ATOMIC_FETCH_ADD, XR_XIR_I64, {0, 2}, {0}, 0, {0}},
        {XR_XIR_SLOT_PLACE, XR_XIR_STRING, {0}, {0}, 2, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {4}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {5}, {0}, 1, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {3}, {0}, 0, {0}}
    };
    XrXirInstruction get_beta[8]; memcpy(get_beta, get_alpha, sizeof(get_beta));
    get_beta[0].immediate = 1; get_beta[4].immediate = 3;
    XrXirInstruction root[] = {
        {XR_XIR_CALL, XR_XIR_I64, {0}, {0}, 4, {0}},
        {XR_XIR_CALL, XR_XIR_I64, {0}, {0}, 5, {0}},
        {XR_XIR_ADD_INT, XR_XIR_I64, {0, 1}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {2}, {0}, 1, {0}},
        {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {4}, {0}, 2, {0}},
        {XR_XIR_SLOT_PLACE, XR_XIR_STRING, {0}, {0}, 4, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {6}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {7}, {0}, 1, {0}},
        {XR_XIR_CONST_STRING, XR_XIR_STRING, {0}, {0}, 3, {0}},
        {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {6,9}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {2}, {0}, 0, {0}}
    };
    XrXirInstruction get_string[] = {
        {XR_XIR_SLOT_PLACE, XR_XIR_STRING, {0}, {0}, 4, {0}},
        {XR_XIR_PLACE_READ, XR_XIR_STRING, {0}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {1}, {0}, 0, {0}}
    };
    XrXirInstruction get_atomic[] = {
        {XR_XIR_SLOT_PLACE, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_PLACE_READ, atomic, {0}, {0}, 0, {0}},
        {XR_XIR_ATOMIC_LOAD, XR_XIR_I64, {0,1}, {0}, 0, {0}},
        {XR_XIR_OUTPUT, XR_XIR_UNIT, {2}, {0}, 1, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {1}, {0}, 0, {0}}
    };
    const XrXirBlock blocks[] = {{.count=6}, {.count=12}, {.count=12}, {.count=8}, {.count=3}, {.count=5}};
    const XrXirFunction functions[] = {
        {"init_root", 9, NULL, 0, XR_XIR_UNIT, &blocks[0], 1, init, 6, NULL, 0, .error_type=XR_XIR_NEVER},
        {"init_beta", 9, NULL, 0, XR_XIR_UNIT, &blocks[1], 1, beta, 12, NULL, 0, .error_type=XR_XIR_NEVER},
        {"init_alpha", 10, NULL, 0, XR_XIR_UNIT, &blocks[1], 1, alpha, 12,
            mode == 2 ? &error_operand : NULL, mode == 2 ? 1u : 0u,
            .error_type=mode == 2 ? (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE : XR_XIR_NEVER},
        {"main", 4, NULL, 0, XR_XIR_I64, &blocks[2], 1, root, 12, NULL, 0, .error_type=XR_XIR_NEVER},
        {"alpha_next", 10, NULL, 0, XR_XIR_I64, &blocks[3], 1, get_alpha, 8, atomic_operands, 2,
            .error_type=XR_XIR_NEVER},
        {"beta_next", 9, NULL, 0, XR_XIR_I64, &blocks[3], 1, get_beta, 8, atomic_operands, 2,
            .error_type=XR_XIR_NEVER},
        {"root_string", 11, NULL, 0, XR_XIR_STRING, &blocks[4], 1, get_string, 3, NULL, 0,
            .error_type=XR_XIR_NEVER},
        {"alpha_cell", 10, NULL, 0, atomic, &blocks[5], 1, get_atomic, 5, atomic_operands, 1,
            .error_type=XR_XIR_NEVER}
    };
    const uint32_t imports[] = {1, 2};
    const XrXirSourceModule modules[] = {
        {"root", 4, imports, 2, 0, 0,XR_XIR_MODULE_FRESH_STORAGE}, {"beta", 4, NULL, 0, 1, 0,XR_XIR_MODULE_FRESH_STORAGE}, {"alpha", 5, NULL, 0, 2, 0,XR_XIR_MODULE_FRESH_STORAGE}
    };
    const XrXirFunctionIdentity identities[] = {{0}, {.module=1}, {.module=2}, {0},
        {.module=2,.exported=1}, {.module=1,.exported=1}, {.exported=1}, {.module=2,.exported=1}};
    const XrXirSlot slots[] = {{2, atomic, 0}, {1, atomic, 0},
        {2, XR_XIR_STRING, 0}, {1, XR_XIR_STRING, 0}, {0, XR_XIR_STRING, 1}};
    const XrXirLiteral literals[] = {{"A\0\xe4\xb8\xad", 5}, {"B\xf0\x9f\x98\x80", 5}, {"root", 4}, {"updated", 7}, {NULL, 0}};
    const XrXirDeclarations declarations = {.modules=modules, .module_count=3, .functions=identities, .slots=slots, .slot_count=5, .literals=literals, .literal_count=5, .root_module=0, .entry_function=3, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    ErrorFixture error; error_fixture_init(&error,false);
    XrXirTypeNode nodes[2]={{.kind=XR_XIR_TYPE_ATOMIC,.element=XR_XIR_I64}};
    XrXirTypes types={nodes,1,NULL,NULL};
    if(mode==2){nodes[1]=nodes[0];nodes[0]=error.node;types.count=2;types.nominals=&error.table;}
    const XrXirModule built = {XR_XIR_BUILT, functions, 8, &declarations, NULL, &types, NULL, XR_XIR_PROGRAM, NULL};
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    XrXirArtifact *checked=NULL;
    CHECK(xir_fixture_check(context, &built, &checked, NULL)==XR_XIR_OK);
    (void)target;return checked;
}
static XrXirArtifact *program_fixture(const XrXirCompileContext *context,uint32_t mode) {
    XrXirArtifact *checked=program_fixture_checked(context,mode),*closed=NULL,*lowered=NULL;
    const XrXirTarget target=XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_specialize(checked,&closed,NULL, NULL)==XR_XIR_OK);
    CHECK(xir_fixture_lower(closed,&target, NULL,&lowered,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL;xr_xir_compile_artifact_free(checked);checked=NULL;return lowered;
}

#endif
