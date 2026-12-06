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
#include "xxir_constraints.h"
#include "xxir_class_method_internal.h"
#include "xxir_implementation.h"
#include "xxir_callable_root_obligations.inc.c"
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

/* Admitted cleanup owners strictly precede the helper. Nested defers inherit
 * the original lexical function's generator restriction. A nested function
 * literal is its own function and starts a new lexical boundary. */
static bool declaration_generator_cleanup(const XrXirFunctionIdentity *functions, uint32_t f) {
    uint32_t owner = functions[f].cleanup_owner;
    while (owner) {
        const XrXirFunctionIdentity *function = &functions[owner - 1];
        if (!function->cleanup_owner) return (function->promises & XR_XIR_FUNCTION_GENERATOR) != 0;
        owner = function->cleanup_owner;
    }
    return false;
}

static XrXirStatus declaration_function_suspend_verify(const XrXirModule *module,
    const XrXirCompileContext *remaining, const XrXirEffects *facts, uint32_t f, XrXirDiagnostic *diagnostic) {
    const XrXirFunctionIdentity *functions = module->declarations->functions;
    bool cleanup = functions[f].cleanup_owner != 0;
    bool no_suspend = (functions[f].promises & XR_XIR_FUNCTION_NO_SUSPEND) != 0;
    if (!cleanup && !no_suspend) return XR_XIR_OK;
    XrXirEffect task=XR_XIR_EFFECT_UNKNOWN;
    XrXirEffectFacts fact_read=xir_effects_declaration_read(remaining,facts,f,&task);
    if (fact_read.status!=XR_XIR_OK) return fact_read.status;
    bool generator_cleanup = cleanup && (task != XR_XIR_EFFECT_NONE || fact_read.control.suspend != XR_XIR_EFFECT_NONE) &&
        declaration_generator_cleanup(functions, f);
    if (generator_cleanup && task != XR_XIR_EFFECT_NONE) {
        *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, UINT32_MAX,
            XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND};
        return XR_XIR_BAD_TYPE;
    }
    const XrXirFunctionEffects *fact = &fact_read.control;
    XrXirStatus status = XR_XIR_OK;
    bool cleanup_throws = cleanup && fact->throws == XR_XIR_EFFECT_MAY;
    if (cleanup_throws || ((no_suspend || generator_cleanup) && fact->suspend != XR_XIR_EFFECT_NONE)) {
        *diagnostic = (XrXirDiagnostic){XR_XIR_BAD_TYPE, f, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE};
        diagnostic->reason = cleanup_throws ? XR_XIR_DIAGNOSTIC_CLEANUP_THROW :
            generator_cleanup ? XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND : XR_XIR_DIAGNOSTIC_NO_SUSPEND;
        status = XR_XIR_BAD_TYPE;
        if (diagnostic->reason != XR_XIR_DIAGNOSTIC_CLEANUP_THROW) {
            XrXirEffectFacts witness_read=fact_read;
            const XrXirEffectWitness *witness=(witness_read.status==XR_XIR_OK && witness_read.suspend_witness.cause!=0?&witness_read.suspend_witness:NULL);
            if (!witness) return XR_XIR_BAD_STRUCTURE;
            diagnostic->instruction = witness->instruction;
            const XrXirFunction *function = &module->functions[f];
            for (uint32_t b = 0; b < function->block_count; ++b) {
                XrXirBlock block = function->blocks[b];
                if (witness->instruction >= block.first && witness->instruction - block.first < block.count) {
                    diagnostic->block = b; break;
                }
            }
        }
    }
    uint32_t origin, instruction;
    if (status == XR_XIR_OK && no_suspend &&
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
            XR_XIR_DIAGNOSTIC_NO_SUSPEND_DISPATCH};
    }
    return status;
}

/* Reporting the same failure on the owning function hides the defer that
 * actually introduced it. Follow only registered children with the same
 * failed obligation, leaving independent declaration diagnostics in order. */
static XrXirStatus declaration_cleanup_diagnostic(XirEffectInput input,
    const XrXirCompileContext *memory, const XrXirEffects *facts, XrXirDiagnostic *diagnostic) {
    const XrXirModule *module = input.module;
    uint32_t progress = 0;
    for (uint32_t depth = 0; depth < module->function_count; ++depth) {
        uint32_t owner = diagnostic->function;
        const XrXirFunction *body = &module->functions[owner];
        bool specific = diagnostic->instruction != UINT32_MAX;
        if (specific && diagnostic->instruction >= body->instruction_count) return XR_XIR_BAD_STRUCTURE;
        if (!specific && diagnostic->reason != XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND) return XR_XIR_BAD_TYPE;
        uint32_t first = specific ? diagnostic->instruction : 0;
        uint32_t limit = specific ? first + 1 : body->instruction_count;
        bool found = false;
        for (uint32_t i = first; i < limit; ++i) {
            XrXirStatus status = xir_receive_step(input.control, &progress);
            if (status != XR_XIR_OK) return status;
            const XrXirInstruction *op = &body->instructions[i];
            if (!specific && xr_xir_op_is_spawn(op->op)) break;
            if (op->op != XR_XIR_CLEANUP_REGISTER) continue;
            uint32_t child = (uint32_t)op->immediate;
            if (child >= module->function_count || module->declarations->functions[child].cleanup_owner != owner + 1)
                return XR_XIR_BAD_STRUCTURE;
            XrXirDiagnostic nested = {0};
            status = declaration_function_suspend_verify(module, memory, facts, child, &nested);
            if (status == XR_XIR_OK) continue;
            if (status != XR_XIR_BAD_TYPE) return status;
            if (nested.reason != diagnostic->reason) continue;
            *diagnostic = nested;
            found = true;
            break;
        }
        if (!found) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_BAD_STRUCTURE;
}

typedef struct DeclarationDispatchTrace {
    XirEffectInput input;
    const XrXirCompileContext *remaining;
    const XrXirEffects *facts;
    XrXirDiagnostic *diagnostic;
    uint32_t progress;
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
        status = xir_compile_class_method_declared_no_suspend(module, function, &declared, trace->input.control);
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
    return declared ? declaration_function_suspend_verify(module, trace->remaining, trace->facts,
        function, trace->diagnostic) : XR_XIR_OK;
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

        uint32_t owner = module->declarations->functions[f].cleanup_owner;
        if (module->declarations->functions[f].promises & XR_XIR_FUNCTION_NO_SUSPEND) present = true;
        for (uint32_t i = 0; i < module->functions[f].instruction_count; ++i) {

            XrXirOp op = module->functions[f].instructions[i].op;
            if (xr_xir_op_is_spawn(op) || xir_parallel_range_call(module, &module->functions[f].instructions[i]) ||
                op == XR_XIR_TASK_AWAIT || op==XR_XIR_TASK_AWAIT_RESULT || op == XR_XIR_TASK_TIMEOUT ||
                op == XR_XIR_FUNCTION_REF || op == XR_XIR_CLASS_METHOD_REF ||
                op==XR_XIR_GENERATOR_NEW || op==XR_XIR_ITERATOR_HAS_NEXT || (op==XR_XIR_ITERATOR_NEXT || op==XR_XIR_ITERATOR_NTH || op==XR_XIR_ITERATOR_CLOSE) ||
                (module->declarations->slot_count && (op==XR_XIR_CALL || op==XR_XIR_INVOKE ||
                    op==XR_XIR_CALL_INDIRECT || op==XR_XIR_INVOKE_INDIRECT || op==XR_XIR_CALL_REQUIREMENT))) present = true;
        }
        if (!owner) continue;
        present = true;
        *diagnostic = (XrXirDiagnostic){XR_XIR_OK, f, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE};
        if (module->functions[f].result != XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
        if (module->generics) {
            const XrXirGeneric *body = &module->generics[f], *parent = &module->generics[owner - 1];
            if (body->parameter_count != parent->parameter_count) return XR_XIR_BAD_TYPE;
            for (uint32_t p = 0; p < body->parameter_count; ++p) {

                XrXirStatus status = xr_xir_compile_constraint_records_match(remaining, module->types, body->constraints[p], module->types, parent->constraints[p], body->parameter_count);
                if (status != XR_XIR_OK) return status;
            }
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
    if (status == XR_XIR_OK) status = declaration_callable_root_verify(input, facts, remaining, diagnostic);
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
                if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason};
                continue;
            }
            if (!xr_xir_op_is_spawn(op->op)) continue;
            XrXirRootEffects root = {0};
            if (!xr_xir_op_is_main_spawn(op->op))
                status = xir_effects_spawn_read(remaining, facts, f, i, xr_xir_op_is_pinned_spawn(op->op), &root);
            XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_NONE;
            if (status == XR_XIR_BAD_TYPE) {
                if (root.requires_root) reason = XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED;
                else if (root.unresolved) reason = XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED;
                else if (root.requires_pinned) reason = XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED;
            }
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
            if (status != XR_XIR_OK) *diagnostic = (XrXirDiagnostic){status, f, UINT32_MAX, i, reason};
        }
    }
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f)
        status = declaration_function_suspend_verify(module, remaining, facts, f, diagnostic);
    if (status == XR_XIR_BAD_TYPE && (diagnostic->reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND ||
        diagnostic->reason == XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND))
        status = declaration_cleanup_diagnostic(input, remaining, facts, diagnostic);
    if (status == XR_XIR_BAD_TYPE && diagnostic->reason == XR_XIR_DIAGNOSTIC_NO_SUSPEND) {
        XrXirEffectFacts failed = xir_effects_declaration_read(remaining, facts, diagnostic->function, NULL);
        if (failed.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL) {
            XrXirDiagnostic implementation = {XR_XIR_OK, UINT32_MAX, UINT32_MAX, UINT32_MAX,
                XR_XIR_DIAGNOSTIC_NONE};
            DeclarationDispatchTrace trace = {input, remaining, facts, &implementation, 0};
            XrXirStatus obligation = xir_effects_suspend_trace(facts, diagnostic->function,
                declaration_dispatch_trace, &trace, input.control);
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
