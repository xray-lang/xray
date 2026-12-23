/* Copyright (c) 2026 Xinglei Xu. MIT License. */
/* A factory hands its owner over, and its caller ends both results. */
static void callable_factory_fixture(XrLirModule **output, XrLirFunction *root) {
    CArrayFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirCallableParameter parameter = {.type=XR_LIR_I64};
    XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_I64};
    XrLirType callable = 0;
    OK(xr_lir_callable_type(c.module, &signature, &callable));
    XrLirType integers[] = {XR_LIR_I64, XR_LIR_I64};
    XrLirFunction target = {0}, factory = {0};
    XrLirFunctionSpec spec = {.name="captured", .name_length=8, .parameters=integers,
        .parameter_count=2, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, &target));
    OK(xr_lir_set_closure_target(c.module, target, (XrLirClosureTarget){.callable=callable, .capture_count=1}));
    OK(xr_lir_define_function(c.module, target));
    XrLirBlock block;
    OK(xr_lir_add_block(c.module, target, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, target, block));
    XrLirValue seed, input;
    OK(xr_lir_function_parameter(c.module, target, 0, &seed));
    OK(xr_lir_function_parameter(c.module, target, 1, &input));
    ca_return(&c, block, ca_binary(&c, block, XR_LIR_ADD, seed, input));
    spec = (XrLirFunctionSpec){.name="factory", .name_length=7, .parameters=integers,
        .parameter_count=1, .result=callable};
    OK(xr_lir_declare_function(c.module, &spec, &factory));
    OK(xr_lir_define_function(c.module, factory));
    OK(xr_lir_add_block(c.module, factory, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, factory, block));
    OK(xr_lir_function_parameter(c.module, factory, 0, &seed));
    XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=callable, .callee=target,
        .operands=&seed, .operand_count=1, .bits=XR_LIR_CLOSURE_OWNED};
    XrLirValue value;
    OK(xr_lir_emit_value(c.module, block, &reference, &value));
    ca_return(&c, block, value);
    spec = (XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, root));
    OK(xr_lir_define_function(c.module, *root));
    OK(xr_lir_add_block(c.module, *root, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, *root, block));
    XrLirValue first, second;
    seed = ca_constant(&c, block, 40);
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=callable, .callee=factory,
        .operands=&seed, .operand_count=1};
    OK(xr_lir_emit_value(c.module, block, &call, &first));
    seed = ca_constant(&c, block, 50);
    OK(xr_lir_emit_value(c.module, block, &call, &second));
    XrLirValue arguments[] = {first, ca_constant(&c, block, 2)};
    XrLirValue a = ca_value(&c, block, XR_LIR_CALL_INDIRECT, XR_LIR_I64, arguments, 2);
    arguments[0] = second;
    XrLirValue b = ca_value(&c, block, XR_LIR_CALL_INDIRECT, XR_LIR_I64, arguments, 2);
    arguments[0] = first;
    arguments[1] = ca_constant(&c, block, 3);
    XrLirValue last = ca_value(&c, block, XR_LIR_CALL_INDIRECT, XR_LIR_I64, arguments, 2);
    XrLirValue total = ca_binary(&c, block, XR_LIR_ADD, ca_binary(&c, block, XR_LIR_ADD, a, b), last);
    ca_effect(&c, block, XR_LIR_VALUE_DROP, second);
    ca_effect(&c, block, XR_LIR_VALUE_DROP, first);
    ca_return(&c, block, total);
    OK(xr_lir_module_finish(c.module, NULL));
    *output = c.module;
}
