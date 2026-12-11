/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_atomic_f64.c - Bit transport, observed-value retries and independent rounding witnesses
 */
#include "lir/xlir_builder.h"
#include "lir/xlir_verify.h"
#include "vm/register/xrbc_lir.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_managed_root.h"
#include "runtime/native/xnative_managed.h"
#include "xray_native_values.h"
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)

static void atomic_cases(void *context) {
    (void)context;
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    const uint64_t quiet = UINT64_C(0x7ff8000000000123), signaling = UINT64_C(0xfff0000000000321);
    const uint64_t one = UINT64_C(0x3ff0000000000000), two = UINT64_C(0x4000000000000000);
    uint64_t before = xrt_runtime_shared_sync_bytes();
    XrtManagedHeader *cell = xrt_native_atomic_f64_new(signaling,0), *adopted = cell;
    uint64_t live = xrt_runtime_shared_sync_bytes();
    CHECK(cell && live > before && xrt_managed_retain(cell));
    CHECK(xrt_managed_slot_adopt(frame,0,&adopted) == XRT_MANAGED_OK);
    CHECK(xrt_runtime_shared_sync_bytes() == live);
    CHECK(xrt_native_atomic_f64_load(cell,1,0) == signaling);
    for (uint32_t order = 0; order <= 4; ++order) {
        uint64_t observed = quiet;
        CHECK(!xrt_native_atomic_compare_exchange(cell,XRT_VALUE_ATOMIC_F64,&observed,one,order,0));
        CHECK(observed == signaling);
        CHECK(xrt_native_atomic_compare_exchange(cell,XRT_VALUE_ATOMIC_F64,&observed,quiet,order,0));
        CHECK(observed == signaling && xrt_native_atomic_f64_swap(cell,signaling,order,0) == quiet);
    }
    /* Force an intervening write before a proposed addition. The failed attempt
     * returns its actual bits, and the next attempt computes from that observation. */
    uint64_t observed = one;
    xrt_native_atomic_f64_store(cell,two,2,0);
    CHECK(!xrt_native_atomic_f64_attempt(cell,&observed,one,false,3,0));
    CHECK(observed == two && xrt_native_atomic_f64_load(cell,1,0) == two);
    CHECK(xrt_native_atomic_f64_attempt(cell,&observed,one,false,3,0));
    CHECK(observed == two && xrt_native_atomic_f64_load(cell,4,0) == UINT64_C(0x4008000000000000));

    static const struct { uint64_t first, operand, result; bool subtract; } rows[] = {
        {UINT64_C(0x3ff0000000000000),UINT64_C(0x3ca0000000000000),UINT64_C(0x3ff0000000000000),false},
        {UINT64_C(0x3ff0000000000001),UINT64_C(0x3ca0000000000000),UINT64_C(0x3ff0000000000002),false},
        {UINT64_C(0x8000000000000000),0,UINT64_C(0x8000000000000000),true},
        {1,1,2,false},
        {UINT64_C(0x0010000000000000),1,UINT64_C(0x000fffffffffffff),true},
        {UINT64_C(0x7ff0000000000000),UINT64_C(0x7ff0000000000000),UINT64_C(0x7ff8000000000000),true},
        {UINT64_C(0xfff0000000000321),1,UINT64_C(0x7ff8000000000000),false}
    };
    int rounding = fegetround();
    CHECK(rounding != -1 && fesetround(FE_UPWARD) == 0);
    for (size_t i = 0; i < sizeof(rows)/sizeof(rows[0]); ++i) {
        observed = rows[i].first;
        xrt_native_atomic_f64_store(cell,observed,4,0);
        CHECK(xrt_native_atomic_f64_attempt(cell,&observed,rows[i].operand,rows[i].subtract,0,0));
        CHECK(observed == rows[i].first && xrt_native_atomic_f64_load(cell,0,0) == rows[i].result);
    }
    CHECK(fegetround() == FE_UPWARD && fesetround(rounding) == 0);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    CHECK(xrt_runtime_shared_sync_bytes() == live);
    xrt_managed_drop(cell);
    CHECK(xrt_runtime_shared_sync_bytes() == before);
}

/* The raw embedding supplies payloads that have no source literal spelling. */
static XrRbcProgram *vm_cas_field(unsigned field) {
    XrLirModule *module = NULL;
    CHECK(xr_lir_module_create(NULL,&module) == XR_LIR_OK);
    XrLirType params[] = {XR_LIR_F64,XR_LIR_F64,XR_LIR_F64};
    XrLirType result = field ? XR_LIR_I1 : XR_LIR_F64;
    XrLirFunctionSpec function = {.name="cas",.name_length=3,.parameters=params,.parameter_count=3,.result=result};
    XrLirFunction fn;
    XrLirBlock block;
    CHECK(xr_lir_declare_function(module,&function,&fn) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module,fn) == XR_LIR_OK);
    CHECK(xr_lir_add_block(module,fn,NULL,0,&block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module,fn,block) == XR_LIR_OK);
    XrLirValue args[3], cell, pair, observed;
    for (unsigned i = 0; i < 3; ++i) CHECK(xr_lir_function_parameter(module,fn,i,&args[i]) == XR_LIR_OK);
    XrLirType tuple;
    const XrLirRecordField fields[] = {{.type=XR_LIR_F64},{.type=XR_LIR_I1}};
    CHECK(xr_lir_tuple_type(module,fields,2,&tuple) == XR_LIR_OK);
    XrLirInstruction make = {.op=XR_LIR_ATOMIC_NEW,.type=XR_LIR_ATOMIC_F64,.operands=args,.operand_count=1};
    CHECK(xr_lir_emit_value(module,block,&make,&cell) == XR_LIR_OK);
    args[0] = cell;
    XrLirInstruction cas = {.op=XR_LIR_ATOMIC_COMPARE_EXCHANGE,.type=tuple,.operands=args,.operand_count=3,.bits=3};
    CHECK(xr_lir_emit_value(module,block,&cas,&pair) == XR_LIR_OK);
    XrLirInstruction project = {.op=XR_LIR_RECORD_FIELD,.type=result,.operands=&pair,.operand_count=1,.bits=field};
    CHECK(xr_lir_emit_value(module,block,&project,&observed) == XR_LIR_OK);
    XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
    CHECK(xr_lir_emit_effect(module,block,&drop) == XR_LIR_OK);
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&observed,.operand_count=1};
    CHECK(xr_lir_set_terminator(module,block,&ret) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module,NULL) == XR_LIR_OK);
    CHECK(xr_lir_verify(module,NULL) == XR_LIR_OK);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diag = {0};
    CHECK(xr_rbc_compile(module,fn,&program,&diag) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    return program;
}

static void vm_payloads(void) {
    const uint64_t inputs[] = {0,UINT64_C(0x8000000000000000),UINT64_C(0x7ff8000000000123),
        UINT64_C(0xfff0000000000321),UINT64_C(0x7ff8000000000321)};
    for (unsigned field = 0; field < 2; ++field) {
        XrRbcProgram *program = vm_cas_field(field);
        for (size_t a = 0; a < sizeof(inputs)/sizeof(inputs[0]); ++a) {
            for (size_t b = 0; b < sizeof(inputs)/sizeof(inputs[0]); ++b) {
                uint64_t args[] = {inputs[a],inputs[b],0}, bits = 0;
                XrRbcExecution *execution = NULL;
                CHECK(xr_rbc_program_prepare(program,args,3,&execution) == XR_RBC_OK);
                XrRbcOutcome *out = xr_rbc_execution_run(execution);
                CHECK(out && xr_rbc_outcome_status(out) == XR_RBC_OK && xr_rbc_outcome_bits(out,&bits));
                CHECK(bits == (field ? (uint64_t)(a == b) : inputs[a]));
                xr_rbc_outcome_free(&out);
                xr_rbc_execution_free(&execution);
            }
        }
        xr_rbc_program_destroy(program);
    }
}

int main(void) {
    uint64_t before = xrt_runtime_shared_sync_bytes();
    vm_payloads();
    CHECK(xrt_runtime_shared_sync_bytes() == before);
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    CHECK(xrt_locations_create(NULL,0,&locations) == XRT_LOCATION_OK);
    CHECK(xrt_run_embedded(locations,&failure,atomic_cases,NULL) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
    return 0;
}
