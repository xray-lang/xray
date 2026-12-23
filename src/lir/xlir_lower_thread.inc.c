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
 *   instructions, and a handle read out of an Array retires right after them.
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
    XrLirInstruction read = {.op = join ? XR_LIR_THREAD_JOIN : XR_LIR_THREAD_DONE,
        .type = join ? lower_type(c, op->type) : XR_LIR_I1, .operands = &thread, .operand_count = 1,
        .source = lower_source_at(c, true)};
    if (!lower_build(c, read.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, f->blocks[block], &read) :
        xr_lir_emit_value(c->module, f->blocks[block], &read, &f->values[result]))) return false;
    if (!lower_fail_runtime(f, block)) return false;
    return !f->array_task_release || lower_release_task_definition(f, block, f->array_task_release[index], false);
}
