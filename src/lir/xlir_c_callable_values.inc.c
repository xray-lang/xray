/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_callable_values.inc.c - Heap environments of function values
 */
static uint32_t c_callable_environment(LirC *c, uint32_t target) {
    XrLirClosureTarget closure = {0}; const XrtValuePlan *plan = NULL; uint32_t type = 0;
    if (!c->value_layouts || xr_lir_closure_target_view(c->request->module,
        (XrLirFunction){c->request->module,target},&closure) != XR_LIR_OK) return 0;
    if (xr_lir_value_layouts_lookup(c->value_layouts,(XrLirValueLayoutKey){closure.callable,0,target},&plan,&type) != XR_LIR_VALUE_LAYOUT_OK)
        return 0;
    return type;
}
static void c_callable_owned_constructor(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    if (!home->environment_type || home->owner_count != 1) {
        c_error(c,XR_LIR_C_INVALID_LIR,"owning callable constructor lost its exact environment home"); return;
    }
    c_values_ensure_block(c,source);
    c_text(c,"    { XrtNativeEnvironmentInput input = {.image=&xrl_value_image, .state=");
    if (c->view.parameter_count && c->view.parameter_types[c->view.parameter_count - 1] == XR_LIR_STATE)
        c_format(c,"p%" PRIu32,c->view.parameter_count - 1);
    else c_text(c,"NULL");
    c_format(c,", .entry=&xrl_entry_%" PRIu32 ", .captures=",v->callee);
    if (v->operand_count) c_format(c,"&xrl_env_%" PRIu32,v->result); else c_text(c,"NULL");
    c_format(c,", .type=UINT32_C(%" PRIu32 ")};\n",home->environment_type);
    c_format(c,"      XrtFunction incoming = xrt_native_environment_create(&input, UINT32_C(%" PRIu32 "));\n",source);
    /* The whole new value is in place before the replaced Env retires. */
    c_text(c,"      XrtManagedHeader *xrl_old = "); c_value(c,v->result); c_text(c,".owner;\n      ");
    c_value(c,v->result); c_text(c," = incoming;\n      xrt_managed_drop(xrl_old);\n    }\n");
}
