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
#include "xxir_parallel_obligations.inc.c"
/* The Source entry follows its synchronous access callback. Raw and external
 * collectors complete the same access admission using their fresh owner. */
typedef enum EffectDeclarationAdmission {
    EFFECT_DECLARATION_OWNED, EFFECT_DECLARATION_OPTIONAL, EFFECT_DECLARATION_SOURCE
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
    const XrXirCompileContext *remaining, const XrXirEffects *facts, uint32_t f, XrXirDiagnostic *diagnostic) {
    const XrXirModule *module = input.module;
    const XrXirFunctionIdentity *functions = module->declarations->functions;
    if (!(functions[f].promises & XR_XIR_FUNCTION_NO_SUSPEND)) return XR_XIR_OK;
    XrXirEffect task=XR_XIR_EFFECT_UNKNOWN;
    XrXirEffectFacts fact_read=xir_effects_declaration_read(remaining,facts,f,&task);
    if (fact_read.status!=XR_XIR_OK) return fact_read.status;
    XrXirStatus status = XR_XIR_OK;
    if (fact_read.control.suspend != XR_XIR_EFFECT_NONE) {
        *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NO_SUSPEND, 0};
        status = XR_XIR_BAD_TYPE;
        const XrXirEffectWitness *witness=&fact_read.suspend_witness;
        if (!witness->cause) return XR_XIR_BAD_STRUCTURE;
        diagnostic->instruction = witness->instruction;
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t b = 0; b < function->block_count; ++b) {
            XrXirBlock block = function->blocks[b];
            if (witness->instruction >= block.first && witness->instruction - block.first < block.count) {
                diagnostic->block = b; break;
            }
        }
        if (diagnostic->block != UINT32_MAX) {
            TaskExitWalk walk = {0};
            XrXirStatus read = declaration_cleanups_read(input, remaining, f, &walk);
            if (read == XR_XIR_OK) diagnostic->related = walk.within[witness->instruction];
            task_exit_walk_free(&walk);
            if (read != XR_XIR_OK) return read;
        }
    }
    uint32_t origin, instruction;
    if (status == XR_XIR_OK &&
        xir_effects_declaration_open_dispatch(facts, f, &origin, &instruction)) {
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
        function, trace->diagnostic) : XR_XIR_OK;
}

/* Why a new task cannot run a body that needs this authority. */
static XrXirDiagnosticReason declaration_root_refusal(XrXirRootEffects root) {
    return root.requires_root ? XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED :
        root.unresolved ? XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED :
        root.requires_pinned ? XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED : XR_XIR_DIAGNOSTIC_NONE;
}
/* The pump of a stream runs the body of its generator on a task of its own. */
static XrXirStatus declaration_stream_verify(const XrXirCompileContext *remaining, const XrXirModule *module,
    const XrXirEffects *facts, const XrXirInstruction *generator, XrXirDiagnosticReason *reason) {
    const uint32_t callee = (uint32_t)generator->immediate;
    XrXirStatus status = xir_compile_task_arguments_verified(remaining, module, callee);
    if (status == XR_XIR_BAD_TYPE) *reason = XR_XIR_DIAGNOSTIC_TASK_SENDABLE;
    if (status != XR_XIR_OK) return status;
    const XrXirEffectFacts body = xir_effects_declaration_read(remaining, facts, callee, NULL);
    if (body.status != XR_XIR_OK) return body.status;
    *reason = declaration_root_refusal(body.root);
    return *reason == XR_XIR_DIAGNOSTIC_NONE ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}

static XrXirStatus declaration_effects_verify(XirEffectInput input,
    XrXirCompileContext *remaining, XrXirDiagnostic *diagnostic, const XrXirEffects *prepared, XrXirEffects **output, EffectDeclarationAdmission admission) {
    const XrXirModule *module=input.module;
    bool require_owned=admission!=EFFECT_DECLARATION_OPTIONAL;
    bool access=admission!=EFFECT_DECLARATION_SOURCE && declaration_view_access_needed(module);
    XrXirStatus local=prepared?xir_effects_local_errors_verify_input(remaining,input,prepared,diagnostic):
        xir_compile_local_errors_verify(remaining,module,diagnostic);
    if (local!=XR_XIR_OK) return local;
    bool templated = module->provenance && module->provenance->kind == XR_XIR_EVIDENCE_TEMPLATE;
    if (output && (*output || prepared)) return XR_XIR_BAD_STRUCTURE;
    if (!module->declarations) {
        if (!access && !templated && (!output || !require_owned)) return XR_XIR_OK;
        XrXirEffects *owned = NULL;
        XrXirStatus status = prepared ? XR_XIR_OK :
            xir_effects_infer_lifetimes_input(remaining,input,&owned,diagnostic);
        if (status == XR_XIR_OK && templated) status = xir_effects_parameters_match_input(remaining,
            input, prepared ? prepared : owned);
        if (status==XR_XIR_OK && access)
            status=xir_compile_view_cell_access_verified_input(remaining,input,prepared?prepared:owned,diagnostic);
        if (status==XR_XIR_OK && output) { *output=owned;owned=NULL; }
        xr_xir_compile_effects_free(owned);
        return status;
    }
    bool present = access || templated || module->declarations->implementations != NULL;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (module->declarations->functions[f].promises & (XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_GENERATOR)) present = true;
        for (uint32_t i = 0; i < module->functions[f].instruction_count; ++i) {

            XrXirOp op = module->functions[f].instructions[i].op;
            if (xr_xir_op_is_spawn(op) || op == XR_XIR_CHANNEL_PRODUCE ||
                xir_parallel_range_call(module, &module->functions[f].instructions[i]) ||
                op == XR_XIR_TASK_AWAIT || op==XR_XIR_TASK_AWAIT_RESULT || op == XR_XIR_TASK_TIMEOUT ||
                op == XR_XIR_FUNCTION_REF || op == XR_XIR_CLASS_METHOD_REF ||
                op==XR_XIR_GENERATOR_NEW || op==XR_XIR_ITERATOR_HAS_NEXT || (op==XR_XIR_ITERATOR_NEXT || op==XR_XIR_ITERATOR_NTH || op==XR_XIR_ITERATOR_CLOSE) ||
                (module->declarations->slot_count && (op==XR_XIR_CALL || op==XR_XIR_INVOKE ||
                    op==XR_XIR_CALL_INDIRECT || op==XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(op)))) present = true;
        }
    }
    if (!present) return output && require_owned ? xir_effects_infer_lifetimes_input(remaining,input,output,diagnostic) : XR_XIR_OK;
    XrXirEffects *effects = NULL;
    XrXirStatus status = prepared ? XR_XIR_OK : xir_effects_infer_lifetimes_input(remaining,input,&effects,diagnostic);
    const XrXirEffects *facts = prepared ? prepared : effects;
    if (status == XR_XIR_OK) status = xir_effects_parameters_match_input(remaining, input, facts);
    if (status == XR_XIR_OK) status = xir_effects_module_borrows_verify_input(remaining, input, facts, diagnostic);
    if (status == XR_XIR_OK && access)
        status=xir_compile_view_cell_access_verified_input(remaining,input,facts,diagnostic);
    if (status == XR_XIR_OK) status = xir_effects_verify_callable_roots_input(input, facts, remaining, diagnostic);
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {

            const XrXirInstruction *op = &function->instructions[i];
            if (xir_parallel_range_call(module, op)) {
                XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_PARALLEL_CALLBACK;
                if (op->op == XR_XIR_FUNCTION_REF) {
                    reason = XR_XIR_DIAGNOSTIC_PARALLEL_DIRECT;
                    status = XR_XIR_BAD_TYPE;
                } else status = xir_parallel_callback(remaining, module, facts, f, op, &reason);
                if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
                continue;
            }
            if (op->op == XR_XIR_CHANNEL_PRODUCE) {
                XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_NONE;
                status = declaration_stream_verify(remaining, module, facts, xr_xir_started_call(function, op), &reason);
                if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
                continue;
            }
            if (!xr_xir_op_is_spawn(op->op)) continue;
            XrXirRootEffects root = {0};
            if (!xr_xir_op_is_main_spawn(op->op))
                status = xir_effects_spawn_read(remaining, facts, f, i, xr_xir_op_is_pinned_spawn(op->op), &root);
            XrXirDiagnosticReason reason = status == XR_XIR_BAD_TYPE ? declaration_root_refusal(root) :
                XR_XIR_DIAGNOSTIC_NONE;
            if (status == XR_XIR_OK) status = xir_compile_worker_error_verify(remaining,module,(uint32_t)op->immediate);
            /* A thread's body runs on its own OS thread to its end. */
            if (status == XR_XIR_OK && xr_xir_type_is_thread(module->types, op->type)) {
                XrXirEffectFacts body = xir_effects_declaration_read(remaining, facts, (uint32_t)op->immediate, NULL);
                status = body.status;
                if (status == XR_XIR_OK && body.control.suspend != XR_XIR_EFFECT_NONE) {
                    status = XR_XIR_BAD_TYPE;
                    reason = XR_XIR_DIAGNOSTIC_THREAD_SUSPEND;
                }
            }
            if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason, 0};
        }
    }
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
        status = declaration_function_suspend_verify(input, remaining, facts, f, diagnostic);
        if (status == XR_XIR_OK) status = declaration_generator_cleanup_verify(input, remaining, facts, f, diagnostic);
    }
    if (status == XR_XIR_BAD_TYPE && diagnostic->reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND) {
        XrXirEffectFacts failed = xir_effects_declaration_read(remaining, facts, diagnostic->function, NULL);
        if (failed.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL) {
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
    }
    if (status==XR_XIR_OK && output) { *output=effects;effects=NULL; }
    xr_xir_compile_effects_free(effects);
    return status;
}
