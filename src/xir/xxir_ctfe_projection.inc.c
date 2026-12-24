/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_projection.inc.c - Actual scoped descriptors from evaluated places
 *
 * KEY CONCEPT:
 *   Value owns selectors and canonical storage. Real loan preparation later
 *   rechecks the current path; no leaf address or private header is cached.
 */
static XrXirCtfeStatus ctfe_projection_path_admit(CtfeOwnedState *state,
    const XrXirValue *value,uint32_t suffix,uint64_t *span) {
    XrXirValueAdmission admission=ctfe_value_admission(state);uint32_t count=0;
    XrXirCtfeStatus status=ctfe_value_status(xr_xir_cell_projection_steps(value,&admission,&count));
    if (status!=XR_XIR_CTFE_OK) return status;
    uint64_t actual=(uint64_t)count+suffix+1;
    *span=actual;return XR_XIR_CTFE_OK;
}
static XrXirCtfeStatus ctfe_projection_step(ScalarRun *run,VmState *vm,CtfeOwnedState *state) {
    const XrXirInstruction *op=&run->function->instructions[vm->instruction];
    XrXirValuePath path={0};uint32_t root_id=0;
    XrXirCtfeStatus status=ctfe_index_path_build(run,op,state,&path,&root_id);
    if (status!=XR_XIR_CTFE_OK) return status;
    if (!path.count) {
        xr_compile_resources_free((void *)path.steps);
        if (!xr_xir_op_borrows_binding(run->function,op)) return XR_XIR_CTFE_NOT_SUPPORTED;
        /* A reference to a whole binding is the Cell that holds it. */
        XrXirValue binding=ctfe_root_operand(run,root_id),reference={0};
        status=ctfe_value_status(xr_xir_value_copy(&binding,&reference));
        if (status!=XR_XIR_CTFE_OK) return status;
        xr_xir_owned_slot_move(run->frame,run->layout->offsets[run->function->parameter_count+vm->instruction],&reference);
        ++vm->instruction;return XR_XIR_CTFE_OK;
    }
    CtfeOwnedState bounded=*state;bounded.frame_spare-=(uint64_t)path.count*sizeof(*path.steps);
    bool object=xr_xir_place_kind(run->function,root_id)==XR_XIR_PLACE_OBJECT;
    XrXirValue cell=ctfe_root_operand(run,root_id),result={0};
    status=ctfe_value_type_admit(run,&bounded,op->type);

    if (status==XR_XIR_CTFE_OK && object) status=ctfe_value_graph_admit(run,&bounded,&cell);
    else if (status==XR_XIR_CTFE_OK && (!xr_xir_cell_in_domain(&cell,state->domain) || xr_xir_cell_module_storage(&cell))) status=XR_XIR_CTFE_NOT_SUPPORTED;
    uint64_t span=0;
    if (status==XR_XIR_CTFE_OK && !object)
        status=ctfe_projection_path_admit(&bounded,&cell,path.count,&span);
    if (status==XR_XIR_CTFE_OK) {
        XrXirValueAdmission admission=ctfe_value_admission(&bounded);
        status=ctfe_value_status(xr_xir_cell_project_authorized(op->type,&cell,&path,&state->authority,&admission,&result));
    }
    if (status==XR_XIR_CTFE_OK) {
        xr_xir_owned_slot_move(run->frame,run->layout->offsets[run->function->parameter_count+vm->instruction],&result);
        ++vm->instruction;
    }
    state->type_info=bounded.type_info;xr_xir_value_drop(&result);xr_compile_resources_free((void *)path.steps);return status;
}
