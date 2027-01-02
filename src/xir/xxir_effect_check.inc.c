/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_check.inc.c - Parameterized module effects from direct SSA input
 *
 * KEY CONCEPT:
 *   Instructions contribute equations once. Function and value equations own
 *   numeric dependencies, never instructions or a replayable body snapshot.
 *   Recursive components close before callers consume their summaries.
 */
#include "../base/xhash.h"
#include "xxir_instruction_flow.h"
#include "xxir_stringable_internal.h"
#include "xxir_implementation_verify.h"
#include "xxir_type_selection.h"
#include "xxir_view_types_internal.h"
#include "../types/xty_container.h"

#ifndef XXIR_EFFECT_CHECK_IMPLEMENTATION
#define XXIR_EFFECT_CHECK_IMPLEMENTATION

#include "xxir_effect_module_export_internal.h"
#include "xxir_effect_callback_paths_internal.h"

typedef struct EffectCheckFunction {
    uint32_t first, values, contents, parameters, stride, root, result, result_contents, last, module, generic_parameters;
    uint32_t declaration, type_first, type_count, pending_first, pending_count;
    uint32_t native_callable, capture_count;
    /* One row of STRIDE words for each node: whether it can wait whatever its
     * caller passes, then one bit for each parameter and one for what each
     * parameter holds. */
    uint64_t *bits;
    /* A row of the same shape. A bit names a parameter that must never wait. */
    uint64_t *requires;
    bool default_callback;
} EffectCheckFunction;

/* What the type of a function value says of a call. The type of a callback
 * parameter and of a local without a written type leaves it to the functions
 * behind the value; every other type decides alone. */
typedef enum EffectWait { EFFECT_WAIT_OPEN, EFFECT_WAIT_NEVER, EFFECT_WAIT_DECLARED } EffectWait;

typedef struct EffectCheckNode {
    uint32_t function, dependencies, consumers, aliases, calls, last_call, bindings, captured_writes, elements;
    /* PARAMETER_SEED is the bit of the parameter this node stands for. */
    uint32_t component, suspend_parameter_seed, suspend_seed_instruction;
    XrXirType type, payload; /* PAYLOAD is what a CELL node holds. A binding has no value type of its own. */
    uint32_t block, mode;
    bool cell, binding, escaping, weaken, erased, callable_opaque, callable_input, storable_value, module_cell;
    uint32_t suspend_reason, suspend_call, suspend_parameter, suspend_instruction, suspend_distance, suspend_order;
    uint8_t cell_use, wait;
    bool suspend_seed;
    uint8_t suspend_cause; /* XirWaitCause of the seed */
    bool open_dispatch; /* A method with a known receiver and an open set of targets. */
    bool nothing; /* A function value that is null. */
    bool task_creation, restricted, conversion, queued, cell_parameter, tuple, contents_value;
    /* The seed is what the body itself does. The rest belongs to the current
     * set of reachable calls. */
    uint8_t access_seed, access_denied;
    bool unwinding; /* The instruction runs only after a wait was cancelled. */
    /* ACCESS, ORIGIN and WRITE module terms; see xxir_effect_module_access.inc.c. */
    uint32_t module_seeds, module_sets[3];
} EffectCheckNode;

typedef enum EffectCheckPendingKind {
    EFFECT_CHECK_REQUIREMENT, EFFECT_CHECK_CLASS_DISPATCH, EFFECT_CHECK_HIGHER_ORDER, EFFECT_CHECK_TUPLE_FIELD
} EffectCheckPendingKind;

typedef struct EffectCheckPending {
    uint32_t function, instruction, node, member, result;
    /* An indirect call has a receiver edge in place of a static selector. */
    union { uint32_t selector, receiver_alias; };
    uint32_t receiver, argument_first, argument_count, type_first, type_count;
    XrXirType receiver_type, result_type;
    EffectCheckPendingKind kind;
    /* RECEIVER_ONLY says that no argument is a function, so whatever the call
     * of an unknown target runs came with the receiver. */
    bool linked, receiver_only, opaque_effects;
    bool absent; /* Linked, and no function reaches the call. */
    uint32_t remainder;
} EffectCheckPending;

/* Whether the edges of the call name everything that it can run. */
static bool effect_check_pending_bound(const EffectCheckPending *pending) {
    return pending->receiver_only || (pending->linked && !pending->opaque_effects);
}

typedef struct EffectCheckDispatch {
    XrXirType receiver;
    uint32_t slot, first, count;
} EffectCheckDispatch;

typedef struct EffectCheckDependency {
    uint32_t source, target, next_source, next_target;
} EffectCheckDependency;

typedef struct EffectCheckAlias {
    uint32_t source, next, instruction;
    bool suspension, callable_origin;
    uint8_t module_transfer;
} EffectCheckAlias;

/* FIELD names a class field by its declaring class and ordinal, see
 * xir_class_field_identity, and is only ever an origin: what a call may do to a
 * field follows from the types that the call can get to. CONSTANT names a
 * module binding that keeps its value, and OBJECT a type that a closure holds a
 * value of. Both only matter for what their type leads to. ENDED is the type of
 * a value that the function may end, and REPLACED the ref formal whose old
 * contents it ends, see xxir_effect_release.inc.c.
 * VARIABLE names a variable that the function shares with its closures by the
 * value that declares it. CAPTURE is the same variable inside of a closure, by
 * the ordinal of the capture. Neither means anything in another function. */
typedef enum EffectModuleTermKind {
    EFFECT_MODULE_SLOT, EFFECT_MODULE_CALLBACK, EFFECT_MODULE_CAPTURE, EFFECT_MODULE_UNKNOWN,
    EFFECT_MODULE_FIELD, EFFECT_MODULE_PARAMETER, EFFECT_MODULE_VARIABLE, EFFECT_MODULE_CONSTANT, EFFECT_MODULE_OBJECT,
    EFFECT_MODULE_ENDED, EFFECT_MODULE_REPLACED
} EffectModuleTermKind;

typedef struct EffectModuleSeed {
    uint32_t identity, next, instruction;
    uint8_t kind, property;
} EffectModuleSeed;

typedef struct EffectModuleMember {
    uint32_t node, identity, next, function, instruction;
    uint8_t kind, property;
} EffectModuleMember;

/* A generator that has something to do when it ends at a yield. RUNS marks the
 * instructions that do it, once somebody asks. ROUND is the last question that
 * met the generator. */
typedef struct EffectCloser {
    uint32_t function, round;
    uint8_t *runs;
} EffectCloser;

typedef struct EffectCheckBinding {
    uint32_t source, next;
} EffectCheckBinding;

/* What a closure holds in a variable that it captured, for the variable of the
 * function that built the closure with CALL. */
typedef struct EffectCheckCapturedWrite { uint32_t source, call, next; } EffectCheckCapturedWrite;

typedef struct EffectCheckElement {
    uint32_t source, field, next;
} EffectCheckElement;

enum { EFFECT_CALL_WORKER_SPAWN = 8, EFFECT_CALL_MAIN_SPAWN = 9 };

typedef struct EffectCheckCall {
    uint32_t target, first, count, next, instruction, output;
    uint32_t environment;
    uint32_t type_first, type_count;
    uint8_t protocol;
    bool has_environment, default_result, fixed_effects;
    bool application; /* Links one target of a call through a function value. */
    bool declared; /* What the call names says whether it waits, not this target. */
} EffectCheckCall;

typedef struct EffectCheckOriginEdge {
    uint32_t function, value, application, next;
    bool parameter_contents, result, bottom, storable, called;
} EffectCheckOriginEdge;

typedef struct EffectCheckOrigins {
    uint32_t *offsets, *heads;
    EffectCheckOriginEdge *edges;
    uint32_t nodes, count;
} EffectCheckOrigins;

typedef struct EffectCheckRestrictions {
    XirRestrictionView view;
    uint32_t *intrinsic, *owners;
    XrXirValueFlow *flows;
} EffectCheckRestrictions;

typedef struct EffectCheckedRoots {
    XrCompileResources *resources;
    uint32_t functions, nodes, dependencies, aliases, calls, arguments;
    uint32_t scheduled_outputs, scheduled_calls;
    uint32_t dependency_capacity, alias_capacity, call_capacity, argument_capacity;
    uint32_t modules, pending_count, pending_capacity;
    uint32_t type_arguments, type_argument_capacity;
    uint32_t dispatches, dispatch_capacity, dispatch_targets, dispatch_target_capacity;
    uint32_t *dispatch_index;
    uint32_t dispatch_index_capacity;
    uint32_t templates, function_capacity, node_capacity;
    uint32_t bindings, binding_capacity, captured_writes, captured_write_capacity;
    uint32_t elements, element_capacity;
    uint32_t stringable_interface, stringable_integer, stringable_string;
    EffectCheckFunction *function;
    EffectCheckNode *node;
    EffectCheckDependency *dependency;
    EffectCheckAlias *alias;
    EffectCheckBinding *binding;
    EffectCheckCapturedWrite *captured_write;
    EffectCheckElement *element;
    EffectCheckCall *call;
    uint32_t *argument;
    uint32_t *module_offsets, *module_functions, *module_order;
    EffectCheckPending *pending;
    EffectCheckDispatch *dispatch;
    XirClassMethodTarget *dispatch_target;
    XrXirType *type_argument;
    EffectTerms *terms;
    const XrXirTypes *borrowed_types;
    XirStorageFlow *storage;
    EffectCheckOrigins storage_origins;
    EffectCheckRestrictions restrictions;
    EffectModuleSeed *module_seed;
    EffectModuleMember *module_member;
    uint32_t *module_index;
    uint32_t module_seeds, module_seed_capacity, module_members, module_member_capacity, module_index_capacity;
    uint8_t *view_flags; /* What the types say about the views in them, for VIEW_TYPES of them. */
    uint32_t view_types;
    XirTypeReach **reach; /* The relations of types that the questions about finished effects share. */
    XirTypeReach **ended_reach; /* The same for the types that instances have too. */
    EffectCloser *closer;
    uint32_t closers, closer_round;
    bool functions_hold, parameters_hold; /* Some function value or type argument of the program holds an Iterator. */
    XirCallbackPath *callback_path;
    uint32_t callback_paths, callback_path_capacity;
    XirCallbackPathFailure callback_path_failure;
    bool module_access;
    bool liveness_checked;
    XirSyncFailure sync_failure;
    XirSuspendCauseStep *memory_steps; /* Why the function of SYNC_FAILURE takes memory. */
    uint32_t memory_step_count;
} EffectCheckedRoots;

typedef struct EffectCheckBuild {
    const XrXirCompileContext *memory;
    const XrXirModule *module;
    const XrXirConstruction *construction;
    XrCompileRequestControl *control;
    EffectCheckedRoots *roots;
    const XrXirRootRefiner *refiner;
    const XrXirModule *diagnostic_module;
    XrXirDiagnostic *diagnostic;
    uint32_t *dispatch_index;
    uint32_t dispatch_index_capacity;
    uint32_t *application_index; /* Call rows plus one; see effect_check_application. */
    uint32_t application_index_capacity, applications;
    XirClassMethodIndex class_methods;
    uint32_t *instance_index;
    uint32_t instance_index_capacity;
    uint32_t progress;
    XrXirStatus status;
    /* The body being collected has a variable of its own that holds an Iterator. */
    bool iterator_bindings;
} EffectCheckBuild;

/* A successful scan position is never a failure witness. Record only the
 * actual operation that returned a non-success status. Linking reads headers,
 * so its diagnostic borrows the still-live input solely for block geometry. */
static XrXirStatus effect_check_failure_site(EffectCheckBuild *build,uint32_t function,
    uint32_t instruction,XrXirStatus status) {
    if (status==XR_XIR_OK) return status;
    if (build->diagnostic) {
        uint32_t block=UINT32_MAX;
        const XrXirModule *module=build->diagnostic_module;
        if (module && function<module->function_count) {
            const XrXirFunction *body=module->functions+function;
            for (uint32_t b=0;b<body->block_count;++b)
                if (instruction>=body->blocks[b].first &&
                    instruction-body->blocks[b].first<body->blocks[b].count) {block=b;break;}
        }
        *build->diagnostic=(XrXirDiagnostic){status,function,block,instruction,XR_XIR_DIAGNOSTIC_NONE,0};
    }
    return status;
}

#include "xxir_effect_restrictions.inc.c"

static void effect_closers_forget(EffectCheckedRoots *roots) {
    for (uint32_t c = 0; c < roots->closers; ++c) {
        xr_compile_resources_free(roots->closer[c].runs);
        roots->closer[c].runs = NULL;
    }
}

static void effect_checked_roots_free(EffectCheckedRoots *roots) {
    if (!roots) return;
    effect_check_restrictions_clear(&roots->restrictions);
    xir_storage_flow_free(roots->storage);
    xr_compile_resources_free(roots->storage_origins.offsets);
    xr_compile_resources_free(roots->storage_origins.heads);
    xr_compile_resources_free(roots->storage_origins.edges);
    if (roots->function) for (uint32_t f = 0; f < roots->functions; ++f) {
        xr_compile_resources_free(roots->function[f].bits);
        xr_compile_resources_free(roots->function[f].requires);
    }
    xr_compile_resources_free(roots->function);
    xr_compile_resources_free(roots->node);
    xr_compile_resources_free(roots->dependency);
    xr_compile_resources_free(roots->alias);
    xr_compile_resources_free(roots->binding);
    xr_compile_resources_free(roots->captured_write);
    xr_compile_resources_free(roots->element);
    xr_compile_resources_free(roots->call);
    xr_compile_resources_free(roots->argument);
    xr_compile_resources_free(roots->module_offsets);
    xr_compile_resources_free(roots->module_functions);
    xr_compile_resources_free(roots->module_order);
    xr_compile_resources_free(roots->pending);
    xr_compile_resources_free(roots->dispatch);
    xr_compile_resources_free(roots->dispatch_target);
    xr_compile_resources_free(roots->dispatch_index);
    xr_compile_resources_free(roots->type_argument);
    xr_compile_resources_free(roots->module_seed);
    xr_compile_resources_free(roots->module_member);
    xr_compile_resources_free(roots->module_index);
    xr_compile_resources_free(roots->view_flags);
    if (roots->reach) xir_type_reach_free(*roots->reach);
    xr_compile_resources_free(roots->reach);
    if (roots->ended_reach) xir_type_reach_free(*roots->ended_reach);
    xr_compile_resources_free(roots->ended_reach);
    effect_closers_forget(roots);
    xr_compile_resources_free(roots->closer);
    xr_compile_resources_free(roots->callback_path);
    xr_compile_resources_free(roots->memory_steps);
    if (roots->terms) effect_terms_free(roots->terms);
    xr_compile_resources_free(roots->terms);
    xr_compile_resources_free(roots);
}

static bool effect_check_poll(EffectCheckBuild *build) {
    if (build->status == XR_XIR_OK)
        build->status = xir_receive_step(build->control, &build->progress);
    return build->status == XR_XIR_OK;
}

/* One constant followed by one bit per formal and one per formal's contents. */
#define EFFECT_SUSPENDS UINT64_C(1)
static uint32_t effect_suspend_words(uint32_t parameters) {
    return parameters / 32 + 1;
}

static uint32_t effect_suspend_bit(uint32_t term) {
    return term + 1;
}

static bool effect_suspend_has(const uint64_t *row, uint32_t bit) {
    return (row[bit / 64] & (UINT64_C(1) << (bit % 64))) != 0;
}

static bool effect_equation_storage_valid(const EffectCheckFunction *function) {
    return function->bits && function->stride == effect_suspend_words(function->parameters);
}

static uint64_t *effect_equation_row(const EffectCheckFunction *function, uint32_t node) {
    return function->bits + (size_t)(node - function->first) * function->stride;
}

static uint64_t *effect_check_suspend_bits(const EffectCheckedRoots *roots, uint32_t node) {
    return effect_equation_row(&roots->function[roots->node[node].function], node);
}

/* The cleanups of a cancelled wait run in a function that has suspended
 * already. What they do themselves therefore cannot make it suspend, and the
 * values that such a cleanup reads need not be possible at all. */
static bool effect_check_after_suspension(const EffectCheckedRoots *roots, uint32_t node, uint32_t instruction) {
    const EffectCheckFunction *function = &roots->function[roots->node[node].function];
    return node == function->root && instruction != UINT32_MAX &&
        roots->node[function->first + function->parameters + instruction].unwinding;
}

static void effect_check_suspend_cause(EffectCheckNode *node, uint32_t id, uint32_t instruction) {
    node->suspend_reason = id;
    node->suspend_order = node->suspend_instruction = instruction;
    node->suspend_call = node->suspend_parameter = UINT32_MAX;
    node->suspend_distance = 0;
}

/* NODE waits by itself, at INSTRUCTION or, for a parameter, without one. */
static void effect_check_suspend_seed(EffectCheckedRoots *roots, uint32_t node, uint32_t instruction, XirWaitCause cause) {
    if (effect_check_after_suspension(roots, node, instruction)) return;
    EffectCheckNode *row = &roots->node[node];
    effect_check_suspend_bits(roots, node)[0] |= EFFECT_SUSPENDS;
    if (row->suspend_seed && row->suspend_seed_instruction <= instruction) return;
    row->suspend_seed = true;
    row->suspend_seed_instruction = instruction;
    row->suspend_cause = (uint8_t)cause;
    effect_check_suspend_cause(row, node, instruction);
}

static bool effect_iterator_type(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_ITERATOR;
}

static EffectWait effect_type_wait(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *signature = xr_xir_held_signature(types, type);
    return !signature || !(signature->flags & XR_XIR_CALLABLE_WAIT) ? EFFECT_WAIT_OPEN :
        signature->flags & XR_XIR_CALLABLE_SUSPENDS ? EFFECT_WAIT_DECLARED : EFFECT_WAIT_NEVER;
}

/* Gives NODE the type of the function that it stands for. */
static void effect_check_wait_type(EffectCheckedRoots *roots, const XrXirTypes *types, uint32_t node,
    XrXirType type, uint32_t instruction) {
    EffectWait wait = effect_type_wait(types, type);
    roots->node[node].wait = (uint8_t)wait;
    if (wait == EFFECT_WAIT_DECLARED) effect_check_suspend_seed(roots, node, instruction, XIR_WAIT_FUNCTION);
}

/* A reference to a whole binding is the binding itself. */
static uint32_t effect_check_value(EffectCheckBuild *build, uint32_t function, uint32_t value) {
    if (function < build->module->function_count)
        value = xr_xir_borrowed_binding(&build->module->functions[function], value);
    if (function >= build->roots->functions || value >= build->roots->function[function].values) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return UINT32_MAX;
    }
    return build->roots->function[function].first + value;
}

/* The node of what the receiver of a read or a write holds. */
static uint32_t effect_check_contents(EffectCheckBuild *build, uint32_t function, uint32_t value) {
    uint32_t holder = effect_check_value(build, function, value);
    if (holder == UINT32_MAX) return holder;
    const EffectCheckFunction *row = &build->roots->function[function];
    return row->contents + holder - row->first;
}

static bool effect_check_dependency(EffectCheckBuild *build, uint32_t source, uint32_t target) {
    EffectCheckedRoots *roots = build->roots;
    if (source >= roots->nodes || target >= roots->nodes) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if (roots->dependencies == roots->dependency_capacity) {
        EffectCheckDependency *values = xir_compile_array_grow(build->memory, roots->dependency,
            roots->dependencies, sizeof(*values), &roots->dependency_capacity, &build->status);
        if (!values) return false;
        roots->dependency = values;
    }
    uint32_t index = roots->dependencies++;
    roots->dependency[index] = (EffectCheckDependency){source, target,
        roots->node[source].consumers, roots->node[target].dependencies};
    roots->node[source].consumers = roots->node[target].dependencies = index;
    return true;
}

static bool effect_check_alias(EffectCheckBuild *build, uint32_t target, uint32_t source) {
    EffectCheckedRoots *roots = build->roots;
    if (source >= roots->nodes || target >= roots->nodes ||
        roots->node[source].function != roots->node[target].function) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if (roots->aliases == roots->alias_capacity) {
        EffectCheckAlias *values = xir_compile_array_grow(build->memory, roots->alias,
            roots->aliases, sizeof(*values), &roots->alias_capacity, &build->status);
        if (!values) return false;
        roots->alias = values;
    }
    uint32_t index = roots->aliases++;
    bool root = target == roots->function[roots->node[target].function].root;
    roots->alias[index] = (EffectCheckAlias){
        .source=source, .next=roots->node[target].aliases, .instruction=UINT32_MAX,
        .suspension=!root, .callable_origin=true,
        .module_transfer=!root ? 3u : roots->node[source].cell ? 4u : 0u};
    roots->node[target].aliases = index;
    return effect_check_dependency(build, source, target);
}

static bool effect_check_suspend_alias(EffectCheckBuild *build, uint32_t target, uint32_t source,
    uint32_t instruction) {
    if (!effect_check_alias(build, target, source)) return false;
    EffectCheckAlias *alias = &build->roots->alias[build->roots->node[target].aliases];
    alias->suspension = true;
    alias->instruction = instruction;
    return true;
}

static const XrXirTypes *effect_check_types_read(const EffectCheckBuild *build);

static bool effect_check_element(EffectCheckBuild *build, uint32_t target, uint32_t field, uint32_t source) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->elements == roots->element_capacity) {
        EffectCheckElement *values = xir_compile_array_grow(build->memory, roots->element,
            roots->elements, sizeof(*values), &roots->element_capacity, &build->status);
        if (!values) return false;
        roots->element = values;
    }
    uint32_t index = roots->elements++;
    roots->element[index] = (EffectCheckElement){source, field, roots->node[target].elements};
    roots->node[target].elements = index;
    return true;
}

static bool effect_check_tuple(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_TUPLE;
}

/* A call lends the binding behind OPERAND to code that may write it. A
 * function in it is then any function of its declared type. What an Array or
 * an object holds is never known better than that. The closure that lends a
 * captured variable counts as code that uses it. */
static bool effect_check_lend(EffectCheckBuild *build, uint32_t function, uint32_t operand) {
    const XrXirTypes *types = build->module->types;
    const EffectCheckFunction *row = &build->roots->function[function];
    if (operand < row->capture_count && build->roots->node[row->first + operand].cell &&
        !effect_check_alias(build, row->root, row->first + operand)) return false;
    XrXirType held = xr_xir_cell_element(types, xr_xir_operand_type(&build->module->functions[function], operand));
    const XrXirTypeNode *signature = xr_xir_held_signature(types, held);
    if (!signature && !effect_check_tuple(types, held)) return true;
    uint32_t contents = effect_check_contents(build, function, operand);
    if (contents == UINT32_MAX) return false;
    build->roots->node[contents].callable_opaque = true;
    return true;
}

static EffectCheckNode effect_check_empty_node(uint32_t function) {
    return (EffectCheckNode){.function = function, .dependencies = UINT32_MAX,
        .consumers = UINT32_MAX, .aliases = UINT32_MAX, .calls = UINT32_MAX, .last_call = UINT32_MAX,
        .bindings = UINT32_MAX, .captured_writes = UINT32_MAX, .elements = UINT32_MAX, .component = UINT32_MAX,
        .block = UINT32_MAX,
        .suspend_reason = UINT32_MAX, .suspend_call = UINT32_MAX,
        .suspend_parameter = UINT32_MAX, .suspend_instruction = UINT32_MAX,
        .suspend_seed_instruction = UINT32_MAX,
        .suspend_distance = UINT32_MAX, .suspend_order = UINT32_MAX,
        .module_seeds = UINT32_MAX, .module_sets = {UINT32_MAX, UINT32_MAX, UINT32_MAX}};
}

#include "xxir_effect_module_access.inc.c"
#include "xxir_effect_release.inc.c"
#include "xxir_effect_default_callback.inc.c"

static bool effect_check_view_module_access(EffectCheckBuild *build, bool *needed) {
    uint8_t *flags = NULL;
    build->status = xir_compile_view_flags_new(build->memory, build->module->types, &flags);
    if (build->status != XR_XIR_OK) return false;
    bool found = false;
    for (uint32_t f = 0; flags && f < build->module->function_count && !found; ++f) {
        const XrXirFunction *function = &build->module->functions[f];
        const XrXirTypeNode *node = xr_xir_type_node(build->module->types, function->result);
        found = node && (flags[(uint32_t)function->result - XR_XIR_CONSTRUCTED_TYPE_BASE] & 3u) != 0;
        for (uint32_t p = 0; p < function->parameter_count && !found; ++p) {
            node = xr_xir_type_node(build->module->types, function->parameters[p]);
            found = node && (flags[(uint32_t)function->parameters[p] - XR_XIR_CONSTRUCTED_TYPE_BASE] & 3u) != 0;
        }
        for (uint32_t i = 0; i < function->instruction_count && !found; ++i) {
            XrXirType type = function->instructions[i].type;
            node = xr_xir_type_node(build->module->types, type);
            found = node && (flags[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE] & 3u) != 0;
        }
    }
    xr_compile_resources_free(flags); *needed = found; return true;
}

static XrXirStatus effect_check_module_order(EffectCheckBuild *build);

static XrXirStatus effect_check_allocate(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = xir_compile_calloc(build->memory, 1, sizeof(*roots), &build->status);
    if (!roots) return build->status;
    build->roots = roots;
    roots->resources = build->memory->resources;
    roots->borrowed_types = build->module->types;
    roots->module_access = build->module->declarations != NULL;
    if (!roots->module_access && !effect_check_view_module_access(build, &roots->module_access)) return build->status;
    roots->reach = xir_compile_calloc(build->memory, 1, sizeof(*roots->reach), &build->status);
    if (!roots->reach) return build->status;
    roots->stringable_interface = roots->stringable_integer = roots->stringable_string = UINT32_MAX;
    roots->functions = build->module->function_count;
    roots->templates = roots->function_capacity = roots->functions;
    roots->modules = build->module->declarations ? build->module->declarations->module_count : 1;
    if (!roots->modules || (uint64_t)roots->modules + 1 > SIZE_MAX / sizeof(uint32_t))
        return XR_XIR_BAD_STRUCTURE;
    roots->function = xir_compile_calloc(build->memory, roots->functions,
        sizeof(*roots->function), &build->status);
    if (!roots->function) return build->status;
    roots->module_offsets = xir_compile_calloc(build->memory, (size_t)roots->modules + 1,
        sizeof(*roots->module_offsets), &build->status);
    if (!roots->module_offsets) return build->status;
    uint64_t nodes = 0;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        if (!effect_check_poll(build)) return build->status;
        const XrXirFunction *source = &build->module->functions[f];
        uint64_t values = (uint64_t)source->parameter_count + source->instruction_count;
        uint32_t stride = effect_suspend_words(source->parameter_count);
        uint64_t expressions = values * 2 + 3;
        if (expressions > UINT32_MAX - nodes ||
            expressions > SIZE_MAX / sizeof(uint64_t) / stride) return XR_XIR_OVERFLOW;
        EffectCheckFunction *function = &roots->function[f];
        *function = (EffectCheckFunction){.first = (uint32_t)nodes, .values = (uint32_t)values,
            .contents = (uint32_t)(nodes + values),
            .parameters = source->parameter_count, .stride = stride,
            .result_contents = (uint32_t)(nodes + values * 2),
            .root = (uint32_t)(nodes + values * 2 + 1), .result = (uint32_t)(nodes + values * 2 + 2),
            .last = (uint32_t)(nodes + expressions - 1),
            .declaration = f};
        if (build->module->declarations && build->module->declarations->functions) {
            const XrXirFunctionIdentity *identity = &build->module->declarations->functions[f];
            function->module = identity->module;
            function->native_callable = identity->native_callable;
            function->capture_count = identity->capture_count;
        }
        if (function->module >= roots->modules) return XR_XIR_BAD_STRUCTURE;
        ++roots->module_offsets[function->module + 1];
        if (build->module->generics)
            function->generic_parameters = build->module->generics[f].parameter_count;
        function->bits = xir_compile_calloc(build->memory, (size_t)expressions * stride,
            sizeof(*function->bits), &build->status);
        if (!function->bits) return build->status;
        nodes += expressions;
    }
    roots->nodes = (uint32_t)nodes;
    roots->node_capacity = roots->nodes;
    /* Every node receives a complete value before collection. On failure the
     * owner frees the slab without visiting a partially initialized row. */
    if (nodes > SIZE_MAX / sizeof(*roots->node)) return XR_XIR_OVERFLOW;
    roots->node = xir_compile_alloc(build->memory, (size_t)nodes * sizeof(*roots->node), &build->status);
    if (!roots->node) return build->status;
    build->status = effect_check_module_order(build);
    if (build->status != XR_XIR_OK) return build->status;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        const EffectCheckFunction *function = &roots->function[f];
        const EffectCheckNode empty = effect_check_empty_node(f);
        for (uint32_t n = function->first; n <= function->last; ++n) {
            if (!effect_check_poll(build)) return build->status;
            roots->node[n] = empty;
        }
    }
    return effect_release_closers(build) ? effect_check_default_callbacks(build) : build->status;
}

static bool effect_check_type_arguments(EffectCheckBuild *build, uint32_t function,
    const XrXirInstruction *op, uint32_t *first, uint32_t *count) {
    EffectCheckedRoots *roots = build->roots;
    const XrXirGeneric *generic = build->module->generics ? &build->module->generics[function] : NULL;
    uint32_t stored = generic ? generic->argument_count : 0;
    if (op->type_arguments[0] > stored || op->type_arguments[1] > stored - op->type_arguments[0]) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    *first = roots->type_arguments;
    *count = op->type_arguments[1];
    for (uint32_t a = 0; a < *count; ++a) {
        if (roots->type_arguments == roots->type_argument_capacity) {
            XrXirType *values = xir_compile_array_grow(build->memory, roots->type_argument,
                roots->type_arguments, sizeof(*values), &roots->type_argument_capacity, &build->status);
            if (!values) return false;
            roots->type_argument = values;
        }
        roots->type_argument[roots->type_arguments++] = generic->arguments[op->type_arguments[0] + a];
    }
    return true;
}

/* A naked binder can become callable after substitution. Keep its value
 * equations while the admitted body is available to the numeric producer. */
static bool effect_check_callable_result(const XrXirTypes *types, XrXirType type) {
    return xr_xir_held_signature(types, type) ||
        ((uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT);
}

static bool effect_check_array_result(const XrXirTypes *types, XrXirType type) {
    return xr_xir_type_is_array(types, type) ||
        ((uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT);
}

/* A call that names a type says there how many arguments it takes and whether
 * it waits. An interface answers for whatever method stands behind it, and its
 * calls pass the receiver first. */
static bool effect_check_declared_call(EffectCheckBuild *build, uint32_t node, const EffectCheckPending *pending,
    bool requirement) {
    const XrXirTypes *types = build->module->types;
    const XrXirInterfaceTable *table = requirement && types ? types->interfaces : NULL;
    if (requirement && (!table || pending->selector >= table->count ||
            pending->member >= table->declarations[pending->selector].method_count)) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    const XrXirType type = requirement ?
        table->declarations[pending->selector].methods[pending->member].signature : pending->receiver_type;
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, type);
    if (!signature || (requirement ? pending->argument_count != signature->parameter_count + 1u :
            pending->argument_count > signature->parameter_count)) {
        build->status = XR_XIR_BAD_TYPE;
        return false;
    }
    const EffectWait wait = effect_type_wait(types, type);
    if (wait == EFFECT_WAIT_DECLARED || (requirement && wait == EFFECT_WAIT_OPEN))
        effect_check_suspend_seed(build->roots, node, pending->instruction, XIR_WAIT_FUNCTION);
    return true;
}

static bool effect_check_pending(EffectCheckBuild *build, uint32_t function,
    uint32_t instruction, uint32_t node, EffectCheckPendingKind kind) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->pending_count == roots->pending_capacity) {
        EffectCheckPending *pending = xir_compile_array_grow(build->memory, roots->pending,
            roots->pending_count, sizeof(*pending), &roots->pending_capacity, &build->status);
        if (!pending) return false;
        roots->pending = pending;
    }
    const XrXirFunction *body = &build->module->functions[function];
    const XrXirInstruction *op = &body->instructions[instruction];
    EffectCheckPending pending = {.function = function, .instruction = instruction, .node = node,
        .kind = kind, .argument_first = roots->arguments, .argument_count = op->args[1], .receiver = UINT32_MAX,
        .result = UINT32_MAX};
    if (kind == EFFECT_CHECK_REQUIREMENT) {
        pending.selector = xr_xir_required_interface(op);
        pending.member = xr_xir_required_member(op);
    }
    if (kind != EFFECT_CHECK_CLASS_DISPATCH && (effect_check_callable_result(build->module->types, op->type) ||
        effect_module_view_type(build->module->types, op->type)))
        pending.result = roots->function[function].first + body->parameter_count + instruction;
    uint32_t receiver = UINT32_MAX;
    if (kind == EFFECT_CHECK_CLASS_DISPATCH || kind == EFFECT_CHECK_TUPLE_FIELD) {
        pending.selector = (uint32_t)op->immediate;
        receiver = op->args[0];
    } else if (kind == EFFECT_CHECK_HIGHER_ORDER) receiver = (uint32_t)op->immediate;
    else if (op->args[1] && op->args[0] < body->operand_count) receiver = body->operands[op->args[0]];
    pending.receiver = effect_check_value(build, function, receiver);
    if (pending.receiver == UINT32_MAX) return false;
    pending.receiver_type = xr_xir_operand_type(body, receiver);
    pending.result_type = op->type;
    const uint32_t *arguments = &receiver;
    uint32_t argument_count = 1;
    if (kind == EFFECT_CHECK_TUPLE_FIELD) {
        /* The receiver is already the operand's value node. TUPLE_NEW marks its
         * own contents node as the tuple, and that node shares no index space
         * with values, so the walk must start at the value and follow the alias
         * TUPLE_NEW records to its contents. */
        argument_count = 0;
    } else if (kind != EFFECT_CHECK_CLASS_DISPATCH) {
        if (op->args[0] > body->operand_count || op->args[1] > body->operand_count - op->args[0]) {
            build->status = XR_XIR_BAD_STRUCTURE;
            return false;
        }
        arguments = op->args[1] ? body->operands + op->args[0] : NULL;
        argument_count = op->args[1];
    }
    pending.argument_count = argument_count;
    if (argument_count && !arguments) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if ((kind == EFFECT_CHECK_HIGHER_ORDER || kind == EFFECT_CHECK_REQUIREMENT) &&
        !effect_check_declared_call(build, node, &pending, kind == EFFECT_CHECK_REQUIREMENT)) return false;
    for (uint32_t a = 0; a < argument_count; ++a) {
        uint32_t value = effect_check_value(build, function, arguments[a]);
        if (value == UINT32_MAX) return false;
        if (kind != EFFECT_CHECK_CLASS_DISPATCH && !effect_check_lend(build, function, arguments[a])) return false;
        if (roots->arguments == roots->argument_capacity) {
            uint32_t *values = xir_compile_array_grow(build->memory, roots->argument,
                roots->arguments, sizeof(*values), &roots->argument_capacity, &build->status);
            if (!values) return false;
            roots->argument = values;
        }
        roots->argument[roots->arguments++] = value;
    }
    if (!effect_check_type_arguments(build, function, op, &pending.type_first, &pending.type_count)) return false;
    roots->pending[roots->pending_count++] = pending;
    return true;
}

static uint32_t effect_check_actual_contents(const EffectCheckedRoots *roots, uint32_t actual) {
    const EffectCheckFunction *caller = &roots->function[roots->node[actual].function];
    XR_DCHECK(actual >= caller->first && actual - caller->first < caller->values,
        "Application actuals name admitted physical values");
    return caller->contents + actual - caller->first;
}

static bool effect_check_call_record(EffectCheckBuild *build, uint32_t output, EffectCheckCall call) {
    EffectCheckedRoots *roots = build->roots;
    if (output >= roots->nodes || call.target >= roots->nodes || call.first > roots->arguments ||
        call.count > roots->arguments - call.first) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if (roots->calls == roots->call_capacity) {
        EffectCheckCall *values = xir_compile_array_grow(build->memory, roots->call,
            roots->calls, sizeof(*values), &roots->call_capacity, &build->status);
        if (!values) return false;
        roots->call = values;
    }
    uint32_t index = roots->calls++;
    /* Source order breaks equal first-cause choices without retaining bodies. */
    call.next = UINT32_MAX;
    call.output = output;
    roots->call[index] = call;
    if (roots->node[output].last_call == UINT32_MAX) roots->node[output].calls = index;
    else roots->call[roots->node[output].last_call].next = index;
    roots->node[output].last_call = index;
    EffectCheckFunction callee = roots->function[roots->node[call.target].function];
    uint8_t use = call.protocol == EFFECT_CALL_WORKER_SPAWN || call.protocol == EFFECT_CALL_MAIN_SPAWN ? 2 : call.protocol;
    /* Invoking a closure supplies its existing capture prefix. Those Cells
     * retain the capture role instead of acquiring a second ref-call role. */
    for (uint32_t p = 0; p < call.count; ++p)
        roots->node[callee.first + p].cell_use |=
            use == 2 && p < callee.capture_count ? 1u : use;
    if (call.protocol == 1) for (uint32_t p = call.count; p < callee.parameters; ++p)
        roots->node[callee.first + p].cell_use |= 2;
    /* Schedule the inputs together once specialization has bound the target. */
    return true;
}


static bool effect_check_argument(EffectCheckBuild *build, uint32_t value) {
    EffectCheckedRoots *roots = build->roots;
    if (value >= roots->nodes) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if (roots->arguments == roots->argument_capacity) {
        uint32_t *values = xir_compile_array_grow(build->memory, roots->argument,
            roots->arguments, sizeof(*values), &roots->argument_capacity, &build->status);
        if (!values) return false;
        roots->argument = values;
    }
    roots->argument[roots->arguments++] = value;
    return true;
}

typedef enum EffectCheckCallOutput {
    EFFECT_CHECK_OUTPUT_ROOT,
    EFFECT_CHECK_OUTPUT_VALUE,
    EFFECT_CHECK_OUTPUT_CONTENTS
} EffectCheckCallOutput;

static bool effect_check_call(EffectCheckBuild *build, uint32_t output,
    uint32_t target, const XrXirInstruction *op, uint32_t instruction, EffectCheckCallOutput result) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t caller = roots->node[output].function;
    const XrXirFunction *function = &build->module->functions[caller];
    uint32_t operand_first = 0, argument_count = 0;
    if (!xr_xir_direct_argument_range(op, &operand_first, &argument_count) ||
        target >= roots->functions || operand_first > function->operand_count ||
        argument_count > function->operand_count - operand_first ||
        argument_count > roots->function[target].parameters) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    uint32_t first = roots->arguments;
    uint8_t protocol = op->op == XR_XIR_FUNCTION_REF || op->op == XR_XIR_GENERATOR_NEW ? 1u : 2u;
    for (uint32_t p = 0; p < argument_count; ++p) {
        uint32_t operand = function->operands[operand_first + p];
        uint32_t value = effect_check_value(build, caller, operand);
        if (value == UINT32_MAX || (protocol == 2 && !effect_check_lend(build, caller, operand))) return false;
        if (!effect_check_argument(build, value)) return false;
    }
    uint32_t callee = result == EFFECT_CHECK_OUTPUT_CONTENTS ? roots->function[target].result_contents :
        result == EFFECT_CHECK_OUTPUT_VALUE ? roots->function[target].result : roots->function[target].root;
    EffectCheckCall call = {.target = callee, .first = first, .count = argument_count,
        .instruction = instruction, .protocol = protocol,
        .default_result = result && effect_check_default_result(build, function, op)};
    if (build->status != XR_XIR_OK ||
        !effect_check_type_arguments(build, caller, op, &call.type_first, &call.type_count)) return false;
    return effect_check_call_record(build, output, call);
}

static bool effect_check_copy(EffectCheckBuild *build, uint32_t function,
    uint32_t target, uint32_t source) {
    source = effect_check_value(build, function, source);
    if (source == UINT32_MAX || !effect_check_alias(build, target, source)) return false;
    EffectCheckFunction row = build->roots->function[function];
    if (target < row.first || target - row.first >= row.values) return true;
    uint32_t target_contents = row.contents + target - row.first;
    uint32_t source_contents = row.contents + source - row.first;
    if (!effect_check_alias(build, target_contents, source_contents)) return false;
    XrXirType type = xr_xir_operand_type(&build->module->functions[function], source - row.first);
    return !xr_xir_held_signature(build->module->types, xr_xir_array_element(build->module->types, type)) ||
        effect_check_alias(build, source_contents, target_contents);
}

#include "xxir_effect_iterator.inc.c"

/* Whether OP makes a function value or hands one of this body on. Any other
 * result comes out of a call, a container, an object or a task, where only a
 * function that can be kept ever went in. */
static bool effect_check_known_function(const XrXirTypes *types, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF: case XR_XIR_NULLABLE_NONE:
    case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_VALUE_TAKE:
    case XR_XIR_PLACE_TAKE: case XR_XIR_PLACE_READ:
    case XR_XIR_PHI: case XR_XIR_FUNCTION_WEAKEN: return true;
    default: return xr_xir_op_same_function(types, op);
    }
}

static bool effect_check_instruction_metadata(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    const XrXirFunction *function = &build->module->functions[f];
    const XrXirInstruction *op = &function->instructions[i];
    EffectCheckFunction row = build->roots->function[f];
    uint32_t value = row.first + function->parameter_count + i;
    /* A binding is no value. Reads and writes work on its contents node. */
    bool binding = xr_xir_place_is_binding(xr_xir_place_op_kind(op->op));
    /* All that this function knows of a module constant is its type. */
    bool constant = xr_xir_op_reads_constant(build->module->declarations, function, op);
    build->roots->node[value].type = binding ? XR_XIR_UNIT : op->type;
    build->roots->node[value].binding = binding;
    build->roots->node[value].cell = binding || xr_xir_type_is_cell(build->module->types, op->type);
    if (build->roots->node[value].cell) {
        build->roots->node[value].payload = xr_xir_contents(build->module->types, op->type);
        effect_check_wait_type(build->roots, build->module->types, row.contents + function->parameter_count + i,
            build->roots->node[value].payload, i);
    }
    if (!binding) effect_check_wait_type(build->roots, build->module->types, value, op->type, i);
    build->roots->node[value].weaken = op->op == XR_XIR_FUNCTION_WEAKEN;
    build->roots->node[value].erased = xr_xir_weaken_forgets(op->op, op->immediate);
    EffectCheckNode *contents = &build->roots->node[row.contents + function->parameter_count + i];
    contents->type = binding ? XR_XIR_UNIT : op->type;
    contents->contents_value = true;
    build->roots->node[value].module_cell = build->roots->node[value].cell &&
        xr_xir_place_lifetime(xr_xir_place_op_kind(op->op)) == XR_XIR_LIFETIME_STATIC;
    /* A binding without a value has no reaching contents before its first write. */
    if (op->op == XR_XIR_LOCAL_UNINIT) return true;
    XrXirFunctionEffects control = {0};
    if (effect_seed_opcode(op->op, &control) == EFFECT_SEED_INVALID) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    /* A yield hands a value to the consumer, which runs on the same task. */
    if (control.may_suspend && op->op != XR_XIR_GENERATOR_YIELD)
        effect_check_suspend_seed(build->roots, row.root, i, XIR_WAIT_OPERATION);
    if (!effect_iterator_seed(build, f, i, op)) return false;
    if (xr_xir_op_creates_task(op->op)) build->roots->node[row.root].task_creation = true;
    EffectCheckNode *root = &build->roots->node[row.root];
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        /* Conservative until the receiver has been resolved. */
        root->access_denied |= EFFECT_ACCESS_UNKNOWN;
    } else if (!effect_default_access_local(function, op) &&
        !effect_default_access_value(build->module->types, function, op)) {
        root->access_seed |= effect_default_hidden_access(build->module, f, op);
        root->access_denied |= root->access_seed;
    }
    bool callable = xr_xir_held_signature(build->module->types, build->roots->node[value].type) != NULL;
    const bool same = xr_xir_op_same_function(build->module->types, op);
    const bool known = !constant && effect_check_known_function(build->module->types, op);
    build->roots->node[value].conversion = callable &&
        (op->op == XR_XIR_COPY || op->op == XR_XIR_FUNCTION_WEAKEN || same);
    build->roots->node[value].nothing = callable && op->op == XR_XIR_NULLABLE_NONE;
    build->roots->node[value].storable_value = !known;
    bool default_result = callable && effect_check_default_result(build, function, op);
    /* A call finds the members of a Tuple through its contents. */
    build->roots->node[value].callable_opaque = callable && !default_result && !known && op->op != XR_XIR_TUPLE_FIELD;
    if (callable && !default_result && build->roots->node[value].wait == EFFECT_WAIT_OPEN) {
        switch (op->op) {
        case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF:
        case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN:
        case XR_XIR_PLACE_TAKE: case XR_XIR_VALUE_TAKE:
        case XR_XIR_PHI: case XR_XIR_FUNCTION_WEAKEN: case XR_XIR_NULLABLE_NONE: break;
        default:
            /* A variable of this body names what it holds. A type that leaves
             * the wait open has no business anywhere else. */
            if (!same && (constant || !xr_xir_op_reads_binding(function, op) || xr_xir_op_reads_slot(function, op)))
                effect_check_suspend_seed(build->roots, value, i, XIR_WAIT_FUNCTION);
            break;
        }
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN) {
        uint32_t origin = effect_check_value(build, f, op->args[0]);
        if (origin == UINT32_MAX || !effect_check_alias(build, value, origin)) return false;
    }
    return true;
}

static bool effect_check_instruction(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    const XrXirFunction *function = &build->module->functions[f];
    const XrXirInstruction *op = &function->instructions[i];
    EffectCheckFunction row = build->roots->function[f];
    uint32_t value = row.first + function->parameter_count + i;
    if (!effect_check_instruction_metadata(build, f, i)) return false;
    if (!effect_module_instruction(build, f, i) || !effect_release_instruction(build, f, i)) return false;
    /* A reference to a whole binding stands for the binding, whose node its uses name. */
    if (op->op == XR_XIR_LOCAL_UNINIT || xr_xir_borrowed_binding(function, function->parameter_count + i) !=
        function->parameter_count + i) return true;
    bool callable = effect_check_callable_result(build->module->types, build->roots->node[value].type);
    if (xr_xir_op_same_function(build->module->types, op)) return effect_check_copy(build, f, value, op->args[0]);
    switch (op->op) {
    case XR_XIR_GO: case XR_XIR_SCOPED_GO: case XR_XIR_GO_MAIN: case XR_XIR_SCOPED_GO_MAIN:
    case XR_XIR_GO_BACKGROUND: case XR_XIR_GO_MAIN_BACKGROUND:
    case XR_XIR_GO_PINNED: case XR_XIR_SCOPED_GO_PINNED: case XR_XIR_GO_PINNED_BACKGROUND: {
        if (op->immediate < 0 || (uint64_t)op->immediate >= build->roots->templates) return false;
        /* The body runs in a task of its own, so its suspension never marks
         * this dispatch. */
        bool main_domain = xr_xir_op_is_main_spawn(op->op);
        uint32_t output = main_domain ? row.root : value;
        if (!effect_check_call(build, output, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_ROOT)) return false;
        uint32_t call = build->roots->node[output].last_call;
        build->roots->call[call].protocol = main_domain ? EFFECT_CALL_MAIN_SPAWN : EFFECT_CALL_WORKER_SPAWN;
        return true;
    }
    case XR_XIR_CALL_REQUIREMENT: case XR_XIR_INVOKE_REQUIREMENT:
        return effect_check_pending(build, f, i, row.root, EFFECT_CHECK_REQUIREMENT);
    case XR_XIR_CLASS_METHOD_REF:
        return effect_check_pending(build, f, i, value, EFFECT_CHECK_CLASS_DISPATCH);
    case XR_XIR_FUNCTION_REF:
        return op->immediate >= 0 && (uint64_t)op->immediate < build->roots->functions &&
            effect_check_call(build, value, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_ROOT);
    case XR_XIR_CALL: case XR_XIR_INVOKE:
        if (op->immediate < 0 || (uint64_t)op->immediate >= build->roots->functions) return false;
        if (!effect_check_call(build, row.root, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_ROOT)) return false;
        if ((callable || effect_module_view_type(build->module->types, op->type)) &&
            !effect_check_call(build, value, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_VALUE)) return false;
        return !effect_check_array_result(build->module->types, op->type) ||
            effect_check_call(build, row.contents + function->parameter_count + i, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_CONTENTS);
    case XR_XIR_CALL_DEFAULT: case XR_XIR_INVOKE_DEFAULT: {
        const uint32_t target = xr_xir_default_function(build->module, op);
        if (target == UINT32_MAX) return false;
        XrXirInstruction call = {.op = op->op, .type_arguments = {op->type_arguments[0], op->type_arguments[1]}};
        if (!effect_check_call(build, row.root, target, &call, i, EFFECT_CHECK_OUTPUT_ROOT)) return false;
        if ((callable || effect_module_view_type(build->module->types, op->type)) &&
            !effect_check_call(build, value, target, &call, i, EFFECT_CHECK_OUTPUT_VALUE)) return false;
        return !effect_check_array_result(build->module->types, op->type) ||
            effect_check_call(build, row.contents + function->parameter_count + i, target, &call, i, EFFECT_CHECK_OUTPUT_CONTENTS);
    }
    case XR_XIR_GENERATOR_NEW:
        /* The body runs on the task that makes the Iterator, wherever that
         * task takes it, so the maker uses whatever variables the body uses. */
        return op->immediate >= 0 && (uint64_t)op->immediate < build->roots->functions &&
            effect_check_call(build, value, (uint32_t)op->immediate, op, i, EFFECT_CHECK_OUTPUT_ROOT) &&
            effect_check_alias(build, row.root, value);
    case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT:
    case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE:
        if (!effect_check_copy(build, f, row.root, op->args[0])) return false;
        effect_iterator_receiver(&build->roots->alias[build->roots->node[row.root].aliases], op->op, i);
        break;
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT:
        if (op->immediate < 0 || (uint64_t)op->immediate >= row.values) return false;
        return effect_check_pending(build, f, i, row.root, EFFECT_CHECK_HIGHER_ORDER);
    case XR_XIR_INVOKE_RESULT:
        return effect_check_copy(build, f, value, function->parameter_count + (uint32_t)op->immediate);
    case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN:
    case XR_XIR_PLACE_BORROW: case XR_XIR_VALUE_TAKE:
        return effect_check_copy(build, f, value, op->args[0]);
    case XR_XIR_PLACE_TAKE: case XR_XIR_PLACE_READ: {
        if (xr_xir_op_reads_constant(build->module->declarations, function, op)) break;
        uint32_t cell = effect_check_value(build, f, op->args[0]);
        if (cell == UINT32_MAX || !effect_check_alias(build, row.root, cell) ||
            !effect_check_alias(build, value, effect_check_contents(build, f, op->args[0]))) return false;
        build->roots->alias[build->roots->node[value].aliases].callable_origin = false;
        /* Module Cells are published storage, and so is a part of a variable.
         * The contents contract covers opaque branches while known reaching
         * values retain their own edges. */
        if (build->roots->node[cell].module_cell ||
            xr_xir_place_is_projection(xr_xir_place_kind(function, op->args[0])))
            build->roots->node[value].storable_value = true;
        return true;
    }
    case XR_XIR_ARRAY_NEW: case XR_XIR_TUPLE_NEW: {
        uint32_t contents = row.contents + function->parameter_count + i;
        build->roots->node[contents].tuple = op->op == XR_XIR_TUPLE_NEW;
        /* The aggregate's own value reaches the element edges only through its
         * contents node, which shares no index space with values. */
        if (!effect_check_alias(build, value, contents)) return false;
        if (op->args[0] > function->operand_count ||
            op->args[1] > function->operand_count - op->args[0]) return false;
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            uint32_t operand = function->operands[op->args[0] + p];
            if (!effect_check_callable_result(build->module->types, xr_xir_operand_type(function, operand))) continue;
            uint32_t input = effect_check_value(build, f, operand);
            if (input == UINT32_MAX || !effect_check_element(build, contents, p, input) ||
                !effect_check_alias(build, contents, input)) return false;
        }
        return true;
    }
    case XR_XIR_ARRAY_GET:
        if (op->args[0] >= row.values) return false;
        return !callable || effect_check_alias(build, value, effect_check_contents(build, f, op->args[0]));
    case XR_XIR_TUPLE_FIELD:
        return !callable || effect_check_pending(build, f, i, value, EFFECT_CHECK_TUPLE_FIELD);
    case XR_XIR_ARRAY_RESERVE:
        return effect_check_copy(build, f, value, op->args[0]);
    case XR_XIR_ARRAY_REPEAT:
        return effect_check_alias(build, row.contents + function->parameter_count + i,
            effect_check_value(build, f, op->args[1]));
    case XR_XIR_ARRAY_PUSH:
        if (op->args[0] >= row.values) return false;
        return xr_xir_is_root(build->module->types, function, op->args[0]) ||
            effect_check_alias(build, row.contents + op->args[0], effect_check_value(build, f, op->args[1]));
    case XR_XIR_ARRAY_SET: {
        if (op->args[0] > function->operand_count || function->operand_count - op->args[0] < 3) return false;
        uint32_t array = function->operands[op->args[0]];
        if (array >= row.values) return false;
        return xr_xir_is_root(build->module->types, function, array) ||
            effect_check_alias(build, row.contents + array, effect_check_value(build, f, function->operands[op->args[0] + 2]));
    }
    case XR_XIR_PHI:
        if (op->args[0] > function->operand_count || op->args[1] > function->operand_count - op->args[0] ||
            op->args[1] % 2) return false;
        for (uint32_t p = 1; p < op->args[1]; p += 2) {
            uint32_t input = function->operands[op->args[0] + p];
            if (!effect_check_copy(build, f, value, input)) return false;
        }
        return true;
    case XR_XIR_RETURN:
        if (effect_check_callable_result(build->module->types, function->result) &&
            !effect_check_copy(build, f, row.result, op->args[0])) return false;
        return !effect_check_array_result(build->module->types, function->result) ||
            effect_check_alias(build, row.result_contents, row.contents + op->args[0]);
    case XR_XIR_LOCAL_NEW: {
        uint32_t input = effect_check_value(build, f, op->args[0]);
        return input != UINT32_MAX && effect_check_alias(build,
            row.contents + function->parameter_count + i, input);
    }
    case XR_XIR_STRING_APPEND: case XR_XIR_PLACE_WRITE: {
        uint32_t cell = effect_check_value(build, f, op->args[0]);
        uint32_t input = effect_check_value(build, f, op->args[1]);
        return cell != UINT32_MAX && input != UINT32_MAX &&
            effect_check_alias(build, row.root, cell) &&
            effect_check_alias(build, effect_check_contents(build, f, op->args[0]), input);
    }
    default: break;
    }
    return true;
}

/* Marks the instructions that run only behind a cancelled wait. A timed test
 * reaches them at its deadline too, and need not have suspended before. */
static bool effect_check_unwinding(EffectCheckBuild *build, uint32_t f) {
    const XrXirFunction *body = &build->module->functions[f];
    bool unwinds = false;
    for (uint32_t b = 0; b < body->block_count; ++b) unwinds |= body->blocks[b].unwind != 0;
    if (!unwinds || xr_xir_function_timed_test(build->module->declarations, f)) return true;
    uint32_t *order = xir_compile_alloc(build->memory, (size_t)body->block_count * sizeof(*order), &build->status);
    uint8_t *reached = xir_compile_calloc(build->memory, body->block_count, 1, &build->status);
    uint32_t count = 0, ordinary = 0;
    if (order && reached) {
        reached[0] = 1;
        order[count++] = 0;
    }
    for (int unwinding = 0; unwinding < 2; ++unwinding) {
        for (uint32_t at = 0; at < count && effect_check_poll(build); ++at) {
            uint32_t targets[3], edges = xr_xir_block_successors(body, order[at], targets);
            if (!unwinding && body->blocks[order[at]].unwind) --edges;
            for (uint32_t e = 0; e < edges; ++e) {
                if (reached[targets[e]]) continue;
                reached[targets[e]] = 1;
                order[count++] = targets[e];
            }
        }
        if (!unwinding) ordinary = count;
    }
    const EffectCheckFunction *row = &build->roots->function[f];
    for (uint32_t at = ordinary; at < count; ++at) {
        const XrXirBlock *block = &body->blocks[order[at]];
        for (uint32_t i = 0; i < block->count; ++i)
            build->roots->node[row->first + row->parameters + block->first + i].unwinding = true;
    }
    xr_compile_resources_free(reached);
    xr_compile_resources_free(order);
    return build->status == XR_XIR_OK;
}

/* The formula of NODE names the parameter BIT if its type leaves the wait to
 * the functions behind it. */
static void effect_check_parameter_wait(EffectCheckBuild *build, uint32_t node, XrXirType type, uint32_t bit) {
    EffectCheckedRoots *roots = build->roots;
    effect_check_wait_type(roots, build->module->types, node, type, UINT32_MAX);
    if (roots->node[node].wait != EFFECT_WAIT_OPEN || !xr_xir_held_signature(build->module->types, type)) return;
    effect_check_suspend_bits(roots, node)[bit / 64] |= UINT64_C(1) << (bit % 64);
    roots->node[node].suspend_parameter_seed = bit;
}

static XrXirStatus effect_check_collect(EffectCheckBuild *build) {
    for (uint32_t f = 0; f < build->roots->functions; ++f) {
        const XrXirFunction *body = &build->module->functions[f];
        EffectCheckFunction row = build->roots->function[f];
        build->roots->node[row.result].type = body->result;
        build->roots->node[row.result_contents].type = body->result;
        build->roots->node[row.result_contents].contents_value = true;
        build->roots->function[f].pending_first = build->roots->pending_count;
        const XrXirDeclarations *identity = build->module->declarations;
        if (identity && identity->functions && xir_native_suspends(identity->functions[f].native_callable))
            effect_check_suspend_seed(build->roots, row.root, UINT32_MAX, XIR_WAIT_OPERATION);
        build->roots->node[row.result].wait = (uint8_t)effect_type_wait(build->module->types, body->result);
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            EffectCheckNode *parameter_node = &build->roots->node[row.first + p];
            parameter_node->type = body->parameters[p];
            parameter_node->cell = xr_xir_type_is_cell(build->module->types, body->parameters[p]);
            if (parameter_node->cell) parameter_node->payload = xr_xir_contents(build->module->types, body->parameters[p]);
            parameter_node->escaping = xr_xir_function_parameter_escaping(body, p);
            parameter_node->callable_input = xr_xir_held_signature(build->module->types, body->parameters[p]) != NULL;
            parameter_node->mode = xr_xir_declared_parameter_mode(build->module->types, body->parameters[p],
                body->consume_parameters, body->consume_parameter_count, p);

            build->roots->node[row.contents + p].type = body->parameters[p];
            build->roots->node[row.contents + p].contents_value = true;
            if (!effect_iterator_parameter_seed(build, f, p, body->parameters[p])) return build->status;
            /* A captured variable stands for what it holds, any other
             * parameter for itself. */
            effect_check_parameter_wait(build, row.first + p, body->parameters[p], effect_suspend_bit(p));
            if (parameter_node->cell)
                effect_check_parameter_wait(build, row.contents + p, parameter_node->payload,
                    effect_suspend_bit(body->parameter_count + p));
            /* A stored T has no callable identity of its own. */
            if (parameter_node->callable_input && effect_check_substituted_parameter(build->module, f, p))
                parameter_node->erased = true;
            parameter_node->cell_parameter = parameter_node->cell;
        }
        if (!effect_check_unwinding(build, f)) return build->status;
        uint32_t block = 0;
        build->iterator_bindings = false;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!effect_check_poll(build)) return build->status;
            while (block + 1 < body->block_count && body->blocks[block + 1].first <= i) ++block;
            if (body->block_count) build->roots->node[row.first + row.parameters + i].block = block;
            if (build->roots->storage) {
                build->status = xir_storage_flow_observe(build->roots->storage, f, i, &body->instructions[i]);
                if (build->status != XR_XIR_OK) return effect_check_failure_site(build,f,i,build->status);
            }
            if (build->refiner && build->refiner->observe) {
                build->status = build->refiner->observe(build->refiner->context, build->module, f, i, &body->instructions[i]);
                if (build->status != XR_XIR_OK) return effect_check_failure_site(build,f,i,build->status);
            }
            if (!effect_check_instruction(build, f, i))
                return effect_check_failure_site(build,f,i,build->status == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : build->status);
        }
        if (build->iterator_bindings && !effect_iterator_escape_seed(build, f)) return build->status;
        build->roots->function[f].pending_count = build->roots->pending_count -
            build->roots->function[f].pending_first;
    }
    return XR_XIR_OK;
}

/* Prelude scalar adapters are admitted with their module while bodies are
 * available. Linkers consume only the exported witness ordinals. */
static XrXirStatus effect_check_builtin_interfaces(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    XirStringableRead read = xir_stringable_read(build->control);
    if (read.status != XR_XIR_OK) return read.status;
    for (uint32_t p = 0; p < roots->pending_count; ++p) {
        EffectCheckPending pending = roots->pending[p];
        if (pending.kind != EFFECT_CHECK_REQUIREMENT) continue;
        XrXirInterfaceApplication application = {pending.selector, NULL, 0};
        uint32_t module = UINT32_MAX;
        if (!xir_stringable_schema(build->module->types, build->module->declarations,
                application, &module, &read)) {
            if (read.status != XR_XIR_OK) return read.status;
            continue;
        }
        XrXirStatus status = xir_stringable_witness(build->module, application, 0,
            XR_XIR_I64, &roots->stringable_integer, &read);
        if (status != XR_XIR_OK) return status;
        roots->stringable_interface = pending.selector;
        for (uint32_t f = 0; f < build->module->function_count; ++f) {
            if (!effect_check_poll(build)) return build->status;
            const XrXirFunctionIdentity *identity = &build->module->declarations->functions[f];
            const XrXirFunction *function = &build->module->functions[f];
            if (identity->module == module && !identity->nominal_owner &&
                f != build->module->declarations->modules[module].initializer &&
                function->parameter_count == 1 && function->parameters[0] == XR_XIR_STRING)
                roots->stringable_string = f;
        }
        return roots->stringable_string == UINT32_MAX ? XR_XIR_BAD_TYPE : XR_XIR_OK;
    }
    return XR_XIR_OK;
}

static bool effect_check_type_argument(EffectCheckBuild *build, XrXirType type) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->type_arguments == roots->type_argument_capacity) {
        XrXirType *values = xir_compile_array_grow(build->memory, roots->type_argument,
            roots->type_arguments, sizeof(*values), &roots->type_argument_capacity, &build->status);
        if (!values) return false;
        roots->type_argument = values;
    }
    roots->type_argument[roots->type_arguments++] = type;
    return true;
}

static bool effect_check_types(EffectCheckBuild *build) {
    if (build->roots->terms) return true;
    EffectTerms *terms = xir_compile_calloc(build->memory, 1, sizeof(*terms), &build->status);
    if (!terms) return false;
    build->roots->terms = terms;
    terms->remaining = build->memory;
    build->status = effect_terms_seed(terms, build->module->types ? build->module->types : &effect_empty_types);
    return build->status == XR_XIR_OK;
}

static const XrXirTypes *effect_check_types_read(const EffectCheckBuild *build) {
    return build->roots->terms ? &build->roots->terms->types : build->roots->borrowed_types;
}

static bool effect_check_substitute(EffectCheckBuild *build, uint32_t function,
    XrXirType type, XrXirType *output) {
    EffectCheckFunction row = build->roots->function[function];
    if (!row.type_count) {
        *output = type;
        return true;
    }
    if (!effect_check_types(build)) return false;
    XrXirGeneric arguments = {.arguments = build->roots->type_argument + row.type_first,
        .argument_count = row.type_count};
    build->status = effect_terms_substitute(build->roots->terms, type, &arguments, output);
    return build->status == XR_XIR_OK;
}

static bool effect_check_substitute_arguments(EffectCheckBuild *build,
    uint32_t function, uint32_t first, uint32_t count, uint32_t *output) {
    *output = build->roots->type_arguments;
    for (uint32_t a = 0; a < count; ++a) {
        XrXirType type = build->roots->type_argument[first + a];
        if (!effect_check_substitute(build, function, type, &type) ||
            !effect_check_type_argument(build, type)) return false;
    }
    return true;
}

static uint32_t effect_check_instance_hash(const EffectCheckedRoots *roots,
    uint32_t declaration, uint32_t first, uint32_t count) {
    return xr_hash_int(declaration) ^ xr_hash_bytes(roots->type_argument + first,
        (size_t)count * sizeof(*roots->type_argument));
}

static bool effect_check_instance_index(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->functions - roots->templates < build->instance_index_capacity / 2) return true;
    uint64_t capacity = build->instance_index_capacity ? (uint64_t)build->instance_index_capacity * 2 : 32;
    if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(uint32_t)) {
        build->status = XR_XIR_OVERFLOW;
        return false;
    }
    uint32_t *index = xir_compile_calloc(build->memory, (size_t)capacity, sizeof(*index), &build->status);
    if (!index) return false;
    for (uint32_t f = roots->templates; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f];
        uint32_t at = effect_check_instance_hash(roots, row.declaration, row.type_first, row.type_count) &
            ((uint32_t)capacity - 1);
        while (index[at]) at = (at + 1) & ((uint32_t)capacity - 1);
        index[at] = f + 1;
    }
    xr_compile_resources_free(build->instance_index);
    build->instance_index = index;
    build->instance_index_capacity = (uint32_t)capacity;
    return true;
}

static bool effect_check_instance_storage(EffectCheckBuild *build, uint32_t count) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->functions == roots->function_capacity) {
        EffectCheckFunction *values = xir_compile_array_grow(build->memory, roots->function,
            roots->functions, sizeof(*values), &roots->function_capacity, &build->status);
        if (!values) return false;
        roots->function = values;
    }
    while (count > roots->node_capacity) {
        EffectCheckNode *values = xir_compile_array_grow(build->memory, roots->node,
            roots->nodes, sizeof(*values), &roots->node_capacity, &build->status);
        if (!values) return false;
        roots->node = values;
    }
    return true;
}

/* A generic instance binds numeric equations. It owns no executable body and
 * never fetches an instruction while resolving an interface requirement. */
static bool effect_check_instance_equations(EffectCheckBuild *build, uint32_t function) {
    EffectCheckedRoots *roots = build->roots;
    EffectCheckFunction row = roots->function[function];
    EffectCheckFunction source = roots->function[row.declaration];
    for (uint32_t n = source.first; n <= source.last; ++n) {
        uint32_t output = row.first + n - source.first;
        EffectCheckNode original = roots->node[n];
        for (uint32_t a = original.aliases; a != UINT32_MAX; a = roots->alias[a].next) {
            uint32_t input = row.first + roots->alias[a].source - source.first;
            if (!effect_check_alias(build, output, input)) return false;
            roots->alias[roots->node[output].aliases].suspension = roots->alias[a].suspension;
            roots->alias[roots->node[output].aliases].instruction = roots->alias[a].instruction;
            roots->alias[roots->node[output].aliases].callable_origin = roots->alias[a].callable_origin;
            roots->alias[roots->node[output].aliases].module_transfer = roots->alias[a].module_transfer;
        }
        for (uint32_t s = original.module_seeds; s != UINT32_MAX;) {
            EffectModuleSeed seed = roots->module_seed[s];
            XrXirType ended = (XrXirType) seed.identity;
            if (seed.kind == EFFECT_MODULE_ENDED && !effect_check_substitute(build, function, ended, &ended)) return false;
            if (seed.kind == EFFECT_MODULE_ENDED) seed.identity = (uint32_t) ended;
            if (!effect_module_seed(build, output, seed.property, seed.kind, seed.identity, seed.instruction)) return false;
            s = seed.next;
        }
        for (uint32_t e = original.elements; e != UINT32_MAX; e = roots->element[e].next) {
            EffectCheckElement element = roots->element[e];
            uint32_t input = row.first + element.source - source.first;
            if (!effect_check_element(build, output, element.field, input)) return false;
        }
        for (uint32_t c = original.calls; c != UINT32_MAX; c = roots->call[c].next) {
            EffectCheckCall call = roots->call[c];
            uint32_t first = roots->arguments;
            for (uint32_t p = 0; p < call.count; ++p) {
                uint32_t input = row.first + roots->argument[call.first + p] - source.first;
                if (!effect_check_argument(build, input)) return false;
            }
            call.first = first;
            if (!effect_check_substitute_arguments(build, function, call.type_first,
                    call.type_count, &call.type_first) || !effect_check_call_record(build, output, call)) return false;
        }
    }
    roots->function[function].pending_first = roots->pending_count;
    for (uint32_t p = 0; p < source.pending_count; ++p) {
        EffectCheckPending pending = roots->pending[source.pending_first + p];
        pending.function = function;
        pending.node = row.first + pending.node - source.first;
        pending.receiver = row.first + pending.receiver - source.first;
        if (pending.result != UINT32_MAX) pending.result = row.first + pending.result - source.first;
        pending.linked = pending.receiver_only = pending.absent = false;
        uint32_t first = roots->arguments;
        for (uint32_t a = 0; a < pending.argument_count; ++a) {
            uint32_t input = row.first + roots->argument[pending.argument_first + a] - source.first;
            if (!effect_check_argument(build, input)) return false;
        }
        pending.argument_first = first;
        if (!effect_check_substitute(build, function, pending.receiver_type, &pending.receiver_type) ||
            !effect_check_substitute(build, function, pending.result_type, &pending.result_type) ||
            !effect_check_substitute_arguments(build, function, pending.type_first,
                pending.type_count, &pending.type_first)) return false;
        if (roots->pending_count == roots->pending_capacity) {
            EffectCheckPending *values = xir_compile_array_grow(build->memory, roots->pending,
                roots->pending_count, sizeof(*values), &roots->pending_capacity, &build->status);
            if (!values) return false;
            roots->pending = values;
        }
        roots->pending[roots->pending_count++] = pending;
    }
    roots->function[function].pending_count = roots->pending_count - roots->function[function].pending_first;
    return true;
}

/* A call of a function chosen by type binds the body for its closed types. */
static bool effect_check_select(EffectCheckBuild *build, uint32_t *declaration, uint32_t *first, uint32_t *count) {
    const XrXirDeclarations *declarations = build->module->declarations;
    if (!xir_type_selection_applies(declarations, *declaration)) return true;
    const XrXirTypes *types = effect_check_types_read(build);
    XirTypeView arguments[XIR_TYPE_SELECTION_BINDERS];
    XirTypeSelected selected;
    if (*count > XIR_TYPE_SELECTION_BINDERS) {
        build->status = XR_XIR_BUDGET;
        return false;
    }
    for (uint32_t a = 0; a < *count; ++a) {
        arguments[a] = (XirTypeView){.types = types, .type = build->roots->type_argument[*first + a]};
        if (xr_xir_type_span(types, arguments[a].type)) return true;
    }
    build->status = xir_type_selection_find(declarations, build->module->types, *declaration, arguments, *count,
        build->control, &selected);
    if (build->status != XR_XIR_OK) return false;
    if (!selected.row) return true;
    *declaration = selected.row->implementation;
    *first = build->roots->type_arguments;
    *count = selected.count;
    for (uint32_t a = 0; a < selected.count; ++a)
        if (!effect_check_type_argument(build, selected.arguments[a].type)) return false;
    return true;
}

static uint32_t effect_check_instance(EffectCheckBuild *build,
    uint32_t declaration, uint32_t first, uint32_t count) {
    EffectCheckedRoots *roots = build->roots;
    if (!count) return declaration;
    const XrXirTypes *types = effect_check_types_read(build);
    for (uint32_t a = 0; a < count; ++a)
        if (xr_xir_type_span(types, roots->type_argument[first + a])) return declaration;
    if (count != roots->function[declaration].generic_parameters) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return UINT32_MAX;
    }
    if (!effect_check_instance_index(build)) return UINT32_MAX;
    uint32_t mask = build->instance_index_capacity - 1;
    uint32_t at = effect_check_instance_hash(roots, declaration, first, count) & mask;
    while (build->instance_index[at]) {
        uint32_t index = build->instance_index[at] - 1;
        EffectCheckFunction row = roots->function[index];
        if (row.declaration == declaration && row.type_count == count &&
            !memcmp(roots->type_argument + row.type_first, roots->type_argument + first,
                (size_t)count * sizeof(*roots->type_argument))) return index;
        at = (at + 1) & mask;
    }
    EffectCheckFunction source = roots->function[declaration];
    uint32_t expressions = source.last - source.first + 1;
    if (expressions > UINT32_MAX - roots->nodes) {
        build->status = XR_XIR_OVERFLOW;
        return UINT32_MAX;
    }
    if (!effect_check_instance_storage(build, roots->nodes + expressions)) return UINT32_MAX;
    uint32_t index = roots->functions++;
    EffectCheckFunction row = source;
    row.first = roots->nodes;
    row.contents = row.first + source.contents - source.first;
    row.result_contents = row.first + source.result_contents - source.first;
    row.root = row.first + source.root - source.first;
    row.result = row.first + source.result - source.first;
    row.last = row.first + source.last - source.first;
    row.type_first = first;
    row.type_count = count;
    row.generic_parameters = 0;
    row.bits = row.requires = NULL;
    bool stored_contents = false;
    roots->function[index] = row;
    roots->function[index].bits = xir_compile_copy(build->memory, source.bits,
        (size_t)expressions * source.stride * sizeof(*source.bits), &build->status);
    if (!roots->function[index].bits) return UINT32_MAX;
    for (uint32_t n = 0; n < expressions; ++n) {
        EffectCheckNode node = roots->node[source.first + n];
        bool callable = xr_xir_held_signature(effect_check_types_read(build), node.type) != NULL;
        if ((n < source.values || node.contents_value || n == source.result - source.first) &&
            !effect_check_substitute(build, index, node.type, &node.type)) return UINT32_MAX;
        if (node.binding && !effect_check_substitute(build, index, node.payload, &node.payload)) return UINT32_MAX;
        node.function = index;
        if (!node.binding) {
            node.cell = xr_xir_type_is_cell(effect_check_types_read(build), node.type);
            node.payload = node.cell ? xr_xir_contents(effect_check_types_read(build), node.type) : XR_XIR_UNIT;
        }
        if (n < source.parameters) node.callable_input = xr_xir_held_signature(effect_check_types_read(build), node.type) != NULL;
        bool stored_callable = n < source.values && !callable &&
            xr_xir_held_signature(effect_check_types_read(build), node.type) != NULL;
        if (stored_callable) {
            node.erased = true;
            if (n < source.parameters) node.escaping = true;
        }
        node.dependencies = node.consumers = node.aliases = node.calls = node.last_call = node.bindings = node.elements = UINT32_MAX;
        node.captured_writes = UINT32_MAX;
        node.module_seeds = node.module_sets[0] = node.module_sets[1] = node.module_sets[2] = UINT32_MAX;
        if (node.suspend_reason != UINT32_MAX) node.suspend_reason = row.first + n;
        roots->node[row.first + n] = node;
        /* A function type that stands for T says itself whether a call waits. */
        if (stored_callable) effect_check_wait_type(roots, effect_check_types_read(build), row.first + n, node.type, UINT32_MAX);
        if (n < source.values && node.cell && xr_xir_held_signature(effect_check_types_read(build), node.payload) &&
            !xr_xir_held_signature(effect_check_types_read(build), roots->node[source.first + n].payload))
            stored_contents = true;
    }
    for (uint32_t n = 0; stored_contents && n < source.values; ++n)
        if (roots->node[row.first + n].cell &&
            !xr_xir_held_signature(effect_check_types_read(build), roots->node[source.first + n].payload))
            effect_check_wait_type(roots, effect_check_types_read(build), row.contents + n,
                roots->node[row.first + n].payload, UINT32_MAX);
    roots->node[row.result].wait = (uint8_t)effect_type_wait(effect_check_types_read(build), roots->node[row.result].type);
    roots->nodes += expressions;
    build->instance_index[at] = index + 1;
    if (!effect_check_instance_equations(build, index)) return UINT32_MAX;
    return index;
}

static bool effect_check_bind_calls(EffectCheckBuild *build, uint32_t function) {
    EffectCheckedRoots *roots = build->roots;
    EffectCheckFunction row = roots->function[function];
    for (uint32_t n = row.first; n <= row.last; ++n) {
        for (uint32_t c = roots->node[n].calls; c != UINT32_MAX; c = roots->call[c].next) {
            EffectCheckCall call = roots->call[c];
            uint32_t callee = roots->node[call.target].function, declaration = roots->function[callee].declaration;
            if (!effect_check_select(build, &declaration, &call.type_first, &call.type_count)) return false;
            roots->call[c].type_first = call.type_first;
            roots->call[c].type_count = call.type_count;
            uint32_t target = effect_check_instance(build, declaration, call.type_first, call.type_count);
            if (target == UINT32_MAX) return false;
            if (target == callee) continue;
            roots->call[c].target = call.target == roots->function[callee].root ? roots->function[target].root :
                call.target == roots->function[callee].result_contents ? roots->function[target].result_contents :
                roots->function[target].result;
        }
    }
    return true;
}

static XrXirStatus effect_check_dispatch_target(void *owner, const XirClassMethodTarget *target) {
    EffectCheckBuild *build = owner;
    EffectCheckedRoots *roots = build->roots;
    if (target->function >= roots->functions) return XR_XIR_BAD_STRUCTURE;
    if (roots->dispatch_targets == roots->dispatch_target_capacity) {
        XirClassMethodTarget *values = xir_compile_array_grow(build->memory, roots->dispatch_target,
            roots->dispatch_targets, sizeof(*values), &roots->dispatch_target_capacity, &build->status);
        if (!values) return build->status;
        roots->dispatch_target = values;
    }
    roots->dispatch_target[roots->dispatch_targets++] = *target;
    return XR_XIR_OK;
}

static uint32_t effect_check_dispatch_hash(XrXirType receiver, uint32_t slot) {
    return xr_hash_int((int64_t)(((uint64_t)(uint32_t)receiver << 32) | slot));
}

static bool effect_check_dispatch_index(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->dispatches < build->dispatch_index_capacity / 2) return true;
    uint64_t capacity = build->dispatch_index_capacity ? (uint64_t)build->dispatch_index_capacity * 2 : 32;
    if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(uint32_t)) {
        build->status = XR_XIR_OVERFLOW;
        return false;
    }
    uint32_t *index = xir_compile_calloc(build->memory, (size_t)capacity, sizeof(*index), &build->status);
    if (!index) return false;
    for (uint32_t d = 0; d < roots->dispatches; ++d) {
        EffectCheckDispatch row = roots->dispatch[d];
        uint32_t at = effect_check_dispatch_hash(row.receiver, row.slot) & ((uint32_t)capacity - 1);
        while (index[at]) at = (at + 1) & ((uint32_t)capacity - 1);
        index[at] = d + 1;
    }
    xr_compile_resources_free(build->dispatch_index);
    build->dispatch_index = index;
    build->dispatch_index_capacity = (uint32_t)capacity;
    return true;
}

/* Candidate identity is shared by every use of the same receiver and slot.
 * Linking consumes declaration headers and the recorded site arguments only. */
static uint32_t effect_check_dispatch(EffectCheckBuild *build, const EffectCheckPending *pending) {
    EffectCheckedRoots *roots = build->roots;
    if (!effect_check_dispatch_index(build)) return UINT32_MAX;
    uint32_t mask = build->dispatch_index_capacity - 1;
    uint32_t at = effect_check_dispatch_hash(pending->receiver_type, pending->selector) & mask;
    while (build->dispatch_index[at]) {
        uint32_t index = build->dispatch_index[at] - 1;
        EffectCheckDispatch row = roots->dispatch[index];
        if (row.receiver == pending->receiver_type && row.slot == pending->selector) return index;
        at = (at + 1) & mask;
    }
    if (roots->dispatches == roots->dispatch_capacity) {
        EffectCheckDispatch *values = xir_compile_array_grow(build->memory, roots->dispatch,
            roots->dispatches, sizeof(*values), &roots->dispatch_capacity, &build->status);
        if (!values) return UINT32_MAX;
        roots->dispatch = values;
    }
    uint32_t first = roots->dispatch_targets;
    XrXirModule module = *build->module;
    module.types = effect_check_types_read(build);
    build->status = xir_compile_class_method_index_prepare(build->memory, &module, &build->class_methods, build->control);
    if (build->status != XR_XIR_OK) return UINT32_MAX;
    build->status = xir_compile_class_method_candidates(&module, &build->class_methods, pending->receiver_type,
        pending->selector, effect_check_dispatch_target, build, build->control);
    if (build->status != XR_XIR_OK) return UINT32_MAX;
    uint32_t index = roots->dispatches++;
    roots->dispatch[index] = (EffectCheckDispatch){pending->receiver_type, pending->selector,
        first, roots->dispatch_targets - first};
    build->dispatch_index[at] = index + 1;
    return index;
}

/* DECLARED says that the call names something whose own declaration tells
 * whether it waits: an interface method, a method that TARGET overrides, or a
 * value with a written function type. */
static bool effect_check_link_target(EffectCheckBuild *build,
    const EffectCheckPending *pending, uint32_t target, uint8_t protocol, bool declared) {
    EffectCheckedRoots *roots = build->roots;
    if (target >= roots->functions || pending->argument_count > roots->function[target].parameters) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    EffectCheckCall call = {.target = roots->function[target].root,
        .first = pending->argument_first, .count = pending->argument_count,
        .instruction = pending->instruction, .protocol = protocol, .declared = declared,
        .type_first = pending->type_first, .type_count = pending->type_count};
    if (!effect_check_call_record(build, pending->node, call)) return false;
    if (pending->result != UINT32_MAX) {
        call.target = roots->function[target].result;
        if (!effect_check_call_record(build, pending->result, call)) return false;
    }
    return true;
}

static bool effect_check_link_requirement(EffectCheckBuild *build, EffectCheckPending *pending) {
    XrXirModule module = *build->module;
    module.types = effect_check_types_read(build);
    const XrXirInterfaceTable *table = module.types ? module.types->interfaces : NULL;
    if (!table || pending->selector >= table->count ||
        pending->member >= table->declarations[pending->selector].method_count) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    const XrXirInterfaceDeclaration *interface = &table->declarations[pending->selector];
    const XrXirInterfaceMethod *method = &interface->methods[pending->member];
    const XrXirTypeNode *signature = xr_xir_callable_signature(module.types, method->signature);
    if (!signature) {
        build->status = XR_XIR_BAD_TYPE;
        return false;
    }
    if (xr_xir_type_span(module.types, pending->receiver_type)) return true;
    uint32_t count = interface->parameter_count;
    if (pending->type_count < count) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    const XrXirType *types = count ? build->roots->type_argument + pending->type_first : NULL;
    for (uint32_t a = 0; a < pending->type_count; ++a)
        if (xr_xir_type_span(module.types, build->roots->type_argument[pending->type_first + a])) return true;
    XrXirProofContext context = {&module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    XrXirWitnessRequest request = {build->module, pending->receiver_type,
        {pending->selector, types, count}, pending->member};
    XrXirWitness witness = {0};
    if (pending->receiver_type == XR_XIR_I64 || pending->receiver_type == XR_XIR_STRING) {
        const EffectCheckedRoots *roots = build->roots;
        if (pending->selector != roots->stringable_interface || pending->member || pending->type_count) {
            build->status = XR_XIR_BAD_TYPE;
            return false;
        }
        witness.function = pending->receiver_type == XR_XIR_I64 ?
            roots->stringable_integer : roots->stringable_string;
    } else build->status = xir_compile_witness_resolve_controlled(build->memory, &context,
        &request, &witness, build->control);
    if (build->status != XR_XIR_OK) return false;
    if (witness.function >= build->roots->templates) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    EffectCheckPending applied = *pending;
    applied.type_first = build->roots->type_arguments;
    uint32_t own = method->own_parameter_count;
    if (own > UINT32_MAX - witness.argument_count || own != pending->type_count - count) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    applied.type_count = witness.argument_count + own;
    for (uint32_t a = 0; a < witness.argument_count; ++a)
        if (!effect_check_type_argument(build, witness.arguments[a])) return false;
    for (uint32_t a = 0; a < own; ++a) {
        XrXirType type = build->roots->type_argument[pending->type_first + count + a];
        if (!effect_check_type_argument(build, type)) return false;
    }
    pending->linked = effect_check_link_target(build, &applied, witness.function, 2, true);
    return pending->linked;
}

/* A call through a function value links a target once for the same captured
 * arguments, call arguments and type arguments. CALL names the captured ones and
 * REST those of the call until a row holds them all. */
static uint32_t effect_check_application_hash(const EffectCheckedRoots *roots, EffectCheckCall call,
    const uint32_t *rest, uint32_t rest_count) {
    uint32_t hash = xr_hash_int((int64_t)(((uint64_t)call.output << 32) | call.instruction));
    hash = xr_hash_int((int64_t)(((uint64_t)hash << 32) | call.target));
    for (uint32_t p = 0; p < call.count; ++p)
        hash = xr_hash_int((int64_t)(((uint64_t)hash << 32) | roots->argument[call.first + p]));
    for (uint32_t p = 0; p < rest_count; ++p)
        hash = xr_hash_int((int64_t)(((uint64_t)hash << 32) | rest[p]));
    for (uint32_t p = 0; p < call.type_count; ++p)
        hash = xr_hash_int((int64_t)(((uint64_t)hash << 32) | (uint32_t)roots->type_argument[call.type_first + p]));
    return hash;
}

static bool effect_check_application_equal(const EffectCheckedRoots *roots, EffectCheckCall call,
    EffectCheckCall prefix, const uint32_t *rest, uint32_t rest_count) {
    if (call.output != prefix.output || call.instruction != prefix.instruction || call.target != prefix.target ||
        call.count != (uint64_t)prefix.count + rest_count || call.type_count != prefix.type_count) return false;
    for (uint32_t p = 0; p < call.type_count; ++p)
        if (roots->type_argument[call.type_first + p] != roots->type_argument[prefix.type_first + p]) return false;
    for (uint32_t p = 0; p < call.count; ++p)
        if (roots->argument[call.first + p] !=
            (p < prefix.count ? roots->argument[prefix.first + p] : rest[p - prefix.count])) return false;
    return true;
}

/* The result of a call has a row of its own next to the one of its execution. */
static bool effect_check_application_row(const EffectCheckedRoots *roots, uint32_t c) {
    uint32_t output = roots->call[c].output;
    return roots->call[c].application && output == roots->function[roots->node[output].function].root;
}

/* All calls of a function share one list, and a site can have many targets. The
 * index finds the row of one target without a walk over those of every site. */
static bool effect_check_application_index(EffectCheckBuild *build) {
    const EffectCheckedRoots *roots = build->roots;
    if (build->applications < build->application_index_capacity / 2) return true;
    uint32_t applications = 0;
    for (uint32_t c = 0; c < roots->calls; ++c) applications += effect_check_application_row(roots, c);
    uint64_t capacity = 32;
    while (capacity / 4 < applications) capacity *= 2;
    if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(uint32_t)) {
        build->status = XR_XIR_OVERFLOW;
        return false;
    }
    uint32_t *index = xir_compile_calloc(build->memory, (size_t)capacity, sizeof(*index), &build->status);
    if (!index) return false;
    for (uint32_t c = 0; c < roots->calls; ++c) {
        if (!effect_check_application_row(roots, c)) continue;
        uint32_t at = effect_check_application_hash(roots, roots->call[c], NULL, 0) & ((uint32_t)capacity - 1);
        while (index[at]) at = (at + 1) & ((uint32_t)capacity - 1);
        index[at] = c + 1;
    }
    xr_compile_resources_free(build->application_index);
    build->application_index = index;
    build->application_index_capacity = (uint32_t)capacity;
    build->applications = applications;
    return true;
}

/* SLOT receives the place of the row, or the free one where it belongs. */
static bool effect_check_application(EffectCheckBuild *build, const EffectCheckPending *pending,
    EffectCheckCall reference, uint32_t *slot) {
    const EffectCheckedRoots *roots = build->roots;
    if (!effect_check_application_index(build)) return false;
    const uint32_t *rest = pending->argument_count ? roots->argument + pending->argument_first : NULL;
    reference.output = pending->node;
    reference.instruction = pending->instruction;
    uint32_t mask = build->application_index_capacity - 1;
    uint32_t at = effect_check_application_hash(roots, reference, rest, pending->argument_count) & mask;
    while (effect_check_poll(build) && build->application_index[at] &&
        !effect_check_application_equal(roots, roots->call[build->application_index[at] - 1],
            reference, rest, pending->argument_count)) at = (at + 1) & mask;
    *slot = at;
    return build->status == XR_XIR_OK;
}

static bool effect_check_link_application(EffectCheckBuild *build,
    const EffectCheckPending *pending, EffectCheckCall reference) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t target = roots->node[reference.target].function;
    uint64_t count = (uint64_t)reference.count + pending->argument_count;
    if (count != roots->function[target].parameters) {
        build->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    uint32_t slot = 0;
    if (!effect_check_application(build, pending, reference, &slot)) return false;
    if (build->application_index[slot]) return true;
    uint32_t first = roots->arguments;
    for (uint32_t p = 0; p < reference.count; ++p) {
        uint32_t argument = roots->argument[reference.first + p];
        if (!effect_check_argument(build, argument)) return false;
    }
    for (uint32_t p = 0; p < pending->argument_count; ++p) {
        uint32_t argument = roots->argument[pending->argument_first + p];
        if (!effect_check_argument(build, argument)) return false;
    }
    EffectCheckPending applied = *pending;
    applied.argument_first = first;
    applied.argument_count = (uint32_t)count;
    applied.type_first = reference.type_first;
    applied.type_count = reference.type_count;
    uint32_t call = roots->calls;
    /* The function value says how long the call takes. Only a method that is
     * called by its class may leave that to the callback it is given here. */
    const bool open = xr_xir_callable_callback_open(effect_check_types_read(build), pending->receiver_type);
    if (!effect_check_link_target(build, &applied, target, 2, reference.declared || !open)) return false;
    for (uint32_t c = call; c < roots->calls; ++c) roots->call[c].application = true;
    build->application_index[slot] = call + 1;
    ++build->applications;
    return true;
}

static bool effect_check_binding(EffectCheckBuild *build, uint32_t target, uint32_t source) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->bindings == roots->binding_capacity) {
        EffectCheckBinding *values = xir_compile_array_grow(build->memory, roots->binding,
            roots->bindings, sizeof(*values), &roots->binding_capacity, &build->status);
        if (!values) return false;
        roots->binding = values;
    }
    uint32_t index = roots->bindings++;
    roots->binding[index] = (EffectCheckBinding){source, roots->node[target].bindings};
    roots->node[target].bindings = index;
    return effect_check_dependency(build, source, target);
}

/* NODE also stands for whatever the closure that WRITE names leaves in its
 * variable. */
static bool effect_check_add_captured_write(EffectCheckBuild *build, uint32_t node, EffectCheckCapturedWrite write) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t w = roots->node[node].captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        if (roots->captured_write[w].source == write.source && roots->captured_write[w].call == write.call) return true;
    if (roots->captured_writes == roots->captured_write_capacity) {
        EffectCheckCapturedWrite *values = xir_compile_array_grow(build->memory, roots->captured_write,
            roots->captured_writes, sizeof(*values), &roots->captured_write_capacity, &build->status);
        if (!values) return false;
        roots->captured_write = values;
    }
    uint32_t index = roots->captured_writes++;
    write.next = roots->node[node].captured_writes;
    roots->captured_write[index] = write;
    roots->node[node].captured_writes = index;
    if (!effect_check_dependency(build, write.source, node)) return false;
    /* The closure may store another function that it captured. */
    EffectCheckCall call = roots->call[write.call];
    for (uint32_t p = 0; p < call.count; ++p) {
        uint32_t argument = roots->argument[call.first + p];
        if (roots->node[argument].cell) argument = effect_check_actual_contents(roots, argument);
        if (argument != node && !effect_check_dependency(build, argument, node)) return false;
    }
    return true;
}

/* The variable CAPTURED holds whatever the closure that CALL builds leaves in
 * CONTENTS, its name for the variable. */
static bool effect_check_captured_write(EffectCheckBuild *build, uint32_t captured, uint32_t contents,
    uint32_t call) {
    const EffectCheckedRoots *roots = build->roots;
    const XrXirTypes *types = effect_check_types_read(build);
    const EffectCheckFunction *row = &roots->function[roots->node[captured].function];
    XrXirType held = roots->node[row->first + captured - row->contents].payload;
    if (!xr_xir_type_holds_function(types, held)) return true;
    return effect_check_add_captured_write(build, captured, (EffectCheckCapturedWrite){.source=contents, .call=call});
}

static bool effect_check_capture_bindings(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t c = 0; c < roots->calls; ++c) {
        EffectCheckCall call = roots->call[c];
        if (call.protocol != 1) continue;
        /* Both authenticated capture prefixes preserve the actual Cell
         * identity and the union of its writes throughout its lifetime. */
        EffectCheckFunction callee = roots->function[roots->node[call.target].function];
        for (uint32_t p = 0; p < call.count; ++p) {
            uint32_t source = roots->argument[call.first + p], target = callee.first + p;
            if (!effect_check_binding(build, target, source)) return false;
            if (!roots->node[target].cell_parameter) continue;
            EffectCheckFunction caller = roots->function[roots->node[source].function];
            uint32_t contents = callee.contents + p, captured = caller.contents + source - caller.first;
            if (!effect_check_binding(build, contents, captured)) return false;
            /* The fields of a captured Tuple change through every holder. */
            if (effect_check_tuple(effect_check_types_read(build), roots->node[target].payload))
                roots->node[contents].callable_opaque = roots->node[captured].callable_opaque = true;
            if (!effect_check_captured_write(build, captured, contents, c)) return false;
        }
    }
    return true;
}

typedef struct EffectCheckResolve {
    EffectCheckBuild *build;
    EffectCheckPending *pending;
    bool foreign, found;
} EffectCheckResolve;

static XrXirStatus effect_check_resolved_capture(void *context, const XirExecutionSite *site) {
    EffectCheckResolve *resolve = context;
    EffectCheckedRoots *roots = resolve->build->roots;
    if (site->reference >= roots->calls) return XR_XIR_BAD_STRUCTURE;
    EffectCheckCall reference = roots->call[site->reference];
    resolve->found = true;
    if (reference.count && roots->node[reference.output].function != resolve->pending->function) {
        resolve->foreign = true;
        return XR_XIR_OK;
    }
    return effect_check_link_application(resolve->build, resolve->pending, reference) ?
        XR_XIR_OK : resolve->build->status;
}

static bool effect_check_link_higher_order(EffectCheckBuild *build, EffectCheckPending *pending) {
    XirExecutionSite site = {0};
    uint32_t index = (uint32_t)(pending - build->roots->pending);
    build->status = xir_execution_site(build->roots, XIR_EXECUTION_PENDING, index, &site);
    if (build->status != XR_XIR_OK) return false;
    EffectCheckResolve resolve = {.build = build, .pending = pending};
    bool complete = false;
    uint32_t remainder = 0;
    build->status = xir_execution_resolve_site(build->roots, &site, XIR_EXECUTION_CURRENT_ENVIRONMENT,
        effect_check_resolved_capture, &resolve, &complete, &remainder);
    if (build->status != XR_XIR_OK) return false;
    pending->remainder = remainder | (resolve.foreign ? XIR_EXECUTION_REMAINDER_PARAMETER : 0);
    pending->linked = complete && !resolve.foreign;
    pending->absent = complete && !resolve.found;
    return true;
}

static XrXirStatus effect_check_precise_capture(void *context, const XirExecutionSite *site) {
    EffectCheckResolve *resolve = context;
    EffectCheckedRoots *roots = resolve->build->roots;
    if (site->reference >= roots->calls) return XR_XIR_BAD_STRUCTURE;
    EffectCheckCall reference = roots->call[site->reference];
    if (reference.count && roots->node[reference.output].function != resolve->pending->function) {
        resolve->foreign = true;
        return XR_XIR_OK;
    }
    uint32_t slot = 0;
    if (!effect_check_application(resolve->build, resolve->pending, reference, &slot)) return resolve->build->status;
    if (!resolve->build->application_index[slot]) return XR_XIR_UNRESOLVED;
    uint32_t call = resolve->build->application_index[slot] - 1;
    roots->call[call].fixed_effects = false;
    if (resolve->pending->result != UINT32_MAX && call + 1 < roots->calls &&
        roots->call[call + 1].output == resolve->pending->result) roots->call[call + 1].fixed_effects = false;
    return XR_XIR_OK;
}

/* Physical candidates were linked before HIR consumed the graph. Precision is
 * selected only afterward, without changing the actual execution relation. */
static XrXirStatus effect_check_effect_projection(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t p = 0; p < roots->pending_count; ++p) {
        if (!effect_check_poll(build)) return build->status;
        if (roots->pending[p].kind == EFFECT_CHECK_HIGHER_ORDER) {
            EffectCheckNode *node = &roots->node[roots->pending[p].node];
            node->access_denied = node->access_seed;
        }
    }
    /* Only the targets that a value can still reach contribute their effects. */
    for (uint32_t c = 0; c < roots->calls; ++c) {
        if (!effect_check_poll(build)) return build->status;
        if (roots->call[c].application) roots->call[c].fixed_effects = true;
    }
    for (uint32_t p = 0; p < roots->pending_count; ++p) {
        if (!effect_check_poll(build)) return build->status;
        EffectCheckPending *pending = &roots->pending[p];
        if (pending->kind != EFFECT_CHECK_HIGHER_ORDER) continue;
        XirExecutionSite site = {0};
        build->status = xir_execution_site(roots, XIR_EXECUTION_PENDING, p, &site);
        if (build->status != XR_XIR_OK) return build->status;
        EffectCheckResolve resolve = {.build = build, .pending = pending};
        bool complete = false;
        uint32_t remainder = 0;
        build->status = xir_execution_resolve_effect_site(roots, &site,
            effect_check_precise_capture, &resolve, &complete, &remainder);
        if (build->status != XR_XIR_OK) return build->status;
        if (!complete || resolve.foreign) roots->node[pending->node].access_denied |= EFFECT_ACCESS_UNKNOWN;
        bool opaque = !complete && (remainder & XIR_EXECUTION_REMAINDER_OPAQUE);
        pending->opaque_effects = opaque;
        EffectCheckAlias *receiver = &roots->alias[pending->receiver_alias];
        receiver->callable_origin = !pending->linked || opaque;
        receiver->module_transfer = !complete && receiver->callable_origin ? EFFECT_MODULE_TRANSFER_EXECUTE : 0;
    }
    return XR_XIR_OK;
}

static bool effect_check_link_tuple(EffectCheckBuild *build, EffectCheckPending *pending,
    uint32_t *visited, uint32_t *stack, uint32_t generation) {
    EffectCheckedRoots *roots = build->roots;
    uint32_t depth = 0;
    bool complete = true, found = false;
    stack[depth++] = pending->receiver;
    visited[pending->receiver] = generation;
    while (depth) {
        if (!effect_check_poll(build)) return false;
        uint32_t node = stack[--depth];
        const EffectCheckNode *row = &roots->node[node];
        if (row->tuple) {
            bool field = false;
            for (uint32_t e = row->elements; e != UINT32_MAX; e = roots->element[e].next) {
                EffectCheckElement element = roots->element[e];
                if (element.field != pending->selector) continue;
                if (!effect_check_alias(build, pending->node, element.source)) return false;
                field = found = true;
            }
            if (!field) { build->status = XR_XIR_BAD_STRUCTURE; return false; }
            continue;
        }
        if (row->aliases == UINT32_MAX || row->callable_opaque) complete = false;
        for (uint32_t a = row->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
            if (!roots->alias[a].suspension) continue;
            uint32_t source = roots->alias[a].source;
            if (visited[source] == generation) continue;
            visited[source] = generation;
            XR_DCHECK(depth < roots->nodes, "Each tuple origin is queued once");
            stack[depth++] = source;
        }
    }
    if (!complete || !found) roots->node[pending->node].callable_opaque = true;
    pending->linked = true;
    return true;
}

/* The receiver says whether the call waits: what its callback parameters do is
 * settled in its type. What else its targets do comes with it unless the call
 * has a row for each of them. */
static bool effect_check_receiver_alias(EffectCheckBuild *build, EffectCheckPending *pending) {
    if (!effect_check_alias(build, pending->node, pending->receiver)) return false;
    const XrXirTypes *types = effect_check_types_read(build);
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, pending->receiver_type);
    pending->receiver_only = signature != NULL;
    for (uint32_t p = 0; signature && p < signature->parameter_count; ++p)
        if (xr_xir_held_signature(types, signature->parameters[p].type)) pending->receiver_only = false;
    EffectCheckedRoots *roots = build->roots;
    pending->receiver_alias = roots->node[pending->node].aliases;
    EffectCheckAlias *alias = &roots->alias[pending->receiver_alias];
    alias->instruction = pending->instruction;
    alias->suspension = true;
    alias->callable_origin = !pending->linked;
    alias->module_transfer = 0;
    return true;
}

static XrXirStatus effect_check_link(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    bool higher_order = false;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        if (!effect_check_bind_calls(build, f)) return build->status;
        EffectCheckFunction function = roots->function[f];
        for (uint32_t p = 0; p < function.pending_count; ++p) {
            if (!effect_check_poll(build)) return build->status;
            EffectCheckPending *pending = &roots->pending[function.pending_first + p];
            if (pending->kind == EFFECT_CHECK_HIGHER_ORDER || pending->kind == EFFECT_CHECK_TUPLE_FIELD) {
                higher_order = true;
                continue;
            }
            if (pending->kind == EFFECT_CHECK_REQUIREMENT) {
                if (!effect_check_link_requirement(build, pending))
                    return effect_check_failure_site(build,f,pending->instruction,build->status);
                continue;
            }
            /* The method that the call names says how long a call takes, and an
             * override keeps to that. A library does not know the overrides, so
             * what else they do stays open. */
            if (!effect_check_link_target(build, pending, pending->selector, 1, false))
                return effect_check_failure_site(build, f, pending->instruction, build->status);
            if (build->module->linkage_kind != XR_XIR_PROGRAM) {
                roots->node[pending->node].callable_opaque = true;
                roots->node[pending->node].open_dispatch = true;
                continue;
            }
            uint32_t index = effect_check_dispatch(build, pending);
            if (index == UINT32_MAX) return effect_check_failure_site(build,f,pending->instruction,build->status);
            EffectCheckDispatch row = roots->dispatch[index];
            for (uint32_t t = 0; t < row.count; ++t) {
                uint32_t target = roots->dispatch_target[row.first + t].function;
                if (target != pending->selector && !effect_check_link_target(build, pending, target, 1, true))
                    return effect_check_failure_site(build,f,pending->instruction,build->status);
            }
            pending->linked = true;
        }
        if (!effect_check_bind_calls(build, f)) return build->status;
    }
    uint32_t *visited = NULL, *stack = NULL;
    if (!effect_check_capture_bindings(build)) return build->status;
    if (higher_order) {
        visited = xir_compile_calloc(build->memory, roots->nodes, sizeof(*visited), &build->status);
        stack = xir_compile_alloc(build->memory, (size_t)roots->nodes * sizeof(*stack), &build->status);
        if (!visited || !stack) goto done;
        for (uint32_t p = 0; p < roots->pending_count; ++p)
            if (roots->pending[p].kind == EFFECT_CHECK_TUPLE_FIELD &&
                !effect_check_link_tuple(build, &roots->pending[p], visited, stack, p + 1)) {
                effect_check_failure_site(build,roots->pending[p].function,
                    roots->pending[p].instruction,build->status);goto done;
            }
        for (uint32_t p = 0; p < roots->pending_count; ++p)
            if (roots->pending[p].kind == EFFECT_CHECK_HIGHER_ORDER &&
                (!effect_check_link_higher_order(build, &roots->pending[p]) ||
                 !effect_check_receiver_alias(build, &roots->pending[p]))) {
                effect_check_failure_site(build,roots->pending[p].function,
                    roots->pending[p].instruction,build->status);goto done;
            }
    }
done:
    xr_compile_resources_free(visited);
    xr_compile_resources_free(stack);
    return build->status;
}

#include "xxir_effect_equations.inc.c"
#include "xxir_effect_components.inc.c"

/* Scanning exports numeric module equations. Typed dispatch applications own
 * their pool so an imported interface never borrows the scanning arena. */
static XrXirStatus effect_checked_roots_collect(const XrXirCompileContext *memory,
    XirEffectInput input, const XrXirRootRefiner *refiner, EffectCheckedRoots **output,
    bool prepare_storage,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module = input.module;
    XrCompileRequestControl *control = input.control;
    if (!xir_compile_context_valid(memory) || !module || !module->functions || !module->function_count ||
        !output || *output) return XR_XIR_BAD_STRUCTURE;
    EffectCheckBuild build = {.memory = memory, .module = module, .construction = input.construction,
        .control = control, .refiner = refiner, .diagnostic_module=module,.diagnostic=diagnostic};
    build.status = effect_check_allocate(&build);
    if (build.status == XR_XIR_OK && prepare_storage)
        build.status = xir_storage_flow_new(memory, module, build.roots, control, &build.roots->storage);
    if (build.status == XR_XIR_OK) build.status = effect_check_collect(&build);
    if (build.status == XR_XIR_OK && build.roots->storage)
        build.status = xir_storage_flow_finish_local(build.roots->storage);
    if (build.status == XR_XIR_OK && build.roots->storage)
        build.status = xir_execution_refresh_storage(build.roots);
    if (build.status == XR_XIR_OK) build.status = effect_check_builtin_interfaces(&build);
    if (build.status == XR_XIR_OK && (build.roots->pending_count || build.roots->type_arguments))
        effect_check_types(&build);
    if (build.status == XR_XIR_OK && build.roots->terms)
        build.status = effect_terms_retire(memory, build.roots->terms, true);
    if (build.status != XR_XIR_OK) {
        effect_checked_roots_free(build.roots);
        return build.status;
    }
    *output = build.roots;
    return XR_XIR_OK;
}

/* Linking consumes the exported owner even on failure. Only declaration
 * headers are visible here; recursive closure never rescans instruction arrays. */
static XrXirStatus effect_checked_roots_link_take(const XrXirCompileContext *memory,
    const XrXirModule *program, XrCompileRequestControl *control,
    EffectCheckedRoots **interfaces, EffectCheckedRoots **output, bool close,
    const XrXirRootRefiner *refiner,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(memory) || !program || !program->functions || !interfaces ||
        !*interfaces || !output || *output || interfaces == output ||
        (*interfaces)->resources != memory->resources ||
        (*interfaces)->templates != program->function_count) return XR_XIR_BAD_STRUCTURE;
    EffectCheckedRoots *roots = *interfaces;
    *interfaces = NULL;
    if (roots->terms) roots->terms->remaining = memory;
    EffectCheckBuild build = {.memory = memory, .roots = roots, .control = control, .refiner = refiner,
        .diagnostic_module=program,.diagnostic=diagnostic};
    XrXirFunction *headers = xir_compile_copy(memory, program->functions,
        (size_t)program->function_count * sizeof(*headers), &build.status);
    XrXirModule declarations = *program;
    declarations.functions = headers;
    build.module = &declarations;
    if (headers) for (uint32_t f = 0; f < program->function_count; ++f) {
        headers[f].instructions = NULL;
        headers[f].instruction_count = 0;
        headers[f].blocks = NULL;
        headers[f].block_count = 0;
        headers[f].operands = NULL;
        headers[f].operand_count = 0;
    }
    if (build.status == XR_XIR_OK) build.status = effect_check_link(&build);
    if (build.status == XR_XIR_OK && roots->storage) {
        bool changed = true, final = false;
        while (changed && build.status == XR_XIR_OK) {
            uint32_t nodes = roots->storage_origins.nodes, edges = roots->storage_origins.count;
            build.status = xir_storage_flow_link(roots->storage, roots, &changed);
            bool ready = true;
            if (build.status == XR_XIR_OK && refiner && refiner->points)
                build.status = refiner->points(refiner->context, roots, roots->storage, final, &ready);
            if (build.status == XR_XIR_OK) build.status = xir_execution_refresh_storage(roots);
            if (build.status != XR_XIR_OK) break;
            uint32_t calls = roots->calls;
            bool absent_changed = false;
            for (uint32_t p = 0; p < roots->pending_count && build.status == XR_XIR_OK; ++p) {
                EffectCheckPending *pending = &roots->pending[p];
                if (pending->kind != EFFECT_CHECK_HIGHER_ORDER) continue;
                const bool absent = pending->absent;
                if (!effect_check_link_higher_order(&build, pending))
                    effect_check_failure_site(&build, pending->function, pending->instruction, build.status);
                absent_changed |= absent != pending->absent;
            }
            if (build.status != XR_XIR_OK) break;
            bool content_changed = calls != roots->calls || edges != roots->storage_origins.count;
            bool origins_changed = content_changed || absent_changed || nodes != roots->storage_origins.nodes;
            if (final && content_changed) build.status = XR_XIR_UNRESOLVED;
            if (!ready && !changed && !origins_changed) build.status = XR_XIR_UNRESOLVED;
            changed |= (!final && origins_changed) || !ready;
            if (!changed && !final && refiner && refiner->points) {final = true; changed = true;}
        }
        if (build.status == XR_XIR_OK && final) {
            XirStorageFlowView storage = {0};
            build.status = xir_storage_flow_seal(roots->storage, &storage);
            if (build.status == XR_XIR_OK) build.status = xir_execution_refresh_storage(roots);
        }
    }
    if (build.status == XR_XIR_OK && close) build.status = effect_check_effect_projection(&build);
    if (build.status == XR_XIR_OK && close) build.status = effect_check_cell_roles(&build);
    if (build.status == XR_XIR_OK && close) build.status = effect_check_close(&build);
    if (build.status == XR_XIR_OK && roots->terms)
        build.status = effect_terms_retire(memory, roots->terms, true);
    xr_compile_resources_free(headers);
    if (build.status == XR_XIR_OK) {
        roots->dispatch_index = build.dispatch_index;
        roots->dispatch_index_capacity = build.dispatch_index_capacity;
    } else xr_compile_resources_free(build.dispatch_index);
    xr_compile_resources_free(build.application_index);
    xr_compile_resources_free(build.instance_index);
    xir_compile_class_method_index_free(&build.class_methods);
    if (build.status != XR_XIR_OK) {
        effect_checked_roots_free(roots);
        return build.status;
    }
    *output = roots;
    return XR_XIR_OK;
}

static XrXirStatus effect_checked_roots_build(const XrXirCompileContext *memory,
    XirEffectInput input, const XrXirRootRefiner *refiner, EffectCheckedRoots **output, bool close,
    XrXirDiagnostic *diagnostic) {
    if (!output || *output) return XR_XIR_BAD_STRUCTURE;
    EffectCheckedRoots *interfaces = NULL;
    XrXirStatus status = effect_checked_roots_collect(memory, input, refiner, &interfaces, !close,diagnostic);
    if (status == XR_XIR_OK)
        status = effect_checked_roots_link_take(memory, input.module, input.control, &interfaces, output, close, refiner,diagnostic);
    effect_checked_roots_free(interfaces);
    return status;
}

#endif // XXIR_EFFECT_CHECK_IMPLEMENTATION
