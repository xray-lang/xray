/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir_value_callable.inc.c - Function values over their common homes
 */
static uint32_t rbc_lir_callable_event(RbcLirCompiler *c, uint32_t kind, uint32_t value) {
    if (!c->homes) return 0;
    for (size_t n=0;n<c->homes->event_count;++n) {
        const XrLirHomeEvent *event=&c->homes->events[n];
        if (event->kind==kind && event->block==c->diagnostic->block &&
            event->instruction==c->diagnostic->instruction && (!value || event->source==value))
            return n<UINT32_MAX ? (uint32_t)n+1 : 0;
    }
    return 0;
}
static bool rbc_lir_function_environment(RbcLirCompiler *c, const XrLirInstructionView *instruction,
    XrRbcValueAccess *access) {
    const XrLirValueHome *home=&c->homes->values[instruction->result];
    XrLirClosureTarget target={0};
    if (xr_lir_closure_target_view(c->input,(XrLirFunction){c->input,instruction->callee},&target)!=XR_LIR_OK)
        return rbc_lir_fail(c,XR_RBC_COMPILE_UNSUPPORTED,"callable environment has no admitted capture receiver");
    access->operation=XR_RBC_VALUE_FUNCTION_NEW;
    access->index=c->functions[instruction->callee-1]-1;
    access->source=access->other=0;
    access->count=instruction->operand_count;
    if (!rbc_lir_value_arguments(c,instruction->operands,instruction->operand_count,&access->first)) return false;
    bool heap=instruction->bits==XR_LIR_CLOSURE_OWNED;
    if (heap ? !home->environment_type : home->environment_type!=0)
        return rbc_lir_fail(c,XR_RBC_COMPILE_UNSUPPORTED,"constructor has no complete environment receiver");
    /* A function without captures is its entry and at most the module State. */
    if (heap || !target.capture_count) return true;
    /* The frame row keeps the function value and one word per capture. */
    if (instruction->operand_count>(UINT32_MAX-sizeof(XrtFunction))/8)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"frame environment exceeds indexed storage");
    size_t bytes=sizeof(XrtFunction)+(size_t)instruction->operand_count*8;
    if (c->environment_count==UINT32_MAX || bytes>UINT32_MAX-c->environment_size)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"frame environments exceed indexed storage");
    void *storage=c->environments;
    if (!rbc_lir_grow(c,&storage,&c->environment_capacity,c->environment_count+1,sizeof(*c->environments))) return false;
    c->environments=storage;
    access->window=(uint32_t)c->environment_count+1;
    c->environments[c->environment_count++]=(XrRbcEnvironment){access->index,c->environment_size,UINT32_MAX};
    c->environment_size+=(uint32_t)bytes;
    return true;
}
/* The last call row that was found, as an ordinal in typed code. */
static bool rbc_lir_slice_call_ordinal(RbcLirCompiler *c, uint32_t *ordinal) {
    if (c->value_call_cursor>UINT32_MAX)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"Slice call ordinal exceeds typed code");
    *ordinal=(uint32_t)c->value_call_cursor;
    return true;
}
static bool rbc_lir_function_access(RbcLirCompiler *c, const XrLirInstructionView *instruction,
    XrRbcValueAccess *access) {
    if (instruction->op==XR_LIR_FUNCTION_REF) return rbc_lir_function_environment(c,instruction,access);
    if (instruction->op==XR_LIR_CALL_INDIRECT) {
        access->operation=XR_RBC_VALUE_FUNCTION_CALL;
        access->index=rbc_lir_callable_ordinal(c,rbc_lir_value_type(c,instruction->operands[0]))+1;
        access->other=0; access->count=instruction->operand_count-1;
        access->window=c->register_count-instruction->operand_count;
        if (rbc_lir_slice_type(c->input,instruction->type)) {
            if (!rbc_lir_home_call(c)) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Slice call lost its home row");
            if (!rbc_lir_slice_call_ordinal(c,&access->other)) return false;
        }
        return rbc_lir_value_arguments(c,instruction->operands+1,access->count,&access->first);
    }
    /* Without an owner of its own the result is the same value again. */
    access->operation=c->homes->values[instruction->result].owner_count ? XR_RBC_VALUE_COPY :
        XR_RBC_VALUE_FUNCTION_ALIAS;
    access->source=instruction->operands[0];
    access->other=0;
    return true;
}
