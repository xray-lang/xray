/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_string_alloc_cases.h - String binding references survive faults and creator retirement
 */
#include "../lir/lir_string_fixture.h"
static void string_reference_allocation_failures(void) {
    XrLirModule *module=NULL;OK(string_ref_fixture(&module));
    XrLirFunction root={0};OK(xr_lir_function_at(module,0,&root));
    callable_allocation_failures(module,root,2,"String binding references");

    module=NULL;OK(string_ref_fixture(&module));
    root=(XrLirFunction){0};OK(xr_lir_function_at(module,0,&root));
    XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(module,root,&program,NULL)==XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    size_t failures = allocation_sweep("string", 0, program, SIZE_MAX, 0, NULL);
    uint64_t bits = 0;
    CHECK(execute(program, NULL, 0, &bits) == XR_RBC_OK && bits == 2);
    xr_rbc_program_destroy(program);CHECK(!live_allocations);
    printf("String binding native allocation failures %zu before first success\n",failures);
}
