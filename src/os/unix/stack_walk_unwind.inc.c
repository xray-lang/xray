/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * stack_walk_unwind.inc.c - The frames of an overflowed thread on Linux
 *
 * The system unwinder walks through the signal frame. Its tables describe
 * every instruction, so it can start inside a prologue.
 */
#include <unwind.h>

typedef struct StackWalk {
    XrOsStackVisit visit;
    void *context;
} StackWalk;

/* Frames whose canonical frame address lies on the fault stack belong to
 * the report itself and the signal delivery, not to the overflow. */
static _Unwind_Reason_Code stack_step(struct _Unwind_Context *unwind, void *pointer) {
    const StackWalk *walk = pointer;
    uintptr_t fault = (uintptr_t)stack_fault;
    uintptr_t frame = (uintptr_t)_Unwind_GetCFA(unwind);
    if (fault && frame >= fault && frame - fault <= STACK_FAULT_BYTES) return _URC_NO_REASON;
    if (!_Unwind_GetIP(unwind)) return _URC_END_OF_STACK;
    uintptr_t start = (uintptr_t)_Unwind_GetRegionStart(unwind);
    return walk->visit(walk->context, start) ? _URC_NO_REASON : _URC_END_OF_STACK;
}

XR_FUNC void xr_os_stack_walk(XrOsStackVisit visit, void *context) {
    XR_DCHECK(visit, "a stack walk visits frames");
    StackWalk walk = {visit, context};
    (void)_Unwind_Backtrace(stack_step, &walk);
}

static bool stack_first_frame(void *context, uintptr_t function) {
    (void)context;
    (void)function;
    return false;
}

/* The first walk loads what the unwinder needs while that is still safe. */
static void stack_walk_prepare(void) {
    xr_os_stack_walk(stack_first_frame, NULL);
}

static void stack_walk_stopped(uintptr_t address, const void *context) {
    (void)address;
    (void)context;
}
