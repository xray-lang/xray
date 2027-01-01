/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "vm/register/xrbc_internal.h"
/* A closure over 40 whose environment is on the heap or in the frame. */
enum {
    CALLABLE_OWNER_DROPPED, CALLABLE_OWNER_LEAKED, CALLABLE_OWNER_DROPPED_TWICE, CALLABLE_USED_AFTER_DROP,
    CALLABLE_OWNER_ON_EDGE, CALLABLE_READ_AFTER_EDGE, CALLABLE_FRAME_CALLED, CALLABLE_FRAME_DROPPED,
    CALLABLE_FRAME_RETAINED, CALLABLE_FRAME_ON_EDGE, CALLABLE_FRAME_RETURNED, CALLABLE_OWNER_CASES
};
static XrLirStatus callable_owner_fixture(unsigned scenario, XrLirModule **output, XrLirFunction *root,
    XrLirDiagnostic *diagnostic) {
    CArrayFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType callable = 0, integer = XR_LIR_I64;
    OK(xr_lir_callable_type(c.module, &(XrLirCallableType){.result=XR_LIR_I64}, &callable));
    XrLirFunction target = {0};
    XrLirFunctionSpec spec = {.name="answer", .name_length=6, .parameters=&integer, .parameter_count=1, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, &target));
    OK(xr_lir_set_closure_target(c.module, target, (XrLirClosureTarget){.callable=callable, .capture_count=1}));
    OK(xr_lir_define_function(c.module, target));
    XrLirBlock block = {0};
    XrLirValue captured = {0}, value = {0}, result = {0};
    OK(xr_lir_add_block(c.module, target, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, target, block));
    OK(xr_lir_function_parameter(c.module, target, 0, &captured));
    ca_return(&c, block, captured);
    bool returned = scenario == CALLABLE_FRAME_RETURNED;
    spec = (XrLirFunctionSpec){.name="root", .name_length=4, .result=returned ? callable : XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, root));
    OK(xr_lir_define_function(c.module, *root));
    OK(xr_lir_add_block(c.module, *root, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, *root, block));
    captured = ca_constant(&c, block, 40);
    XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=callable, .callee=target, .operands=&captured,
        .operand_count=1, .bits=scenario >= CALLABLE_FRAME_CALLED ? XR_LIR_CLOSURE_FRAME : XR_LIR_CLOSURE_OWNED};
    OK(xr_lir_emit_value(c.module, block, &reference, &value));
    if (returned) {
        ca_return(&c, block, value);
        *output = c.module;
        return xr_lir_module_finish(c.module, diagnostic);
    }
    XrLirValue called = value;
    if (scenario == CALLABLE_OWNER_ON_EDGE || scenario == CALLABLE_READ_AFTER_EDGE || scenario == CALLABLE_FRAME_ON_EDGE) {
        XrLirBlock join = {0};
        OK(xr_lir_add_block(c.module, *root, &callable, 1, &join));
        XrLirInstruction jump = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1, .edges={{join, &value, 1}}};
        OK(xr_lir_set_terminator(c.module, block, &jump));
        OK(xr_lir_block_parameter(c.module, join, 0, &value));
        if (scenario != CALLABLE_READ_AFTER_EDGE) called = value;
        block = join;
    }
    if (scenario == CALLABLE_USED_AFTER_DROP) ca_effect(&c, block, XR_LIR_VALUE_DROP, value);
    if (scenario == CALLABLE_FRAME_RETAINED)
        ca_effect(&c, block, XR_LIR_VALUE_DROP, ca_value(&c, block, XR_LIR_VALUE_RETAIN, callable, &value, 1));
    result = ca_value(&c, block, XR_LIR_CALL_INDIRECT, XR_LIR_I64, &called, 1);
    bool drop = scenario != CALLABLE_OWNER_LEAKED && scenario != CALLABLE_USED_AFTER_DROP &&
        (scenario < CALLABLE_FRAME_CALLED || scenario == CALLABLE_FRAME_DROPPED || scenario == CALLABLE_FRAME_ON_EDGE);
    if (drop) ca_effect(&c, block, XR_LIR_VALUE_DROP, value);
    if (scenario == CALLABLE_OWNER_DROPPED_TWICE) ca_effect(&c, block, XR_LIR_VALUE_DROP, value);
    ca_return(&c, block, result);
    *output = c.module;
    return xr_lir_module_finish(c.module, diagnostic);
}
static void callable_owner_verification(void) {
    for (unsigned scenario = 0; scenario < CALLABLE_OWNER_CASES; ++scenario) {
        XrLirModule *module = NULL;
        XrLirFunction root = {0};
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = callable_owner_fixture(scenario, &module, &root, &diagnostic);
        bool valid = scenario == CALLABLE_OWNER_DROPPED || scenario == CALLABLE_OWNER_ON_EDGE ||
            scenario == CALLABLE_FRAME_CALLED;
        if (status != (valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR))
            fprintf(stderr, "function owner scenario %u: status %u: %s\n", scenario, (unsigned)status, diagnostic.message);
        CHECK(status == (valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        if (valid) {
            XrLirModule *rebuilt = NULL, *inlined = NULL, *folded = NULL;
            OK(xr_lir_internal_copy(module, &rebuilt, NULL));
            OK(xr_lir_inline(rebuilt, &inlined));
            OK(xr_lir_sccp(inlined, &folded));
            OK(xr_lir_verify(folded, NULL));
            xr_lir_module_destroy(folded);
            xr_lir_module_destroy(inlined);
            xr_lir_module_destroy(rebuilt);
            callable_rbc_i64(module, root, 40);
            callable_c_supported(module, root, scenario != CALLABLE_FRAME_CALLED);
        }
        xr_lir_module_destroy(module);
    }
    puts("a function owner ends once on every way, and one in a frame never leaves it");
}
static void callable_owned_factory_cases(void) {
    callable_owner_verification();
    XrLirModule *module = NULL;
    XrLirFunction root = {0};
    callable_factory_fixture(&module, &root);
    callable_rbc_i64(module, root, 137);
    callable_c_supported(module, root, true);
    xr_lir_module_destroy(module);
    XrLirModule *borrowed = NULL; XrLirFunction borrowed_root = {0};
    callable_c_borrowed_result_fixture(&borrowed,&borrowed_root);
    callable_rbc_i64(borrowed,borrowed_root,84);
    callable_c_supported(borrowed,borrowed_root,false); xr_lir_module_destroy(borrowed);
    puts("a factory hands its function owner to the caller on both backends");
}
