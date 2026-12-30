/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_obligations.inc.c - Definition-context control obligations
 *
 * KEY CONCEPT:
 *   Known escaping errors and uncertain suspension are separate obligations.
 */
#include "../types/xty_constraints.h"
#include "xxir_class_method_internal.h"
#include "xxir_implementation.h"
#include "xxir_reduce_obligations.inc.c"
/* The Source entry follows its synchronous access callback. Raw and external
 * collectors complete the same access admission using their fresh owner. */
typedef enum EffectDeclarationAdmission {
    EFFECT_DECLARATION_RECEIVER, EFFECT_DECLARATION_SOURCE
} EffectDeclarationAdmission;

static bool declaration_view_access_needed(const XrXirModule *module) {
    for (uint32_t t=0;module->types && t<module->types->count;++t) {
        XrXirTypeKind kind=module->types->nodes[t].kind;
        if (kind==XR_XIR_TYPE_SLICE || kind==XR_XIR_TYPE_MUT_SLICE ||
            kind==XR_XIR_TYPE_PTR || kind==XR_XIR_TYPE_MUT_PTR) return true;
    }
    return false;
}

/* Fills WALK, which the caller frees, with the cleanup copy around each
 * instruction. */
static XrXirStatus declaration_cleanups_read(XirEffectInput input, const XrXirCompileContext *remaining,
    uint32_t f, TaskExitWalk *walk) {
    VerifyContext context = {.remaining=*remaining,.module=input.module,.control=input.control,.location={.function=f}};
    return task_exit_walk(&input.module->functions[f], walk, &context);
}

/* A cause inside a cleanup is related to the entry of its innermost copy,
 * which has the position of the defer statement. */
static XrXirStatus declaration_function_suspend_verify(XirEffectInput input,
    const XrXirCompileContext *remaining, const XrXirEffects *facts, uint32_t f,
    XrXirDiagnostic *diagnostic, bool *follow_call) {
    const XrXirModule *module = input.module;
    const XrXirFunctionIdentity *functions = module->declarations->functions;
    if (!(functions[f].promises & XR_XIR_FUNCTION_NO_SUSPEND)) return XR_XIR_OK;
    XrXirFunctionEffects control;
    XrXirEffectWitness witness;
    XrXirStatus status = xir_effects_declaration_read(remaining, facts, f, &control, &witness);
    if (status != XR_XIR_OK) return status;
    if (control.suspend != XR_XIR_EFFECT_NONE) {
        *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NO_SUSPEND, 0};
        if (!witness.cause) return XR_XIR_BAD_STRUCTURE;
        diagnostic->instruction = witness.instruction;
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t b = 0; b < function->block_count; ++b) {
            XrXirBlock block = function->blocks[b];
            if (witness.instruction >= block.first && witness.instruction - block.first < block.count) {
                diagnostic->block = b; break;
            }
        }
        if (diagnostic->block != UINT32_MAX) {
            TaskExitWalk walk = {0};
            XrXirStatus read = declaration_cleanups_read(input, remaining, f, &walk);
            if (read == XR_XIR_OK) diagnostic->related = walk.within[witness.instruction];
            task_exit_walk_free(&walk);
            if (read != XR_XIR_OK) return read;
        }
        if (follow_call) *follow_call = witness.cause == XR_XIR_EFFECT_CAUSE_CALL;
        return XR_XIR_BAD_TYPE;
    }
    uint32_t origin, instruction;
    if (xir_effects_declaration_open_dispatch(facts, f, &origin, &instruction)) {
        uint32_t block = UINT32_MAX;
        if (origin < module->function_count) {
            const XrXirFunction *body = &module->functions[origin];
            for (uint32_t b = 0; b < body->block_count; ++b)
                if (instruction >= body->blocks[b].first &&
                    instruction - body->blocks[b].first < body->blocks[b].count) {
                    block = b;
                    break;
                }
        }
        status = XR_XIR_BAD_TYPE;
        *diagnostic = (XrXirDiagnostic){status, origin, block, instruction,
            XR_XIR_DIAGNOSTIC_NO_SUSPEND_DISPATCH,0};
    }
    return status;
}

/* A generator that is given up runs its cleanups where its consumer lets go of
 * it, and that place may not be able to wait. A cleanup of a generator may
 * therefore neither suspend nor create a task. A join in a cleanup copy ends a
 * scope of the generator itself. The diagnostic names the entry of the
 * innermost copy, which has the position of its defer statement. */
static XrXirStatus declaration_generator_cleanup_verify(XirEffectInput input,
    const XrXirCompileContext *remaining, const XrXirEffects *facts, uint32_t f, XrXirDiagnostic *diagnostic) {
    const XrXirFunction *function = &input.module->functions[f];
    if (!(input.module->declarations->functions[f].promises & XR_XIR_FUNCTION_GENERATOR)) return XR_XIR_OK;
    bool entered = false;
    for (uint32_t i = 0; i < function->instruction_count; ++i) entered |= task_cleanup_enter(function->instructions[i].op);
    if (!entered) return XR_XIR_OK;
    XrXirStatus status = XR_XIR_OK;
    TaskExitWalk walk = {0};
    uint8_t *effects = xir_compile_calloc(remaining, function->instruction_count, 1, &status);
    if (status == XR_XIR_OK) status = xir_effects_instructions_read(remaining, input, facts, f, effects);
    if (status == XR_XIR_OK) status = declaration_cleanups_read(input, remaining, f, &walk);
    for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
        if (!walk.within[i] || !effects[i] || function->instructions[i].op == XR_XIR_SCOPE_JOIN) continue;
        status = XR_XIR_BAD_TYPE;
        *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, walk.within[i] - 1,
            XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND, i + 1};
    }
    task_exit_walk_free(&walk);
    xr_compile_resources_free(effects);
    return status;
}

typedef struct DeclarationDispatchTrace {
    XirEffectInput input;
    const XrXirCompileContext *remaining;
    const XrXirEffects *facts;
    XrXirDiagnostic *diagnostic;
    uint32_t progress;
    XirClassMethodIndex class_methods;
} DeclarationDispatchTrace;

/* Follow the selected effect cause and preserve the order of independent failures. */
static XrXirStatus declaration_dispatch_trace(void *opaque, const XirSuspendCauseStep *step) {
    DeclarationDispatchTrace *trace = opaque;
    const XrXirModule *module = trace->input.module;
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t function = step->callee;
    XrXirStatus status = xir_receive_step(trace->input.control, &trace->progress);
    if (status != XR_XIR_OK || function >= module->function_count) return status;
    const XrXirFunctionIdentity *identity = &declarations->functions[function];
    if (!identity->nominal_owner || !(identity->promises & XR_XIR_FUNCTION_NO_SUSPEND)) return XR_XIR_OK;

    bool declared = (identity->promises & XR_XIR_FUNCTION_DECLARED_NO_SUSPEND) != 0;
    if (!declared && (identity->promises & XR_XIR_FUNCTION_OVERRIDE)) {
        status = xir_compile_class_method_index_prepare(trace->remaining, module, &trace->class_methods, trace->input.control);
        if (status == XR_XIR_OK) status = xir_compile_class_method_declared_no_suspend(module, &trace->class_methods,
            function, &declared, trace->input.control);
        if (status != XR_XIR_OK) return status;
    }
    const XrXirImplementationTable *implementations = declarations->implementations;
    const XrXirInterfaceTable *interfaces = module->types->interfaces;
    for (uint32_t r = 0; !declared && implementations && r < implementations->count; ++r) {
        status = xir_receive_step(trace->input.control, &trace->progress);
        if (status != XR_XIR_OK) return status;
        const XrXirImplementation *implementation = &implementations->records[r];
        for (uint32_t b = 0; !declared && b < implementation->binding_count; ++b) {
            status = xir_receive_step(trace->input.control, &trace->progress);
            if (status != XR_XIR_OK) return status;
            const XrXirImplementationBinding *binding = &implementation->bindings[b];
            if (binding->function != function) continue;
            const XrXirInterfaceDeclaration *interface = &interfaces->declarations[binding->requirement.declaration];
            const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
                interface->methods[binding->member].signature);
            declared = signature && (signature->flags & XR_XIR_CALLABLE_NO_SUSPEND);
        }
    }
    return declared ? declaration_function_suspend_verify(trace->input, trace->remaining, trace->facts,
        function, trace->diagnostic, NULL) : XR_XIR_OK;
}

/* A single obligation requires the full check below, including later functions. */
static bool declaration_effects_present(const XrXirModule *module) {
    if (!module->declarations) return false;
    if (module->declarations->implementations) return true;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (module->declarations->functions[f].promises & (XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_GENERATOR))
            return true;
        for (uint32_t i = 0; i < module->functions[f].instruction_count; ++i) {
            XrXirOp op = module->functions[f].instructions[i].op;
            if (xr_xir_op_is_spawn(op) || op == XR_XIR_CHANNEL_PRODUCE ||
                op == XR_XIR_TASK_AWAIT || op == XR_XIR_TASK_AWAIT_RESULT || op == XR_XIR_TASK_TIMEOUT ||
                op == XR_XIR_FUNCTION_REF || op == XR_XIR_CLASS_METHOD_REF || op == XR_XIR_GENERATOR_NEW ||
                xr_xir_op_advances_iterator(op) || op == XR_XIR_ITERATOR_CLOSE) return true;
            if (module->declarations->slot_count && (op == XR_XIR_CALL || op == XR_XIR_INVOKE ||
                op == XR_XIR_CALL_INDIRECT || op == XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(op))) return true;
            if (xir_reduce_call(module, &module->functions[f].instructions[i])) return true;
        }
    }
    return false;
}

/* A `sendable fn` runs on any worker, so all it captures is Sendable. Any other
 * function value stays with the task that made it. */
static XrXirStatus declaration_callable_captures_verify(XirEffectInput input,
    XrXirCompileContext *remaining, XrXirDiagnostic *diagnostic) {
    const XrXirModule *module = input.module;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        XrXirStatus status = xir_receive_poll(input.control);
        if (status != XR_XIR_OK) return status;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op != XR_XIR_FUNCTION_REF && op->op != XR_XIR_CLASS_METHOD_REF) continue;
            const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, op->type);
            if (!signature) return XR_XIR_BAD_STRUCTURE;
            if (!(signature->flags & XR_XIR_CALLABLE_SENDABLE)) continue;
            const bool method = op->op == XR_XIR_CLASS_METHOD_REF;
            const uint32_t count = method ? 1 : op->args[1];
            XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, f, 0}};
            for (uint32_t p = 0; p < count; ++p) {
                uint32_t argument = method ? op->args[0] : function->operands[op->args[0] + p];
                status = xr_xir_compile_type_markers_prove(remaining, &proof, xr_xir_operand_type(function, argument),
                    XR_XIR_CONSTRAINT_SENDABLE);
                if (status == XR_XIR_OK) continue;
                *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE, 0};
                return status;
            }
        }
    }
    return XR_XIR_OK;
}

static XrXirStatus declaration_calls_verify(XirEffectInput input, XrXirCompileContext *remaining,
    XrXirDiagnostic *diagnostic, const XrXirEffects *facts) {
    const XrXirModule *module = input.module;
    XrXirStatus status = declaration_callable_captures_verify(input, remaining, diagnostic);
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (xir_reduce_call(module, op)) {
                XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_REDUCE_DIRECT;
                status = op->op == XR_XIR_FUNCTION_REF ? XR_XIR_BAD_TYPE :
                    xir_reduce_combine(remaining, module, f, op, &reason);
                if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
                continue;
            }
            XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_NONE;
            if (op->op == XR_XIR_CHANNEL_PRODUCE) {
                const uint32_t callee = (uint32_t)xr_xir_started_call(function, op)->immediate;
                status = xir_compile_task_arguments_verified(remaining, module, callee);
                if (status == XR_XIR_BAD_TYPE) reason = XR_XIR_DIAGNOSTIC_TASK_SENDABLE;
                if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
                continue;
            }
            if (!xr_xir_op_is_spawn(op->op)) continue;
            status = xir_compile_worker_error_verify(remaining,module,(uint32_t)op->immediate);
            /* A thread's body runs on its own OS thread to its end. */
            if (status == XR_XIR_OK && xr_xir_type_is_thread(module->types, op->type)) {
                XrXirFunctionEffects body;
                status = xir_effects_declaration_read(remaining, facts, (uint32_t)op->immediate, &body, NULL);
                if (status == XR_XIR_OK && body.suspend != XR_XIR_EFFECT_NONE) {
                    status = XR_XIR_BAD_TYPE;
                    reason = XR_XIR_DIAGNOSTIC_THREAD_SUSPEND;
                }
            }
            if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
        }
    }
    bool follow_call = false;
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        status = declaration_function_suspend_verify(input, remaining, facts, f, diagnostic, &follow_call);
        if (status == XR_XIR_OK) status = declaration_generator_cleanup_verify(input, remaining, facts, f, diagnostic);
    }
    if (follow_call) {
        XrXirDiagnostic implementation = {XR_XIR_OK, UINT32_MAX, UINT32_MAX, UINT32_MAX,
            XR_XIR_DIAGNOSTIC_NONE,0};
        DeclarationDispatchTrace trace = {input, remaining, facts, &implementation, 0, {0}};
        XrXirStatus obligation = xir_effects_suspend_trace(facts, diagnostic->function, UINT32_MAX,
            declaration_dispatch_trace, &trace, input.control);
        xir_compile_class_method_index_free(&trace.class_methods);
        if (obligation != XR_XIR_OK) {
            status = obligation;
            if (implementation.status != XR_XIR_OK) *diagnostic = implementation;
            else diagnostic->status = obligation;
        }
    }
    return status;
}

/* Borrow PREPARED throughout verification. Without it, keep the temporary
 * derivation for all the checks that need it and release it here. */
static XrXirStatus declaration_effects_verify(XirEffectInput input, XrXirCompileContext *remaining,
    XrXirDiagnostic *diagnostic, const XrXirEffects *prepared, EffectDeclarationAdmission admission) {
    const XrXirModule *module = input.module;
    XrXirStatus status = prepared ? xir_effects_local_errors_verify_input(remaining, input, prepared, diagnostic) :
        xir_compile_local_errors_verify(remaining, module, diagnostic);
    if (status != XR_XIR_OK) return status;
    bool access = admission == EFFECT_DECLARATION_RECEIVER && declaration_view_access_needed(module);
    bool templated = module->provenance && module->provenance->kind == XR_XIR_EVIDENCE_TEMPLATE;
    if (!access && !templated && !declaration_effects_present(module)) return XR_XIR_OK;
    XrXirEffects *owned = NULL;
    if (!prepared) status = xir_effects_infer_lifetimes_input(remaining, input, &owned, diagnostic);
    const XrXirEffects *facts = prepared ? prepared : owned;
    if (status == XR_XIR_OK && (templated || module->declarations))
        status = xir_effects_parameters_match_input(remaining, input, facts);
    if (status == XR_XIR_OK && module->declarations)
        status = xir_effects_module_borrows_verify_input(remaining, input, facts, diagnostic);
    if (status == XR_XIR_OK && access)
        status = xir_compile_view_cell_access_verified_input(remaining, input, facts, diagnostic);
    if (status == XR_XIR_OK && module->declarations)
        status = declaration_calls_verify(input, remaining, diagnostic, facts);
    xr_xir_compile_effects_free(owned);
    return status;
}
