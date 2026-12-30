/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_check_pipeline.inc.c - Shared semantic effect construction
 *
 * KEY CONCEPT:
 *   Source refinement and specialization consume one numeric ROOT owner.
 *   No native frame or scheduling plan participates in semantic acceptance.
 */
#include "xxir_view_loan_internal.h"
#include "xxir_view_liveness_internal.h"
#include "xxir_view_types_internal.h"
#include "xxir_view_access_internal.h"

static XrXirStatus effect_checked_parameters(const XrXirCompileContext *memory,
    XirEffectInput input, XrXirEffects *effects) {
    const XrXirModule *module = input.module;
    XrXirStatus status = XR_XIR_OK;
    XrXirFunctionEffectContract *contracts = xir_compile_calloc(memory, effects->count,
        sizeof(*contracts), &status);
    if (!contracts) return status;
    effects->outcomes_work.contracts = contracts;
    bool variable = module->provenance != NULL;
    for (uint32_t f = 0; f < effects->count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        uint32_t count = function->parameter_count;
        contracts[f].parameter_count = count;
        XrXirEffectParameter *parameters = count ? xir_compile_calloc(memory, count,
            sizeof(*parameters), &status) : NULL;
        if (count && !parameters) return status;
        contracts[f].parameters = parameters;
        for (uint32_t p = 0; p < count; ++p)
            parameters[p].kind = variable && xr_xir_type_is_callable(module->types, function->parameters[p]) &&
                !xr_xir_type_is_c_callable(module->types, function->parameters[p]) &&
                !xr_xir_function_parameter_escaping(function, p) ?
                XR_XIR_EFFECT_PARAMETER_VARIABLE : XR_XIR_EFFECT_PARAMETER_FIXED;
    }
    return status;
}

static XrXirStatus effect_checked_bound_cause(const XrXirCompileContext *memory,
    const EffectCheckedRoots *roots, uint32_t node, uint32_t fact, EffectCheckCause *output);

static const EffectCheckFunction *effect_checked_root_row(const EffectCheckedRoots *roots, uint32_t function) {
    if (!roots || !roots->function || !roots->node || !roots->root_witnesses ||
        roots->root_witness_capacity < roots->nodes || function >= roots->templates ||
        function >= roots->functions) return NULL;
    /* Instantiation and relocation keep the result contents, root and result
     * immediately after the value and contents banks, in that order. */
    const EffectCheckFunction *row = &roots->function[function];
    uint64_t contents = (uint64_t)row->first + row->values;
    uint64_t tail = contents + row->values;
    if (!effect_equation_storage_valid(row) || row->values < row->parameters ||
        row->contents != contents || row->result_contents != tail ||
        row->root != tail + 1 || row->result != tail + 2 || row->result > row->last ||
        row->last >= roots->nodes || roots->node[row->root].function != function) return NULL;
    return row;
}

/* The closed node owns all three permissions. A missing cause must never
 * grant permission, and an open formula can still have a known root bit. */
static XrXirStatus effect_checked_function_root(const EffectCheckedRoots *roots,
    uint32_t function, XrXirRootEffects *output) {
    const EffectCheckFunction *row = effect_checked_root_row(roots, function);
    if (!row) return XR_XIR_BAD_STRUCTURE;
    if (output) *output = effect_root_facts(roots->node[row->root].closed);
    return XR_XIR_OK;
}

/* Public reads require publication even when the caller only needs control. */
static XrXirStatus effect_read_final(const XrXirEffects *effects, uint32_t function,
    XrXirFunctionEffects *control, XrXirRootEffects *root, XrXirEffectWitness *witness) {
    const EffectFinalOutcomes *records = effect_final_outcomes(effects);
    if (!records || function >= records->count || (!control && (root || witness))) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = effect_checked_function_root(effects->checked_roots, function, root);
    if (status != XR_XIR_OK) return status;
    const EffectControlRow *row = &effect_control_rows(records->control_summary)[function];
    if (control) *control = row->facts;
    if (witness) *witness = row->witness;
    return XR_XIR_OK;
}

XR_FUNC XrXirEffectFacts xr_xir_effects_read(const XrXirEffects *effects, uint32_t function) {
    XrXirEffectFacts read = {0};
    read.status = effect_read_final(effects, function, &read.control, &read.root, &read.suspend_witness);
    return read;
}

XR_FUNC XrXirStatus xir_checked_effect_row(const XrXirArtifact *artifact, uint32_t function,
    XrXirFunctionEffects *control, XrXirRootEffects *root) {
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = &artifact->module;
    if (module->stage != XR_XIR_CHECKED || xir_artifact_is_evaluation(artifact)) return XR_XIR_BAD_STAGE;
    if (function >= module->function_count) return XR_XIR_BAD_VALUE;
    if (!xir_effects_context_matches(&artifact->context, artifact->checked_effects, module->function_count))
        return XR_XIR_BAD_STRUCTURE;
    return effect_read_final(artifact->checked_effects, function, control, root, NULL);
}

XR_FUNC XrXirStatus xr_xir_checked_control(const XrXirArtifact *artifact, uint32_t function,
    XrXirFunctionEffects *output) {
    return output ? xir_checked_effect_row(artifact, function, output, NULL) : XR_XIR_BAD_STRUCTURE;
}

_Static_assert((1u << XR_XIR_ROOT_CHAIN_ROOT) == EFFECT_ROOT_REQUIRED &&
    (1u << XR_XIR_ROOT_CHAIN_UNRESOLVED) == EFFECT_ROOT_UNRESOLVED &&
    (1u << XR_XIR_ROOT_CHAIN_PINNED) == EFFECT_ROOT_PINNED &&
    XR_XIR_ROOT_CHAIN_PINNED + 1 == EFFECT_ROOT_FACTS, "Each closed fact has one cause chain");

static bool effect_projection_open(const XrXirCompileContext *memory, const XrXirEffects *effects) {
    return effects->outcomes_owner && effects->outcomes_work.contracts &&
        !effects->outcomes_work.control_summary && effects->checked_roots &&
        xir_effects_context_matches(memory, effects, effects->checked_roots->templates);
}

static XrXirStatus effect_checked_project(const XrXirCompileContext *memory, XrXirEffects *effects) {
    EffectFinalOutcomes *records = &effects->outcomes_work;
    EffectCheckedRoots *roots = effects->checked_roots;
    XrXirStatus status = XR_XIR_OK;
    if (!effect_projection_open(memory, effects)) return XR_XIR_BAD_STRUCTURE;
    records->count = 0;
    for (uint32_t f = 0; f < effects->count; ++f) {
        if (!effect_checked_root_row(roots, f)) return XR_XIR_BAD_STRUCTURE;
        XrXirRootFormula *formula = &records->contracts[f].formula;
        xr_compile_resources_free((void *)formula->terms);
        *formula = (XrXirRootFormula){0};
        status = effect_checked_root_formula(memory, roots, f, false, formula);
        if (status == XR_XIR_UNRESOLVED) {
            /* The owning summary retains the symbolic requirement. Its
             * presentation remains unqualified until program closure. */
            formula->constant_mask = XR_XIR_CALLABLE_ROOT_UNRESOLVED;
            status = XR_XIR_OK;
        }
        if (status != XR_XIR_OK) return status;
    }
    records->count = effects->count;
    return XR_XIR_OK;
}

/* Constants already carry their first cause. Only a symbolic requirement
 * needs its final binding or context after the last refinement. */
static XrXirStatus effect_checked_root_causes(const XrXirCompileContext *memory,
    EffectCheckedRoots *roots, const XrXirFunctionEffectContract *contracts) {
    for (uint32_t f = 0; f < roots->templates; ++f) {
        uint32_t node = roots->function[f].root;
        uint8_t mask = roots->node[node].closed;
        const XrXirRootFormula *formula = &contracts[f].formula;
        for (uint32_t bit = 0; bit < EFFECT_ROOT_FACTS; ++bit) {
            if (!(mask & (1u << bit))) continue;
            EffectCheckCause cause = {0};
            XrXirStatus status = effect_checked_first_cause(roots, node, NULL, 0, bit, &cause);
            if (status == XR_XIR_UNRESOLVED && !roots->node[node].deferred)
                status = effect_checked_bound_cause(memory, roots, node, bit, &cause);
            if (status == XR_XIR_UNRESOLVED) {
                uint32_t instruction = UINT32_MAX;
                for (uint32_t t = 0; t < formula->term_count; ++t)
                    if (formula->terms[t].kind == XR_XIR_ROOT_TERM_CONTEXT_CALL) {
                        instruction = formula->terms[t].index;
                        break;
                    }
                cause.witness = (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_CONTEXT_CALL,
                    instruction, UINT32_MAX, UINT32_MAX, 0};
                status = XR_XIR_OK;
            }
            if (status != XR_XIR_OK) return status;
            if (!(effect_check_bits(roots, node)[0] & (UINT64_C(1) << bit)))
                roots->root_witnesses[node][bit] = cause.witness;
        }
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_effects_value_restricted(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t function, uint32_t value, bool *output) {
    if (!output || !effects || !effects->checked_roots || function >= effects->count ||
        !xir_effects_context_matches(context, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckFunction *row = &effects->checked_roots->function[function];
    if (value >= row->values) return XR_XIR_BAD_STRUCTURE;
    *output = effects->checked_roots->node[row->first + value].restricted;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_effects_view_loan_facts(const XrXirCompileContext *context,
    const XrXirEffects *effects, XirViewLoanFacts *output) {
    if (!output || !effects || !effects->checked_roots ||
        !xir_effects_context_matches(context, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckedRoots *roots = effects->checked_roots;
    if (!roots->storage || roots->restrictions.view.function_count != effects->count)
        return XR_XIR_BAD_STRUCTURE;
    XirViewLoanFacts view = {.restrictions = roots->restrictions.view, .execution = roots};
    XrXirStatus status = xir_storage_flow_view(roots->storage, &view.storage);
    if (status != XR_XIR_OK) return status;
    if (view.storage.function_count != effects->count) return XR_XIR_BAD_STRUCTURE;
    *output = view;
    return XR_XIR_OK;
}

static XrXirStatus effect_checked_reference_read(const XrXirEffects *effects, uint32_t function,
    uint32_t instruction, uint32_t *output) {
    if (!output || function >= effects->count) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const EffectCheckFunction *row = effect_checked_root_row(roots, function);
    if (!row || instruction >= row->values - row->parameters) return XR_XIR_BAD_STRUCTURE;
    uint32_t node = row->first + row->parameters + instruction;
    if (roots->node[node].function != function) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = effect_checked_root_mask(roots, node, NULL, 0, output);
    if (status == XR_XIR_UNRESOLVED) {
        *output = XR_XIR_CALLABLE_ROOT_UNRESOLVED;
        return XR_XIR_OK;
    }
    return status;
}

/* The target supplies identity. Only the reference node knows the captured
 * environment, including substitutions and closed method dispatch. */
XR_FUNC XirEffectReference xir_effects_construction_reference(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t functions, uint32_t function, uint32_t instruction, int64_t immediate) {
    XirEffectReference read = {.status=XR_XIR_BAD_STRUCTURE, .target=UINT32_MAX};
    if (!xir_effects_context_matches(context, effects, functions) || !effects->outcomes_owner ||
        !effects->outcomes_work.contracts || effects->outcomes_work.count != functions ||
        (uint64_t)immediate >= functions ||
        !effect_checked_root_row(effects->checked_roots, (uint32_t)immediate)) return read;
    read.target = (uint32_t)immediate;
    read.status = effect_checked_reference_read(effects, function, instruction, &read.mask);
    return read;
}

static XrXirStatus effect_checked_reference_current(const XrXirCompileContext *context,
    const XrXirEffects *effects,const XrXirModule *module,
    uint32_t function,uint32_t instruction,uint32_t *output) {
    if (!module || !xir_effects_context_matches(context,effects,module->function_count) ||
        function>=module->function_count || instruction>=module->functions[function].instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    XrXirOp op=module->functions[function].instructions[instruction].op;
    if (op!=XR_XIR_FUNCTION_REF && op!=XR_XIR_CLASS_METHOD_REF) return XR_XIR_BAD_STRUCTURE;
    return effect_checked_reference_read(effects, function, instruction, output);
}

/* Declaration checks may borrow the constructor before publication. Check
 * the owner and the function once before using either of its two rows. */
static const EffectCheckNode *effect_declaration_body(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t function, const EffectControlRow **control) {
    if (!effects || !xir_effects_context_matches(context, effects, effects->count)) return NULL;
    const EffectFinalOutcomes *records = effect_control_read(effects);
    if (!records || function >= records->count) return NULL;
    const EffectCheckFunction *row = effect_checked_root_row(effects->checked_roots, function);
    if (!row) return NULL;
    if (control) *control = &effect_control_rows(records->control_summary)[function];
    return &effects->checked_roots->node[row->root];
}

XR_FUNC XrXirStatus xir_effects_declaration_read(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t function, XrXirFunctionEffects *control, XrXirEffectWitness *witness) {
    const EffectControlRow *row;
    if (!control || !effect_declaration_body(context, effects, function, &row)) return XR_XIR_BAD_STRUCTURE;
    *control = row->facts;
    if (witness) *witness = row->witness;
    return XR_XIR_OK;
}

/* A spawn binds arguments at the site. A generator pump and a parallel
 * lane run a selected body on an ordinary worker. */
static XrXirStatus effect_worker_admit(uint8_t closed, bool pinned, XrXirDiagnosticReason *reason) {
    XrXirDiagnosticReason failure = closed & EFFECT_ROOT_REQUIRED ? XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED :
        closed & EFFECT_ROOT_UNRESOLVED ? XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED :
        !pinned && (closed & EFFECT_ROOT_PINNED) ? XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED : XR_XIR_DIAGNOSTIC_NONE;
    if (reason) *reason = failure;
    return failure == XR_XIR_DIAGNOSTIC_NONE ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
XR_FUNC XrXirStatus xir_effects_spawn_verify(const XrXirCompileContext *context, const XrXirEffects *effects,
    uint32_t function, uint32_t instruction, bool pinned, XrXirDiagnosticReason *reason) {
    if (!reason || !effects || function >= effects->count ||
        !xir_effects_context_matches(context, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckFunction *row = effect_checked_root_row(effects->checked_roots, function);
    if (!row || instruction >= row->values - row->parameters) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckNode *node = &effects->checked_roots->node[row->first + row->parameters + instruction];
    if (!node->spawn || node->function != function) return XR_XIR_BAD_STRUCTURE;
    return effect_worker_admit(node->closed, pinned, reason);
}
XR_FUNC XrXirStatus xir_effects_generator_verify(const XrXirCompileContext *context, const XrXirEffects *effects,
    uint32_t function, XrXirDiagnosticReason *reason) {
    const EffectCheckNode *body = effect_declaration_body(context, effects, function, NULL);
    if (!reason || !body) return XR_XIR_BAD_STRUCTURE;
    return effect_worker_admit(body->closed, false, reason);
}

XR_FUNC XrXirStatus xir_effects_parallel_verify(const XrXirCompileContext *context, const XrXirEffects *effects,
    uint32_t function) {
    const EffectControlRow *control;
    const EffectCheckNode *body = effect_declaration_body(context, effects, function, &control);
    if (!body) return XR_XIR_BAD_STRUCTURE;
    if (control->facts.suspend != XR_XIR_EFFECT_NONE || body->task_creation) return XR_XIR_BAD_TYPE;
    return effect_worker_admit(body->closed, false, NULL);
}

XR_FUNC XrXirStatus xir_effects_scalar_witness(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t interface, uint32_t member, XrXirType receiver, uint32_t *output) {
    if (!output || !effects || !effect_final_outcomes(effects) || !effects->checked_roots ||
        !xir_effects_context_matches(context, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckedRoots *roots = effects->checked_roots;
    if (member || interface != roots->stringable_interface ||
        (receiver != XR_XIR_I64 && receiver != XR_XIR_STRING)) return XR_XIR_BAD_TYPE;
    uint32_t function = receiver == XR_XIR_I64 ? roots->stringable_integer : roots->stringable_string;
    if (function >= roots->templates) return XR_XIR_BAD_STRUCTURE;
    *output = function;
    return XR_XIR_OK;
}

typedef struct EffectCheckTraceWalk {
    const EffectCheckedRoots *roots;
    uint8_t *visited;
} EffectCheckTraceWalk;

static XrXirStatus effect_checked_trace_next(EffectCheckTraceWalk *walk,
    uint32_t node, uint32_t bit, uint32_t *next, XrXirRootEffectWitness *witness) {
    const EffectCheckedRoots *roots = walk->roots;
    EffectCheckFunction function = roots->function[roots->node[node].function];
    uint32_t wanted = 1u << bit;
    *next = UINT32_MAX;
    if (effect_check_bits(roots, node)[0] & wanted) {
        uint32_t reason = roots->node[node].reason[bit];
        if (reason >= roots->nodes) return XR_XIR_BAD_STRUCTURE;
        if (reason != node) *next = reason;
        if (reason == node || roots->node[reason].function != roots->node[node].function) {
            *witness = roots->root_witnesses[node][bit];
            return witness->cause ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
        }
        return XR_XIR_OK;
    }
    if (node < function.first + function.parameters) {
        uint32_t parameter = node - function.first;
        *witness = (XrXirRootEffectWitness){roots->node[node].cell_parameter ?
            XR_XIR_ROOT_CAUSE_CELL_PARAMETER : XR_XIR_ROOT_CAUSE_PARAMETER,
            UINT32_MAX, UINT32_MAX, parameter, 0};
        for (uint32_t b = roots->node[node].bindings; b != UINT32_MAX; b = roots->binding[b].next) {
            uint32_t source = roots->binding[b].source;
            if ((roots->node[source].closed & wanted) && !walk->visited[source]) { *next = source; break; }
        }
        return XR_XIR_OK;
    }
    for (uint32_t a = roots->node[node].aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        if (!roots->alias[a].root) continue;
        uint32_t source = roots->alias[a].source;
        if ((roots->node[source].closed & wanted) && !walk->visited[source]) { *next = source; return XR_XIR_OK; }
    }
    for (uint32_t c = roots->node[node].calls; c != UINT32_MAX; c = roots->call[c].next) {
        EffectCheckCall call = roots->call[c];
        if (call.fixed_effects) continue;
        EffectCheckFunction callee = roots->function[roots->node[call.target].function];
        const uint64_t *bits = effect_check_bits(roots, call.target);
        for (uint64_t p = 0; p < (uint64_t)callee.parameters * 3; ++p) {
            uint64_t term = p + EFFECT_ROOT_FACTS;
            if (!(bits[term / 64] & (UINT64_C(1) << (term % 64)))) continue;
            uint32_t parameter = (uint32_t)(p % callee.parameters);
            if (parameter >= call.count) continue;
            uint32_t source = roots->argument[call.first + parameter];
            if (p >= (uint64_t)callee.parameters * 2) source = effect_check_actual_contents(roots, source);
            if (!(roots->node[source].closed & wanted) || walk->visited[source]) continue;
            *next = source;
            *witness = (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_PARAMETER,
                call.instruction, callee.declaration, parameter, 0};
            return XR_XIR_OK;
        }
    }
    if (bit == 1 && roots->node[node].deferred) {
        uint32_t instruction = UINT32_MAX;
        for (uint32_t p = 0; p < function.pending_count; ++p) {
            const EffectCheckPending *pending = &roots->pending[function.pending_first + p];
            if (!pending->linked && pending->node == node) {
                instruction = pending->instruction;
                break;
            }
        }
        *witness = (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_CONTEXT_CALL,
            instruction, UINT32_MAX, UINT32_MAX, 0};
        return XR_XIR_OK;
    }
    return XR_XIR_BAD_STRUCTURE;
}

/* A hidden capture can obtain its closed bit from an actual outer binding
 * after its local symbolic Cell term was discharged. Read that same numeric
 * relation used by full traces without turning it into a constant effect. */
static XrXirStatus effect_checked_bound_cause(const XrXirCompileContext *memory,
    const EffectCheckedRoots *roots, uint32_t node, uint32_t fact, EffectCheckCause *output) {
    XrXirStatus status = XR_XIR_OK;
    EffectCheckTraceWalk walk = {.roots = roots};
    walk.visited = xir_compile_calloc(memory, roots->nodes, sizeof(*walk.visited), &status);
    if (!walk.visited) return status;
    uint32_t function = roots->function[roots->node[node].function].declaration;
    status = XR_XIR_BAD_STRUCTURE;
    while (node != UINT32_MAX && node < roots->nodes && !walk.visited[node]) {
        walk.visited[node] = 1;
        uint32_t next = UINT32_MAX;
        XrXirRootEffectWitness witness = {0};
        status = effect_checked_trace_next(&walk, node, fact, &next, &witness);
        if (status != XR_XIR_OK) break;
        if (witness.cause) {
            *output = (EffectCheckCause){.function = function, .witness = witness};
            break;
        }
        node = next;
        status = XR_XIR_BAD_STRUCTURE;
    }
    xr_compile_resources_free(walk.visited);
    return status;
}

/* Measure and fill the same immutable chain. Only the visit marks scale
 * with the equation graph, even when several permissions share a cause. */
static XrXirStatus effect_checked_trace_domain(EffectCheckTraceWalk *walk, uint32_t node, uint32_t bit,
    XrXirRootCauseStep *steps, uint32_t *count) {
    const EffectCheckedRoots *roots = walk->roots;
    memset(walk->visited, 0, roots->nodes);
    uint32_t used = 0;
    while (node != UINT32_MAX) {
        if (node >= roots->nodes || walk->visited[node]) return XR_XIR_BAD_STRUCTURE;
        walk->visited[node] = 1;
        XrXirRootEffectWitness witness = {0};
        uint32_t next = UINT32_MAX;
        XrXirStatus status = effect_checked_trace_next(walk, node, bit, &next, &witness);
        if (status != XR_XIR_OK) return status;
        if (witness.cause) {
            if (steps) {
                if (used >= *count) return XR_XIR_BAD_STRUCTURE;
                steps[used] = (XrXirRootCauseStep){roots->function[roots->node[node].function].declaration,
                    witness.instruction, witness.callee, witness.slot, *count - used - 1, witness.cause};
            }
            ++used;
        }
        node = next;
    }
    if (!used || (steps && used != *count)) return XR_XIR_BAD_STRUCTURE;
    *count = used;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_compile_root_cause_trace_copy(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t function, XrXirRootCauseTrace **output) {
    if (!output || *output || !effects || !effect_final_outcomes(effects) || function >= effects->count ||
        !xir_effects_context_matches(context, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const EffectCheckFunction *row = effect_checked_root_row(roots, function);
    if (!row) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = XR_XIR_OK;
    uint8_t mask = roots->node[row->root].closed;
    EffectCheckTraceWalk walk = {.roots = roots};
    if (mask) {
        walk.visited = xir_compile_alloc(context, roots->nodes, &status);
        if (!walk.visited) return status;
    }
    XrXirRootCauseTrace layout = {0};
    uint64_t total = 0;
    for (uint32_t bit = 0; status == XR_XIR_OK && bit < EFFECT_ROOT_FACTS; ++bit) {
        if (!(mask & (1u << bit))) continue;
        status = effect_checked_trace_domain(&walk, row->root, bit, NULL, &layout.counts[bit]);
        total += layout.counts[bit];
    }
    if (total > UINT32_MAX || total > (SIZE_MAX - sizeof(layout)) / sizeof(XrXirRootCauseStep))
        status = XR_XIR_OVERFLOW;
    XrXirRootCauseTrace *trace = NULL;
    if (status == XR_XIR_OK)
        trace = xir_compile_alloc(context, sizeof(layout) + (size_t)total * sizeof(XrXirRootCauseStep), &status);
    if (trace) {
        *trace = layout;
        XrXirRootCauseStep *steps = effect_root_trace_storage(trace);
        for (uint32_t bit = 0; status == XR_XIR_OK && bit < EFFECT_ROOT_FACTS; ++bit) {
            if (!trace->counts[bit]) continue;
            status = effect_checked_trace_domain(&walk, row->root, bit, steps, &trace->counts[bit]);
            steps += trace->counts[bit];
        }
        if (status == XR_XIR_OK) *output = trace;
        else xr_compile_resources_free(trace);
    }
    xr_compile_resources_free(walk.visited);
    return status;
}

static uint8_t effect_checked_suspend_mask(const EffectCheckedRoots *roots, uint32_t node) {
    const EffectCheckFunction *function = &roots->function[roots->node[node].function];
    EffectSuspendContract contract = effect_suspend_contract(roots, node);
    uint8_t mask = (uint8_t)(contract.bits[0] & 3u);
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t terms = effect_suspend_word(contract, w);
        while (terms) {
            EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
            mask |= roots->node[effect_suspend_formal(function, input)].suspend_bound;
        }
    }
    return mask;
}

#include "xxir_effect_instruction.inc.c"
#include "xxir_effect_shared_loan_suspend.inc.c"

static XrXirStatus effect_checked_control_project(const XrXirCompileContext *memory,
    const EffectCheckedRoots *roots, EffectControlSummary **output) {
    if (!output || *output || !roots || !roots->templates || roots->templates > roots->functions)
        return XR_XIR_BAD_STRUCTURE;
    size_t count = roots->templates;
    if (count > (SIZE_MAX - sizeof(EffectControlSummary)) / sizeof(EffectControlRow))
        return XR_XIR_OVERFLOW;
    XrXirStatus status = XR_XIR_OK;
    EffectControlSummary *summary = xir_compile_calloc(memory, 1,
        sizeof(*summary) + count * sizeof(EffectControlRow), &status);
    if (!summary) return status;
    summary->resources = memory->resources;
    summary->functions = roots->templates;
    EffectControlRow *rows = (EffectControlRow *)(summary + 1);
    for (uint32_t f = 0; status == XR_XIR_OK && f < summary->functions; ++f) {
        const EffectCheckFunction *function = effect_checked_root_row(roots, f);
        if (!function) { status = XR_XIR_BAD_STRUCTURE; break; }
        uint32_t node = function->root;
        uint8_t mask = effect_checked_suspend_mask(roots, node);
        rows[f].facts = (XrXirFunctionEffects){mask & 2 ? XR_XIR_EFFECT_MAY :
            mask & 1 ? XR_XIR_EFFECT_UNKNOWN : XR_XIR_EFFECT_NONE,
            mask && !(effect_check_suspend_bits(roots, node)[0] & 3u)};
        if (!mask) continue;
        uint32_t bit = mask & 2 ? 1 : 0;
        uint32_t source = node;
        const EffectCheckNode *reason = &roots->node[source];
        XrXirEffectWitness *witness = &rows[f].witness;
        witness->callee = UINT32_MAX;
        witness->instruction = UINT32_MAX;
        witness->distance = reason->suspend_distance[bit];
        if (!(effect_check_suspend_bits(roots, source)[0] & (UINT64_C(1) << bit))) {
            witness->cause = XR_XIR_EFFECT_CAUSE_INDIRECT;
            witness->distance = 0;
            continue;
        }
        uint32_t current = source;
        for (uint32_t step = 0; step < roots->nodes; ++step) {
            reason = &roots->node[current];
            uint32_t call = reason->suspend_call[bit];
            if (call != UINT32_MAX) {
                witness->cause = XR_XIR_EFFECT_CAUSE_CALL;
                witness->instruction = roots->call[call].instruction;
                witness->callee = roots->function[roots->node[roots->call[call].target].function].declaration;
                break;
            }
            uint32_t next = reason->suspend_reason[bit];
            if (next == current) {
                witness->cause = bit ? XR_XIR_EFFECT_CAUSE_SUSPEND : XR_XIR_EFFECT_CAUSE_INDIRECT;
                witness->instruction = reason->suspend_instruction[bit];
                break;
            }
            if (next >= roots->nodes) { status = XR_XIR_BAD_STRUCTURE; break; }
            current = next;
        }
        if (!witness->cause) status = XR_XIR_BAD_STRUCTURE;
    }
    if (status != XR_XIR_OK) { xr_compile_resources_free(summary); return status; }
    *output = summary;
    return XR_XIR_OK;
}

static XrXirStatus effect_checked_control_finish(const XrXirCompileContext *memory, XrXirEffects *effects) {
    EffectFinalOutcomes *records = &effects->outcomes_work;
    EffectCheckedRoots *roots = effects->checked_roots;
    if (!effect_projection_open(memory, effects) || records->count != effects->count)
        return XR_XIR_BAD_STRUCTURE;
    EffectControlSummary *summary = NULL;
    XrXirStatus status = effect_checked_control_project(memory, roots, &summary);
    if (status != XR_XIR_OK) return status;
    status = effect_checked_root_causes(memory, roots, records->contracts);
    if (status != XR_XIR_OK) { xr_compile_resources_free(summary); return status; }
    records->control_summary = summary;
    return XR_XIR_OK;
}

/* Symbolic application has already closed in the shared equations. Recover
 * intermediate helper names from those same edges when a cleanup capture
 * supplies the eventual constant cause. No facts are changed by presentation. */
typedef struct EffectSuspendParameterTrace {
    XirSuspendCauseVisitor visit;
    void *context;
    uint32_t creator;
    bool emitted;
} EffectSuspendParameterTrace;

static XrXirStatus effect_checked_suspend_parameter_trace(const EffectCheckedRoots *roots,
    uint32_t node, uint32_t term, EffectSuspendParameterTrace *walk, XrCompileRequestControl *control) {
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    XrXirCompileContext memory = {.resources = roots->resources};
    uint32_t progress = 0;
    uint32_t *scratch = xir_compile_calloc(&memory, roots->nodes, 3 * sizeof(*scratch), &status);
    if (!scratch) return status;
    uint32_t *queue = scratch, *visited = scratch + roots->nodes, *seen = visited + roots->nodes;
    for (uint32_t epoch = 1; epoch <= roots->nodes; ++epoch) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) break;
        EffectCheckFunction function = roots->function[roots->node[node].function];
        if (term >= (uint64_t)function.parameters * 2) { status = XR_XIR_BAD_STRUCTURE; break; }
        uint32_t parameter = term % function.parameters;
        uint32_t seed = term < function.parameters ? function.first + parameter : function.contents + parameter;
        if (seen[seed]) break;
        seen[seed] = 1;
        uint32_t count = 1, next_node = UINT32_MAX, next_term = UINT32_MAX;
        queue[0] = node;
        visited[node] = epoch;
        for (uint32_t cursor = 0; cursor < count && next_node == UINT32_MAX && status == XR_XIR_OK; ++cursor) {
            status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) break;
            uint32_t current = queue[cursor];
            for (uint32_t c = roots->node[current].calls; c != UINT32_MAX && status == XR_XIR_OK; c = roots->call[c].next) {
                status = xir_receive_step(control, &progress);
                if (status != XR_XIR_OK) break;
                EffectCheckCall call = roots->call[c];
                EffectCheckFunction callee = roots->function[roots->node[call.target].function];
                if (call.fixed_effects || call.protocol == EFFECT_CALL_WORKER_SPAWN ||
                    call.protocol == EFFECT_CALL_MAIN_SPAWN ||
                    (call.target == callee.result && !call.default_result)) continue;
                EffectSuspendContract contract = effect_suspend_contract(roots, call.target);
                for (uint32_t w = 0; w < effect_suspend_words(contract.parameters) && next_node == UINT32_MAX && status == XR_XIR_OK; ++w) {
                    status = xir_receive_step(control, &progress);
                    uint64_t terms = effect_suspend_word(contract, w);
                    while (terms && status == XR_XIR_OK) {
                        status = xir_receive_step(control, &progress);
                        if (status != XR_XIR_OK) break;
                        EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
                        if (input.parameter >= call.count) continue;
                        uint32_t source = effect_suspend_actual(roots, &call, input);
                        const uint64_t *argument = effect_check_suspend_bits(roots, source);
                        if (!(argument[(term + 2) / 64] & (UINT64_C(1) << ((term + 2) % 64)))) continue;
                        XirSuspendCauseStep step = {walk->emitted ? function.declaration : walk->creator, call.instruction,
                            callee.declaration, input.parameter, false, true, false};
                        status = walk->visit(walk->context, &step);
                        walk->emitted = true;
                        next_node = call.target;
                        next_term = input.term;
                        break;
                    }
                }
                if (next_node != UINT32_MAX) break;
            }
            for (uint32_t a = roots->node[current].aliases; next_node == UINT32_MAX &&
                a != UINT32_MAX && status == XR_XIR_OK; a = roots->alias[a].next) {
                status = xir_receive_step(control, &progress);
                if (status != XR_XIR_OK) break;
                EffectCheckAlias alias = roots->alias[a];
                if (!alias.suspension || visited[alias.source] == epoch ||
                    roots->node[alias.source].function != roots->node[current].function) continue;
                const uint64_t *bits = effect_check_suspend_bits(roots, alias.source);
                if (!(bits[(term + 2) / 64] & (UINT64_C(1) << ((term + 2) % 64)))) continue;
                visited[alias.source] = epoch;
                queue[count++] = alias.source;
            }
        }
        if (status != XR_XIR_OK || next_node == UINT32_MAX) break;
        node = next_node;
        term = next_term;
    }
    xr_compile_resources_free(scratch);
    return status;
}

XR_FUNC XrXirStatus xir_effects_suspend_trace(const XrXirEffects *effects,
    uint32_t function, uint32_t instruction, XirSuspendCauseVisitor visit, void *context, XrCompileRequestControl *control) {
    if (!effect_control_read(effects) || function >= effects->count || !visit)
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus scan = xir_receive_poll(control);
    if (scan != XR_XIR_OK) return scan;
    uint32_t progress = 0;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const EffectCheckFunction *row = effect_checked_root_row(roots, function);
    if (!row) return XR_XIR_BAD_STRUCTURE;
    uint32_t node = row->root;
    uint32_t first = UINT32_MAX;
    EffectCallCause cause = {node, UINT32_MAX};
    if (instruction != UINT32_MAX) {
        for (first = roots->node[node].calls; first != UINT32_MAX; first = roots->call[first].next) {
            scan = xir_receive_step(control, &progress);
            if (scan != XR_XIR_OK) return scan;
            if (roots->call[first].instruction == instruction &&
                (effect_call_facts(roots, &roots->call[first], &cause) & XIR_INSTRUCTION_SUSPENDS)) break;
        }
        if (first == UINT32_MAX) return XR_XIR_OK;
    }
    uint8_t mask = effect_checked_suspend_mask(roots, cause.node);
    if (!mask) return XR_XIR_OK;
    uint32_t bit = mask & 2 ? 1 : 0;
    EffectSuspendContract contract = effect_suspend_contract(roots, cause.node);
    if (first == UINT32_MAX && !(contract.bits[0] & (UINT64_C(1) << bit))) {
        const EffectCheckFunction *body = &roots->function[roots->node[node].function];
        for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
            scan = xir_receive_step(control, &progress);
            if (scan != XR_XIR_OK) return scan;
            uint64_t terms = effect_suspend_word(contract, w);
            while (terms) {
                scan = xir_receive_step(control, &progress);
                if (scan != XR_XIR_OK) return scan;
                EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
                if (!(roots->node[effect_suspend_formal(body, input)].suspend_bound & (1u << bit))) continue;
                XirSuspendCauseStep step = {function, UINT32_MAX, function, input.parameter, true, true, false};
                return visit(context, &step);
            }
        }
        return XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t count = 0; count < roots->nodes; ++count) {
        scan = xir_receive_step(control, &progress);
        if (scan != XR_XIR_OK) return scan;
        const EffectCheckNode *reason = &roots->node[node];
        uint32_t current = roots->function[reason->function].declaration;
        uint32_t call_index = reason->suspend_call[bit];
        uint32_t next = reason->suspend_reason[bit];
        uint32_t parameter = reason->suspend_parameter[bit];
        if (first != UINT32_MAX) {
            call_index = first;
            first = UINT32_MAX;
            parameter = cause.parameter;
            /* A callback that the caller received itself has no further cause. */
            next = contract.bits[0] & (UINT64_C(1) << bit) ? cause.node : node;
        }
        if (call_index != UINT32_MAX) {
            if (call_index >= roots->calls) return XR_XIR_BAD_STRUCTURE;
            const EffectCheckCall *call = &roots->call[call_index];
            uint32_t callee = roots->function[roots->node[call->target].function].declaration;
            XirSuspendCauseStep step = {current, call->instruction, callee,
                parameter, next == node, parameter != UINT32_MAX, false};
            EffectSuspendParameterTrace walk = {visit, context, current, false};
            XrXirStatus status = XR_XIR_OK;
            if (call->protocol == 4 && next != node && step.parameter_dependency && step.parameter < call->count) {
                uint32_t actual = roots->argument[call->first + step.parameter];
                EffectCheckFunction caller = roots->function[roots->node[actual].function];
                EffectCheckFunction target = roots->function[roots->node[call->target].function];
                uint32_t term = step.parameter;
                if (next == caller.contents + actual - caller.first) term += target.parameters;
                status = effect_checked_suspend_parameter_trace(roots, call->target, term, &walk, control);
                if (status != XR_XIR_OK) return status;
            }
            if (!walk.emitted) status = visit(context, &step);
            if (status != XR_XIR_OK || next == node) return status;
        } else if (next == node) {
            XirSuspendCauseStep step = {current, reason->suspend_instruction[bit], UINT32_MAX,
                UINT32_MAX, true, false, bit != 0};
            return visit(context, &step);
        }
        if (next >= roots->nodes) return XR_XIR_BAD_STRUCTURE;
        node = next;
    }
    return XR_XIR_BAD_STRUCTURE;
}

XR_FUNC XrXirStatus xir_effects_prepare_verified_input(const XrXirCompileContext *memory,
    XirEffectInput input, const XrXirRootRefiner *refiner, XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(memory) || !input.module || !output || *output)
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = effect_input_shape(memory, input);
    if (status != XR_XIR_OK) return status;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirEffects *effects = xir_compile_calloc(memory, 1, sizeof(*effects), &status);
    if (!effects) return status;
    atomic_init(&effects->references, 1);
    effects->resources = memory->resources;
    effects->count = input.module->function_count;
    effects->outcomes_owner = xir_compile_calloc(memory, 1, sizeof(*effects->outcomes_owner), &status);
    if (status == XR_XIR_OK) status = effect_checked_parameters(memory, input, effects);
    if (status == XR_XIR_OK && refiner && refiner->begin)
        status = refiner->begin(refiner->context, effects);
    if (status == XR_XIR_OK) status = effect_checked_roots_build(memory, input,
        effects->outcomes_work.contracts, refiner, &effects->checked_roots, false,&location);
    if (status == XR_XIR_OK && refiner && refiner->prepare) {
        XirRestrictionReceiver receiver = {effects->checked_roots, effect_check_restrictions_receive};
        status = refiner->prepare(refiner->context, effects->checked_roots, effects->checked_roots->storage, &receiver);
    }
    if (status != XR_XIR_OK) {
        location.status=status;
        if (diagnostic) *diagnostic=location;
        xr_xir_compile_effects_free(effects);
        return status;
    }
    *output = effects;
    return XR_XIR_OK;
}

XR_FUNC const XirExecutionOwner *xir_effects_prepared_execution(const XrXirEffects *effects) {
    return effects && effects->outcomes_owner && !effects->final_outcomes ? effects->checked_roots : NULL;
}

XR_FUNC XirStorageFlow *xir_effects_prepared_storage(const XrXirEffects *effects) {
    const EffectCheckedRoots *roots = xir_effects_prepared_execution(effects);
    return roots ? roots->storage : NULL;
}

#include "xxir_effect_refinement.inc.c"
#include "xxir_effect_cell_read.inc.c"

XR_FUNC XrXirStatus xir_effects_defer_lifetime(const XrXirCompileContext *memory,
    XrXirEffects *effects, const XrXirDiagnostic *diagnostic) {
    if (!diagnostic || diagnostic->status != XR_XIR_UNRESOLVED ||
        !xir_effects_prepared_execution(effects) ||
        !xir_effects_context_matches(memory, effects, effects->count)) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic *pending = &effects->checked_roots->restrictions.view.pending;
    if (pending->status == XR_XIR_OK) *pending = *diagnostic;
    return XR_XIR_OK;
}

/* Declaration diagnostics borrow the sole closed constructor before its final
 * ownership move. Public queries still require successful publication. */
XR_FUNC bool xir_effects_declaration_open_dispatch(const XrXirEffects *effects, uint32_t function,
    uint32_t *origin, uint32_t *instruction) {
    if (!effects || !effects->checked_roots || !origin || !instruction) return false;
    const EffectCheckedRoots *roots = effects->checked_roots;
    if (function >= roots->functions) return false;
    uint32_t index = roots->node[roots->function[function].root].package_dispatch;
    if (!index || index > roots->pending_count) return false;
    const EffectCheckPending *dispatch = &roots->pending[index - 1];
    *origin = dispatch->function;
    *instruction = dispatch->instruction;
    return true;
}

static XrXirStatus effect_checked_task_transfers(const XrXirCompileContext *memory,
    const XrXirModule *module, const EffectCheckedRoots *roots, XrCompileRequestControl *control,
    XrXirDiagnostic *diagnostic) {
    uint32_t progress=0;
    for (uint32_t c=0;c<roots->calls;++c) {
        XrXirStatus status=xir_receive_step(control,&progress);
        if (status!=XR_XIR_OK) return status;
        EffectCheckCall call=roots->call[c];
        uint32_t caller=roots->node[call.output].function;
        bool transfer = call.protocol == EFFECT_CALL_WORKER_SPAWN;
        if ((!transfer && call.protocol != EFFECT_CALL_MAIN_SPAWN) || caller >= roots->templates) continue;
        uint32_t callee=roots->function[roots->node[call.target].function].declaration;
        status=xir_compile_task_transfer_verified(memory,module,callee,transfer);
        if (status!=XR_XIR_OK) {
            if (diagnostic) *diagnostic=(XrXirDiagnostic){status,caller,
                roots->node[call.output].block,call.instruction,
                status==XR_XIR_BAD_TYPE ? XR_XIR_DIAGNOSTIC_TASK_SENDABLE : XR_XIR_DIAGNOSTIC_NONE,0};
            return status;
        }
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_effects_finish_prepared_input(const XrXirCompileContext *memory,
    XirEffectInput input, const XrXirRootRefiner *refiner, XrXirEffects **pending, XrXirEffects **output,
    XrXirDiagnostic *diagnostic) {
    if (!pending || !*pending) return XR_XIR_BAD_STRUCTURE;
    bool aliased = pending == output;
    XrXirEffects *effects = *pending;
    *pending = NULL;
    XrXirStatus status = !output || aliased || *output ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
    if (status == XR_XIR_OK && (!input.module || !xir_effects_context_matches(memory, effects, input.module->function_count) ||
        !effects->outcomes_owner || effects->input_facts || !effects->checked_roots || effects->final_outcomes))
        status = XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK && effects->checked_roots->storage) {
        XirStorageFlowView storage = {0};
        status = xir_storage_flow_seal(effects->checked_roots->storage, &storage);
        if (status == XR_XIR_OK) status = xir_execution_refresh_storage(effects->checked_roots);
        uint32_t calls = effects->checked_roots->calls;
        EffectCheckBuild links = {.memory = memory, .roots = effects->checked_roots, .control = input.control};
        for (uint32_t p = 0; status == XR_XIR_OK && p < effects->checked_roots->pending_count; ++p)
            if (effects->checked_roots->pending[p].kind == EFFECT_CHECK_HIGHER_ORDER &&
                !effect_check_link_higher_order(&links, &effects->checked_roots->pending[p])) status = links.status;
        xr_compile_resources_free(links.application_index);
        if (status == XR_XIR_OK && calls != effects->checked_roots->calls) status = XR_XIR_UNRESOLVED;
    }
    if (status == XR_XIR_OK) status = effect_input_facts_new(memory, input, &effects->input_facts);
    if (status == XR_XIR_OK) {
        status = xir_compile_view_affine_loans_verified(memory,input.module,effects,input.control,diagnostic);
        if (status == XR_XIR_UNRESOLVED) {
            XrXirDiagnostic location=diagnostic ? *diagnostic :
                (XrXirDiagnostic){XR_XIR_UNRESOLVED,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
            location.status=XR_XIR_UNRESOLVED;
            status=xir_effects_defer_lifetime(memory,effects,&location);
        }
    }
    if (status == XR_XIR_OK && !effects->checked_roots->liveness_checked) {
        XirViewLiveRequest request={.diagnostic=diagnostic,.control=input.control};
        status=xir_compile_view_liveness_loans_verified(memory,input.module,effects,&request);
        if (status==XR_XIR_OK) effects->checked_roots->liveness_checked=true;
        if (status==XR_XIR_UNRESOLVED) {
            XrXirDiagnostic location=diagnostic ? *diagnostic :
                (XrXirDiagnostic){XR_XIR_UNRESOLVED,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
            location.status=XR_XIR_UNRESOLVED;
            status=xir_effects_defer_lifetime(memory,effects,&location);
        }
    }
    EffectCheckBuild build = {.memory = memory, .module = input.module,
        .roots = effects->checked_roots, .control = input.control};
    if (status == XR_XIR_OK) status = effect_cell_reads_project(&build);
    if (status == XR_XIR_OK) status = effect_check_effect_projection(&build);
    xr_compile_resources_free(build.application_index);
    if (status == XR_XIR_OK) status = effect_check_cell_roles(&build);
    if (status == XR_XIR_OK) status = effect_check_close(&build);
    if (status == XR_XIR_OK) {
        status = effect_shared_loans_suspend(&build, input, diagnostic);
        /* A shared loan can also conflict with module access at the same call.
         * Explain the specific binding while its closed effect facts are alive. */
        if (status == XR_XIR_BAD_TYPE && diagnostic && diagnostic->reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND &&
            refiner && refiner->explain && effects->checked_roots->module_access) {
            XirModuleBorrowConflict conflict = {0};
            XrXirStatus query = xir_effects_module_borrow_site(memory, effects, input.module,
                diagnostic->function, diagnostic->instruction, &conflict);
            if (query != XR_XIR_OK) status = query;
            else if (conflict.slot != UINT32_MAX) {
                XrXirDiagnostic detail = *diagnostic;
                detail.reason = conflict.unknown ? XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN :
                    XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS;
                refiner->explain(refiner->context, input.module, effects, &detail);
            }
        }
    }
    if (status==XR_XIR_OK) effects->checked_roots->callback_loans_closed=
        effects->checked_roots->callback_loans_observed && effects->checked_roots->module_access;
    if (status==XR_XIR_OK && (!refiner || !refiner->admit) &&
        effects->checked_roots->restrictions.view.pending.status!=XR_XIR_OK)
        status=xir_compile_view_cell_access_verified_input(memory,input,effects,diagnostic);
    if (status == XR_XIR_OK && refiner && refiner->admit) {
        XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        status=refiner->admit(refiner->context,input.module,effects,&location);
        if (status!=XR_XIR_OK && diagnostic) *diagnostic=location;
    }
    if (status == XR_XIR_OK)
        status=effect_checked_task_transfers(memory,input.module,effects->checked_roots,input.control,diagnostic);
    if (status == XR_XIR_OK) status = effect_checked_project(memory, effects);
    if (status == XR_XIR_OK && refiner && refiner->update) {
        bool changed = false;
        status = refiner->update(refiner->context, effects, &changed);
        if (status == XR_XIR_OK && XR_XIR_PARANOID && changed) {
            changed = false;
            status = refiner->update(refiner->context, effects, &changed);
            XR_CHECK(status != XR_XIR_OK || !changed, "Refinement of the closed SSA summary is idempotent");
        }
    }
    if (status == XR_XIR_OK) status = effect_checked_control_finish(memory, effects);
    if (status == XR_XIR_OK) {
        status = xir_compile_local_errors_verify(memory, input.module, diagnostic);
        if (status==XR_XIR_OK) effects->local_errors_checked=true;
    }
    if (status == XR_XIR_OK && effects->checked_roots->restrictions.view.pending.status != XR_XIR_OK) {
        XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        status=xir_compile_check_effect_declarations(memory,input,effects,&location);
        if (status==XR_XIR_BAD_TYPE && refiner && refiner->explain)
            refiner->explain(refiner->context,input.module,effects,&location);
        if (status==XR_XIR_OK) {status=XR_XIR_UNRESOLVED; location=effects->checked_roots->restrictions.view.pending;}
        if (diagnostic) *diagnostic=location;
    }
    if (status == XR_XIR_OK) status = effect_outcomes_publish(memory, input.module, effects);
    if (status != XR_XIR_OK) {
        xr_xir_compile_effects_free(effects);
        return status;
    }
    effects->checked_roots->borrowed_types = NULL;
    *output = effects;
    return XR_XIR_OK;
}

static XrXirStatus effect_checked_construct(const XrXirCompileContext *memory,
    XirEffectInput input, const XrXirRootRefiner *refiner, XrXirEffects **output, XrXirDiagnostic *diagnostic) {
    if (!output || *output) return XR_XIR_BAD_STRUCTURE;
    XrXirEffects *pending = NULL;
    XrXirStatus status = xir_effects_prepare_verified_input(memory, input, refiner, &pending,diagnostic);
    if (status == XR_XIR_OK)
        status = xir_effects_finish_prepared_input(memory, input, refiner, &pending, output, diagnostic);
    xr_xir_compile_effects_free(pending);
    return status;
}
