/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef LIR_SLICE_CLEANUP_ALLOC_CASES_H
#define LIR_SLICE_CLEANUP_ALLOC_CASES_H
#include "../lir/lir_slice_cleanup_fixture.h"

static void slice_cleanup_billing(XrLirType element,SliceCleanupCase shape) {
    SliceCleanupFixture c=slice_cleanup_fixture(element,shape,true);
    OK(xr_lir_module_finish(c.module,NULL));XrRbcProgram *program=NULL;XrRbcCompileDiagnostic diagnostic={0};
    CHECK(xr_rbc_compile(c.module,c.root,&program,&diagnostic)==XR_RBC_COMPILE_OK && program);
    xr_lir_module_destroy(c.module);
    XrtBillingOwner *control=NULL;CHECK(xrt_billing_owner_new(NULL,SIZE_MAX,&control)==XRT_MANAGED_OK);
    XrtBillingStats empty=xrt_billing_owner_stats(control);
    uint32_t variant = (element == XR_LIR_U8 ? 2u : 0u) + (shape == SLICE_CLEANUP_CALL_AFTER ? 1u : 0u);
    if (vm_death_name && !strcmp(vm_death_name, "cleanup")) allocation_probe(program, NULL, 0);
    /* The width of an element changes no allocation. */
    if (!vm_death_name && element == XR_LIR_I64)
        (void)allocation_sweep("cleanup", variant, program, NULL, 0, 0, NULL);
    XrRbcExecution *success=NULL,*failure=NULL;
    CHECK(xr_rbc_program_prepare(program,NULL,0,&success)==XR_RBC_OK &&
        xr_rbc_program_prepare(program,NULL,0,&failure)==XR_RBC_OK);
    XrtBillingOwner *billing=NULL;
    CHECK(xrt_native_values_prepare(&failure->values,&billing)==XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    xr_rbc_program_destroy(program);
    XrRbcOutcome *outcome=xr_rbc_execution_run(success);uint64_t bits=0;
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome,&bits) && bits==(uint64_t)c.expected);
    xr_rbc_execution_free(&success);xr_rbc_outcome_free(&outcome);
    char arg[8];
    snprintf(arg, sizeof(arg), "%u", variant);
    xrt_billing_owner_fail_after(billing,0);
    VM_FATAL_ARG(xr_rbc_execution_run(failure), VM_VALUE_FAILURE(3, "unknown source"), arg);
    xr_rbc_execution_free(&failure);
    XrtBillingStats retired=xrt_billing_owner_stats(billing);
    CHECK(retired.bytes==empty.bytes && retired.blocks==empty.blocks);
    xrt_billing_owner_drop(billing);xrt_billing_owner_drop(control);CHECK(!live_allocations);
}
static void slice_cleanup_allocation_failures(void) {
    const XrLirType elements[]={XR_LIR_I64,XR_LIR_U8};
    for (size_t family=0;family<2;++family) {
        SliceCleanupFixture c=slice_cleanup_fixture(elements[family],SLICE_CLEANUP_CALL_BEFORE,true);
        OK(xr_lir_module_finish(c.module,NULL));
        callable_allocation_failures(c.module,c.root,(uint64_t)c.expected,"Slice cleanup with real return landing");
        slice_cleanup_billing(elements[family],SLICE_CLEANUP_CALL_BEFORE);
        slice_cleanup_billing(elements[family],SLICE_CLEANUP_CALL_AFTER);
    }
}
#endif
