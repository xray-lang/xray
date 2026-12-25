/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_thread.inc.c - Lower a Thread's join and done
 *
 * KEY CONCEPT:
 *   A Thread handle is a task handle whose body never suspends. join blocks
 *   its caller and yields the body's result or raises its panic; done reads
 *   whether the body has finished. Neither suspends, so both are ordinary
 *   instructions.
 */
static bool lower_thread_instruction(LowerFunction *f, uint32_t block, uint32_t index, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    uint32_t result = f->source->parameter_count + index;
    *handled = op->op == XR_XIR_THREAD_JOIN || op->op == XR_XIR_THREAD_DONE;
    if (!*handled) return true;
    XrLirValue thread;
    if (!lower_value(f, op->args[0], &thread)) return false;
    bool join = op->op == XR_XIR_THREAD_JOIN;
    const bool wrapped = join && lower_task_wraps(c, xr_xir_operand_type(f->source, op->args[0]));
    XrLirInstruction read = {.op = join ? XR_LIR_THREAD_JOIN : XR_LIR_THREAD_DONE,
        .type = !join ? XR_LIR_I1 : wrapped ? XR_LIR_ARRAY : lower_type(c, op->type), .operands = &thread, .operand_count = 1,
        .source = lower_source_at(c, true)};
    if (!lower_build(c, read.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, f->blocks[block], &read) :
        xr_lir_emit_value(c->module, f->blocks[block], &read, &f->values[result]))) return false;
    return lower_fail_runtime(f, block) && (!wrapped ||
        lower_task_unwrap(c, f->blocks[block], lower_type(c, op->type), read.source, &f->values[result]));
}
