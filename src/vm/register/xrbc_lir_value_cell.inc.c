/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir_value_cell.inc.c - Exact Cell hooks from common ownership events
 */
static bool rbc_lir_cell_access(RbcLirCompiler *c,const XrLirInstructionView *i,bool *handled) {
    uint32_t cell;
    if (rbc_lir_captured_cell_point(c->input,c->function,i))
        cell=i->op==XR_LIR_CELL_NEW ? i->result : i->operands[0];
    else if (i->op==XR_LIR_MAP_BORROW && rbc_lir_captured_cell(c->input,rbc_lir_value_type(c,i->operands[0])))
        cell=i->operands[0];
    else return true;
    XrRbcValueAccess access={.operation=XR_RBC_VALUE_CELL,.result=i->result,.source=i->operands[0],
        .other=i->operand_count>1 ? i->operands[1] : 0,
        .index=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_CELL_OPERATION,cell)};
    if (!access.index) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Cell hook lost its exact common event");
    *handled=true;
    return rbc_lir_value_append(c,access);
}
