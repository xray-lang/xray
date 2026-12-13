/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_dispatch_replicated.inc.c - Handlers that exist once per dispatch copy.
 *
 * KEY CONCEPT:
 *   The interpreter includes this file once for the base handlers and once
 *   per copy, with XR_RBC_RCASE naming the copy's labels. Each inclusion is a
 *   separate block ending in its own indirect jump, so two occurrences of one
 *   opcode in a loop can be predicted independently.
 */
XR_RBC_RCASE(MOV) {
    XR_RBC_SLOT(XR_RBC_A()) = XR_RBC_SLOT(XR_RBC_B());
    XR_RBC_NEXT();
}
XR_RBC_RCASE(LOADK) {
    uint32_t index = instruction >> 16;
    XR_RBC_REG(XR_RBC_A()) = constants[index];
    XR_RBC_NEXT();
}
XR_RBC_RCASE(LOADI) {
    uint32_t bits = instruction >> 16;
    int64_t value = bits <= INT16_MAX ? (int64_t) bits : (int64_t) bits - 65536;
    XR_RBC_REG(XR_RBC_A()) = (uint64_t) value;
    XR_RBC_NEXT();
}
XR_RBC_RCASE(ADD) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) + XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_RCASE(ADDI) {
    uint64_t value = XR_RBC_C() <= INT8_MAX ? (uint64_t)XR_RBC_C() : (uint64_t)XR_RBC_C() - 256;
    XR_RBC_REG(XR_RBC_A()) = XR_RBC_REG(XR_RBC_B()) + value;
    XR_RBC_NEXT();
}
XR_RBC_RCASE(SUBI) {
    uint64_t value = XR_RBC_C() <= INT8_MAX ? (uint64_t)XR_RBC_C() : (uint64_t)XR_RBC_C() - 256;
    XR_RBC_REG(XR_RBC_A()) = XR_RBC_REG(XR_RBC_B()) - value;
    XR_RBC_NEXT();
}
XR_RBC_RCASE(SUB) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) - XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_RCASE(MUL) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) * XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_RCASE(MULI) {
    uint64_t value = XR_RBC_C() <= INT8_MAX ? (uint64_t)XR_RBC_C() : (uint64_t)XR_RBC_C() - 256;
    XR_RBC_REG(XR_RBC_A()) = XR_RBC_REG(XR_RBC_B()) * value;
    XR_RBC_NEXT();
}
/* Each comparison owns its handler and dispatches both successors itself,
 * so a loop's back edge and its exit are predicted at that comparison rather
 * than at a dispatch shared by every jump. */
XR_RBC_RCASE(LTI) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) < XR_RBC_IMMEDIATE_RHS()); }
XR_RBC_RCASE(LEI) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) <= XR_RBC_IMMEDIATE_RHS()); }
XR_RBC_RCASE(GTI) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) > XR_RBC_IMMEDIATE_RHS()); }
XR_RBC_RCASE(GEI) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) >= XR_RBC_IMMEDIATE_RHS()); }
XR_RBC_RCASE(EQI) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) == XR_RBC_IMMEDIATE_RHS()); }
XR_RBC_RCASE(LT) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) < xr_rbc_signed(XR_RBC_REG(XR_RBC_B()))); }
XR_RBC_RCASE(LE) { XR_RBC_BRANCH(xr_rbc_signed(XR_RBC_REG(XR_RBC_A())) <= xr_rbc_signed(XR_RBC_REG(XR_RBC_B()))); }
XR_RBC_RCASE(EQ) { XR_RBC_BRANCH(XR_RBC_REG(XR_RBC_A()) == XR_RBC_REG(XR_RBC_B())); }
XR_RBC_RCASE(LTU) { XR_RBC_BRANCH(XR_RBC_REG(XR_RBC_A()) < XR_RBC_REG(XR_RBC_B())); }
XR_RBC_RCASE(LEU) { XR_RBC_BRANCH(XR_RBC_REG(XR_RBC_A()) <= XR_RBC_REG(XR_RBC_B())); }
// Preparation checked the target; unsigned addition also handles backedges.
XR_RBC_RCASE(JMP) { XR_RBC_TAKE_JUMP(); }
XR_RBC_RCASE(ARRAY_HELD_GET) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_B()).array;
    uint64_t index = XR_RBC_REG(XR_RBC_C());
    if (XR_UNLIKELY(index >= array->length))
        xrt_fatal_index(xrt_exec_current(), XR_RBC_SOURCE(), xr_rbc_signed(index), array->length);
    memcpy(&XR_RBC_REG(XR_RBC_A()), array->elements + (size_t)index * sizeof(uint64_t), sizeof(uint64_t));
    XR_RBC_NEXT();
}
XR_RBC_RCASE(ARRAY_HELD_LEN) {
    XR_RBC_REG(XR_RBC_A()) = (uint64_t)((const XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_B()).array)->length;
    XR_RBC_NEXT();
}
