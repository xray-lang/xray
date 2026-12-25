/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_slot.inc.c - Module constants that have a known value
 *
 * KEY CONCEPT:
 *   An evaluation runs no module initializer. A constant whose initializer
 *   stores a literal has the same value without one, so a read gives that
 *   value. Every other slot stays out of reach.
 */
static bool ctfe_slot_opcode(const XrXirFunction *body,const XrXirInstruction *op) {
    return op->op==XR_XIR_SLOT_PLACE || xr_xir_op_reads_slot(body,op);
}
/* The value that the initializer of its module stores in SLOT. */
static bool ctfe_slot_literal(const XrXirModule *module,uint32_t slot,int64_t *bits) {
    const XrXirDeclarations *d=module->declarations;
    if (!d || slot>=d->slot_count || d->slots[slot].mutable || d->slots[slot].module>=d->module_count) return false;
    const XrXirType type=d->slots[slot].type;
    const uint32_t initializer=d->modules[d->slots[slot].module].initializer;
    if ((!xr_xir_type_is_integer(type) && type!=XR_XIR_BOOL && type!=XR_XIR_RUNE) || initializer>=module->function_count)
        return false;
    const XrXirFunction *body=&module->functions[initializer];
    for (uint32_t i=0;i<body->instruction_count;++i) {
        const XrXirInstruction *op=&body->instructions[i];
        if (op->op!=XR_XIR_PLACE_INIT || op->args[0]<body->parameter_count || op->args[1]<body->parameter_count) continue;
        const XrXirInstruction *place=&body->instructions[op->args[0]-body->parameter_count];
        if (place->op!=XR_XIR_SLOT_PLACE || place->immediate!=slot) continue;
        const XrXirInstruction *value=&body->instructions[op->args[1]-body->parameter_count];
        if (value->op!=XR_XIR_CONST_INT && value->op!=XR_XIR_CONST_BOOL && value->op!=XR_XIR_CONST_RUNE) return false;
        *bits=value->immediate;return true;
    }
    return false;
}
/* A place serves only the reads that follow it, and each of them is checked. */
static bool ctfe_slot_admit(const XrXirModule *module,const XrXirFunction *body,const XrXirInstruction *op) {
    if (op->op!=XR_XIR_SLOT_PLACE) op=&body->instructions[op->args[0]-body->parameter_count];
    int64_t bits;
    return op->immediate>=0 && op->immediate<=UINT32_MAX && ctfe_slot_literal(module,(uint32_t)op->immediate,&bits);
}
static XrXirCtfeStatus ctfe_slot_step(ScalarRun *run,uint32_t *cursor,CtfeOwnedState *state,const XrXirArtifact *artifact) {
    const XrXirFunction *body=run->function;
    const XrXirInstruction *op=&body->instructions[*cursor];
    if (op->op==XR_XIR_SLOT_PLACE) { ++*cursor;return XR_XIR_CTFE_OK; }
    const uint32_t slot=(uint32_t)body->instructions[op->args[0]-body->parameter_count].immediate;
    if (!state->slot_values) {
        void *memory=NULL;
        XrXirCtfeStatus status=ctfe_compile_status(xir_compile_resource_status(xr_compile_resources_calloc(
            artifact->context.resources,run->module->declarations->slot_count,sizeof(*state->slot_values),&memory)));
        if (status!=XR_XIR_CTFE_OK) return status;
        state->slot_values=memory;
    }
    CtfeSlotValue *value=&state->slot_values[slot];
    if (!value->known && !ctfe_slot_literal(run->module,slot,&value->bits)) return XR_XIR_CTFE_NOT_SUPPORTED;
    value->known=true;
    xr_xir_scalar_store(run->frame,run->layout->offsets[body->parameter_count+*cursor],value->bits);
    ++*cursor;return XR_XIR_CTFE_OK;
}
