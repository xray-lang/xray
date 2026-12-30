/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower.c - Scalar Cell promotion and source-backed SSA lowering
 *
 * KEY CONCEPT:
 *   Only nonescaping scalar Cells become SSA state. Liveness chooses block
 *   parameters, and each original edge receives its own ordered arguments.
 */
#include "xlir_lower.h"
#include "../xir/xxir_test_failure.h"
#include "xlir_builder.h"
#include "xlir_internal.h"
#include "xlir_scope_error.h"
#include "xlir_block_join.h"
#include "xlir_owner_elide.h"
#include "xlir_array_hold.h"
#include "xlir_value_number.h"
#include "xlir_part.h"
#include "xlir_inline.h"
#include "xlir_array.h"
#include "xlir_cell.h"
#include "xlir_pod.h"
#include "../xir/xxir_overflow.h"
#include "../xir/xxir_source_query.h"
#include "../xir/xxir_source_builtin.h"
#include "../shared/xr_core_intrinsic.h"
#include "../xir/xxir_generic.h"
#include "../xir/xxir_intrinsic.h"
#include "../types/xty_pool.h"
#include "../types/xty_data_union.h"
#include "../types/xty_json_domain.h"
#include "../xir/xxir_implementation_verify.h"
#include "../xir/xxir_defaults_internal.h"
#include "../types/xty_description.h"
#include "../xir/xxir_constraint_proof.h"
#include "../xir/xxir_class_cycles.h"
#include "../xir/xxir_class_method_internal.h"
#include "../types/xcompile_memory.h"
#include "../xir/xxir_effect_contract_internal.h"
#include "../xir/xxir_local_errors.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "../xir/xxir_map.h"
#include "../xir/xxir_operand_roles.h"
#include "../xir/xxir_place_loans.h"
#include "../xir/xxir_parallel_auth.h"
#include "shared/xr_atomic_order.h"
#include "../xir/xxir_closure_placement.h"
#include "../xir/xxir_instruction_flow.h"
#include "../xir/xxir_effect_module_export_internal.h"
#include "../xir/xxir_call_requirements.h"
#include "../xir/xxir_native_callable.h"
#include "../xir/xxir_view_types_internal.h"
#include "../xir/xxir_view_roots_internal.h"
#include "../xir/xxir_construction_internal.h"
#include "../xir/xxir_target.h"
#include "../xir/xxir_task_local_type.h"
#include "../types/xty_task_result.h"
#include "../base/xchecks.h"
#include "../base/xhash.h"
#include "../base/xmalloc.h"
#include "../base/xplatform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LowerRecordFrame LowerRecordFrame;
typedef struct LowerTypeCycle LowerTypeCycle;
typedef struct LowerByteLength {
    uint32_t consumer, receiver;
    uint32_t release; /* One plus the release of the receiver that waits for this read. */
    uint8_t uses;
    bool omit;
    bool ends; /* The root that has no storage took the receiver, so this read ends it. */
} LowerByteLength;
typedef struct LowerOptionalErrorBlock {
    uint32_t predecessor;
    bool join;
} LowerOptionalErrorBlock;
/* A join can have a closed set of nominal members absent from every source
 * signature. Only the LIR receiver owns these additional canonical sets. */
typedef struct LowerCatchUnion {
    XrXirTypeNode node;
    XrLirType physical;
} LowerCatchUnion;

typedef struct LowerCatchPlan {
    XrXirType *types;
    XrXirInstruction *branches;
    uint32_t *predecessors;
    XrXirType *remainders;
} LowerCatchPlan;
typedef struct LowerClassCall {
    uint32_t callee, receiver;
    const uint32_t *overrides;
    uint32_t override_count, dispatch;
} LowerClassCall;

typedef struct LowerClassFamily {
    uint32_t slot;
    XrXirType receiver;
    LowerClassCall call;
} LowerClassFamily;

typedef struct LowerClassCallPlan {
    LowerClassCall *calls;
    bool planned;
} LowerClassCallPlan;

/* Cache the reporting shape of each constructed error type. Plain errors
 * contain scalar or String fields. Structured errors also hold Arrays,
 * structs, enums and plain objects. A union uses only reportable members. */
typedef enum LowerErrorKind {
    LOWER_ERROR_UNKNOWN, LOWER_ERROR_PLAIN, LOWER_ERROR_OTHER, LOWER_ERROR_FIELD,
    LOWER_ERROR_STRUCTURED, LOWER_ERROR_UNION,
} LowerErrorKind;
/* What the questions about errors keep of a type. */
typedef struct LowerErrorPart {
    uint32_t question; /* The last one that met it. */
    bool named; /* The parts of a struct inside an error have their names. */
} LowerErrorPart;

/* One closure fact that a trial adds. */
typedef struct LowerClosureMark {
    uint32_t function, value;
    uint8_t fact;
} LowerClosureMark;
/* What an operation of a channel answers when its messages are in Arrays, and
 * the helper that makes the declared answer of it. */
typedef struct LowerChannelAnswer {
    XrLirType carried;
    XrLirFunction helper;
} LowerChannelAnswer;
typedef struct LowerSettled LowerSettled;
/* What stands for a Checked function: what callers name, the consuming twin,
 * or the body of a function whose closures capture what a caller lent. */
typedef enum LowerForm { LOWER_ENTRY, LOWER_CONSUMING, LOWER_BODY } LowerForm;
enum {
    LOWER_ACTIVE = 1, LOWER_LOCAL_VISIT = 2, LOWER_TASK_WORKER = 4, LOWER_ADOPTS = 8,
    LOWER_HAS_CONTROL = 16, LOWER_MAY_SUSPEND = 32, LOWER_CONDITIONAL = 64, LOWER_TEST_DEADLINE = 128
};
typedef struct Lower {
    const XrLirLowerRequest *request;
    XirViewRootResolver *pointer_roots;
    const XrXirModule *source;
    LowerSettled *settled; /* what the source is read from when it lends places */
    XrLirModule *module;
    XrLirType *constructed_types;
    XrLirType *constructed_cells; /* By the type of the contents. */
    XrLirType plain_cells[XR_XIR_CONSTRUCTED_TYPE_BASE];
    XrLirType *box_types; /* By what a captured variable holds: its object, then the Cell of that object. */
    uint8_t *error_types; /* LowerErrorKind per constructed type */
    LowerErrorPart *error_parts; /* One for each constructed type after the first, which counts the questions. */
    LowerTypeCycle *type_cycles;
    uint32_t type_visits, declaring_cycle; /* The cycle whose types are getting their names. */
    LowerRecordFrame *constructed_frames;
    uint32_t constructed_depth;
    LowerCatchUnion *catch_unions;
    uint32_t catch_union_count, catch_union_capacity;
    XrXirClassCycles *class_cycles;
    XirClassMethodIndex class_methods;
    LowerClassCallPlan *class_calls;
    LowerClassFamily *class_families;
    size_t class_family_count, class_family_capacity;
    bool allow_class_calls;
    XrXirType *class_types;
    XrLirType *closure_types;
    uint32_t **direct_refs;
    uint8_t **closures; /* Per Checked function and value: LOWER_CLOSURE_* facts. */
    struct LowerErrorAdapter *error_adapters;
    XrXirType **argument_bounds; /* By function and instruction. Unit is none. */
    uint32_t error_adapter_count, error_adapter_capacity;
    LowerClosureMark *closure_marks; /* What the current trial takes back if it fails. */
    uint32_t closure_mark_count, closure_mark_capacity;
    bool closure_trial, closure_refused; /* A refusal ends the trial and is not reported. */
    LowerByteLength **byte_lengths;
    LowerOptionalErrorBlock **optional_errors;
    LowerCatchPlan *catch_errors;
    XrLirType owned_i64_cell, owned_map_cell, json_scalar, buffer_storage, buffer_pointer, readonly_pointer;
    XrLirFunction *functions;
    XrLirFunction *bodies; /* Per Checked function: where its body is, unless its entry has it. */
    /* A separate entry can take owners of parameters the original entry borrows. */
    XrLirFunction *consuming;
    LowerChannelAnswer *channel_answers; /* By the type that a channel operation answers. */
    /* What a task or an Iterator runs for a function whose arguments, result or
     * error travel in an Array. */
    XrLirFunction *task_workers;
    XirIteratorPlan iterators;
    uint8_t **consumed;
    uint8_t *formal_states; /* Packed rows for the direct entries that can have a twin. */
    XrLirFunction *nullable_equal; /* Indexed by the checked nullable type's constructed ordinal. */
    XrLirFunction library_call;
    XrLirFunction overflow_check;
    XrLirLibraryEntry library;
    uint8_t *function_flags;
    uint32_t *queue, queued;
    uint32_t function, block, instruction;
    XrLirStatus status;
    XrLirLowerFailure *failure;
    uint32_t *module_order, *initializer_owner;
    XrLirType *initializer_errors;
    uint8_t *active_modules;
    uint32_t initialization_count;
    XrLirStateLayout state_layout;
    uint32_t *state_slots, *slot_places;
    uint8_t *state_required;
    bool arrays, views, displays, string_appends, ranges, scalar_bindings, maps;
    bool lossy_utf8;
} Lower;

typedef struct LowerViewCleanup {
    XrLirCleanupInsertion insertion;
    uint32_t owner;
} LowerViewCleanup;
typedef struct LowerViewStore {
    XrLirValue value;
    size_t next;
} LowerViewStore;
typedef struct LowerViews {
    LowerViewCleanup *cleanups;
    LowerViewStore *stores;
    size_t *heads;
    size_t cleanup_count, cleanup_capacity, store_count, store_capacity;
} LowerViews;

/* An exclusive view of a promoted binding. */
typedef struct LowerViewLoan {
    uint32_t borrow, binding; /* the values of the first view and of the binding */
    XrLirValue cell;
    bool refused; /* the binding stays in a Cell */
} LowerViewLoan;
typedef struct LowerViewSpan {
    uint32_t close; /* the last instruction of the loan in this block plus one, 0 if the loan leaves it */
    bool held, left; /* the loan is open where the block starts, and where it ends */
} LowerViewSpan;
typedef struct LowerViewLoans {
    LowerViewLoan *rows;
    uint32_t *origins; /* by value: the loan it carries plus one */
    LowerViewSpan *spans; /* by block and loan */
    uint32_t count;
} LowerViewLoans;

/* The tasks that one wait ends, absent until a release asks. */
typedef struct LowerTaskWaits {
    uint32_t *awaits;  /* value -> one plus the await that is its only use, for what a go makes */
    uint32_t *entries; /* block -> one plus the only block in front of it */
} LowerTaskWaits;

/* The cleanup trees of cancelled waits, absent when no wait has one. */
typedef struct LowerUnwind {
    uint32_t *targets;   /* block -> one plus the tree block its waits enter */
    uint32_t *sources;   /* tree block -> one plus the block whose parameter is the status */
    XrLirValue *status;  /* that block -> the parameter */
    uint8_t *optional;   /* only a cancellation reaches the block */
    uint8_t *resumed;    /* the block follows the join of a cancelled group */
    uint8_t *defined;    /* block and cell -> written before the first wait */
    uint8_t *named;      /* cleanup entry -> it names a replaced error */
} LowerUnwind;

/* The start of a path: a state, what a reference names, or a field of OBJECT.
 * Taking the owner leaves an empty one behind the reference or in the field.
 * The object is LENT when a Cell keeps it through a call with several ways
 * out. The path then owns the object that the Cell gives back. */
typedef struct LowerPathRoot {
    XrLirValue *state, reference, object;
    bool lent;
} LowerPathRoot;

/* What CELL keeps is the key of the Map step STEP. */
typedef struct LowerKey {
    const XrXirInstruction *step;
    XrLirValue cell;
} LowerKey;

/* A pull that can fail, while its block gets the two ways out of it. The
 * block behind each edge takes the element or the error out of ITERATOR. */
typedef struct LowerPull {
    XrLirValue iterator, answer;
} LowerPull;

typedef struct LowerFunction {
    Lower *owner;
    const XrXirFunction *source;
    XrLirFunction function;
    LowerTaskWaits waits;
    LowerUnwind unwind;
    LowerPull pull;
    bool consuming; /* the body is the consuming twin */
    XrLirBlock *blocks, *exits;
    XrLirBlock active_entry;
    XrLirValue *values, *states, *current;
    XrLirValue *loans; /* by state: the Cell that lends its owner now */
    XrLirValue *boxes; /* by binding: its object while a Cell lends what the object holds */
    struct LowerWay *way; /* the binding that the current operation took apart */
    LowerPathRoot *hosts; /* by state: where a call finds the object whose part it borrowed */
    LowerKey *keys; /* the keys on the way to the parts that the current call borrowed */
    uint32_t key_count, key_capacity;
    LowerViewLoans view_loans;
    uint8_t *promoted_arrays, *frame_bindings;
    uint32_t *array_values, *array_places, *value_blocks;
    XrLirValue state;
    XrLirType *cell_types, *cell_elements;
    uint32_t *cell_for, *phis, *order, *stack, *next;
    uint8_t *reachable, *use, *define, *live;
    uint8_t *holds; /* block and cell -> some way into the block can hold it; absent when that is certain */
    uint8_t *deadline_checks;
    uint8_t *string_updates, *reference_uses;
    uint32_t *sole_users; /* of each instruction, when a fixed array is lent here */
    uint32_t value_count, cell_count, ordered;
    /* Whether a binding of this function lowers to a Managed Cell. */
    LowerViews views;
} LowerFunction;

static bool lower_package_c_i64(const Lower *c, uint32_t index) {
    return c->source->declarations && (c->source->declarations->functions[index].promises & XR_XIR_FUNCTION_PACKAGE_C);
}

static bool lower_string_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_array_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_map_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_view_store(LowerFunction *, uint32_t, XrLirValue);
static bool lower_value(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_literal(const LowerFunction *, uint32_t);
static bool lower_separates(const Lower *, const XrXirInstruction *);
static bool lower_owner_drop(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_error_report(Lower *, XrLirType, uint64_t *literal);
static bool lower_owned_cell(const Lower *, uint32_t function, uint32_t value);
static bool lower_boxed(const Lower *, const XrXirFunction *, uint32_t value);
static XrLirType lower_iterator_type(const Lower *, XrXirType);
static XrLirType lower_type(const Lower *, XrXirType);
static bool lower_generator_body(const Lower *, uint32_t);
static bool lower_function_error(const Lower *, uint32_t);
static bool lower_empty_error(XrXirType);
static bool lower_iterator_pull(XrXirOp);
static bool lower_iterator_throws(const Lower *, XrXirType);
static bool lower_generator_admit(Lower *, const XrXirFunction *, const XrXirInstruction *);

#include "xlir_lower_types.inc.c"

static XrLirSource lower_range_source(const Lower *c, XrXirSourceRange range) {
    XrLirSource result = {0};
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (!view) return result;
    /* Debug points can retain only a start coordinate. Represent that fact as
     * an empty range rather than dropping the available source location. */
    if (!range.end_line) {
        range.end_line = range.line;
        range.end_column = range.column;
    }
    if (range.module >= view->module_count || range.line <= 0 || range.column <= 0 ||
        range.end_line < range.line || range.end_column <= 0)
        return result;
    const XrXirSourceQueryModule *module = &view->modules[range.module];
    const char *path = module->path ? module->path : module->identity;
    if (!path || !path[0])
        return result;
    result = (XrLirSource) {path,
                            strlen(path),
                            (uint32_t) range.line,
                            (uint32_t) range.column,
                            (uint32_t) range.end_line,
                            (uint32_t) range.end_column};
    return result;
}

static const XrXirSourceDebugFunction *lower_debug_body(const Lower *c) {
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    uint32_t origin = UINT32_MAX;
    if (!debug ||
        xr_xir_compile_specialization_origin(c->request->closed, c->function, &origin) !=
            XR_XIR_OK ||
        origin >= debug->function_count)
        return NULL;
    const XrXirSourceDebugFunction *function = &debug->functions[origin];
    XR_DCHECK(function->function == origin, "source debug functions use their source ordinal");
    return function;
}

static XrLirSource lower_call_point(const Lower *c) {
    const XrXirSourceDebugFunction *function = lower_debug_body(c);
    if (!function || !function->points || c->instruction >= function->instruction_count)
        return (XrLirSource){0};
    const XrXirSourceDebugPoint *point = &function->points[c->instruction];
    return lower_range_source(c, (XrXirSourceRange){point->range.module,
        point->call_line, point->call_column, 0, 0});
}

static XrLirSource lower_source_at(const Lower *c,bool call) {
    const XrXirSourceDebugFunction *function = lower_debug_body(c);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (!function || !view) return (XrLirSource){0};
    XrXirSourceRange range = {0};
    if (c->instruction < function->instruction_count && function->points) {
        const XrXirSourceDebugPoint *point=&function->points[c->instruction];
        range=point->range;
        if (call && point->call_line>0 && point->call_column>0)
            range=(XrXirSourceRange){range.module,point->call_line,point->call_column,0,0};
    }
    if ((!range.line || !range.column) && function->declaration &&
        function->declaration <= view->declaration_count)
        range = view->declarations[function->declaration - 1].range;
    if ((!range.line || !range.column) && function->points)
        for (uint32_t i = 0; i < function->instruction_count; ++i)
            if (function->points[i].range.line > 0 && function->points[i].range.column > 0) {
                range = function->points[i].range;
                break;
            }
    return lower_range_source(c, range);
}
static XrLirSource lower_source(const Lower *c) { return lower_source_at(c,false); }

static uint32_t lower_core_builtin(const Lower *c, uint32_t function) {
    uint32_t origin = UINT32_MAX;
    XrXirSourceBuiltinBinding binding;
    return xr_xir_compile_specialization_origin(c->request->closed, function, &origin) == XR_XIR_OK &&
        xr_xir_compile_source_builtin_binding(c->request->snapshot, origin, &binding) ? binding.builtin : 0;
}
static bool lower_core_assertion(const Lower *c, uint32_t function) {
    return lower_core_builtin(c,function)==XR_CORE_BUILTIN_ASSERT;
}

static XrLirSource lower_slot_source(const Lower *c, uint32_t slot) {
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (debug && view)
        for (uint32_t i = 0; i < debug->global_count; ++i) {
            const XrXirSourceDebugGlobal *global = &debug->globals[i];
            if (global->slot == slot && global->declaration &&
                global->declaration <= view->declaration_count)
                return lower_range_source(c, view->declarations[global->declaration - 1].range);
        }
    return lower_source(c);
}

static XrLirStatus lower_error_source(Lower *c, XrLirStatus status, const char *message,
                                      const XrLirSource *source) {
    if (c->status != XR_LIR_OK)
        return c->status;
    XR_DCHECK(status != XR_LIR_OK, "lowering failures retain a non-success status");
    c->status = status;
    if (!c->failure)
        return status;
    XrLirDiagnostic *d = &c->failure->diagnostic;
    *d = (XrLirDiagnostic) {.status = status,
                            .function = c->function + 1,
                            .block = c->block + 1,
                            .instruction = c->instruction == UINT32_MAX ? 0 : c->instruction + 1};
    snprintf(d->message, sizeof(d->message), "%s", message);
    if (source && source->path) {
        char *path = source->path_length == SIZE_MAX ? NULL : xr_malloc(source->path_length + 1);
        if (!path) {
            c->status = d->status = XR_LIR_OUT_OF_MEMORY;
            snprintf(d->message, sizeof(d->message), "cannot retain LIR lowering diagnostic path");
            return c->status;
        }
        memcpy(path, source->path, source->path_length);
        path[source->path_length] = 0;
        c->failure->owned_path = path;
        d->source = *source;
        d->source.path = path;
    }
    return c->status;
}
static XrLirStatus lower_error(Lower *c, XrLirStatus status, const char *message) {
    XrLirSource source = lower_source(c);
    return lower_error_source(c, status, message, &source);
}
static bool lower_unsupported(Lower *c, const char *feature) {
    if (c->closure_trial) {
        c->closure_refused = true;
        return false;
    }
    char message[192];
    snprintf(message, sizeof(message), "%s is not supported by LIR lowering yet", feature);
    lower_error(c, XR_LIR_UNSUPPORTED, message);
    return false;
}
static void *lower_alloc(Lower *c, size_t count, size_t size) {
    if (!count)
        return NULL;
    if (!size || count > SIZE_MAX / size) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "LIR lowering allocation size overflow");
        return NULL;
    }
    void *memory = xr_malloc(count * size);
    if (!memory)
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "LIR lowering allocation failed");
    else
        memset(memory, 0, count * size);
    return memory;
}
static bool lower_build(Lower *c, XrLirStatus status) {
    if (status == XR_LIR_OK)
        return true;
    XrLirDiagnostic d = {0};
    xr_lir_module_finish(c->module, &d);
    XrLirSource source = d.source.path ? d.source : lower_source(c);
    lower_error_source(c, status, d.message[0] ? d.message : "LIR construction failed", &source);
    return false;
}

#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
/* Preserve the call site of the first error with its owned diagnostic.
 * A successful query or builder call is never itself a refusal. */
static Lower *lower_site(Lower *c, const char *file, unsigned line) {
    if (c->status == XR_LIR_OK && c->failure) {
        c->failure->site_file = file;
        c->failure->site_line = line;
    }
    return c;
}
static bool lower_build_at(Lower *c, XrLirStatus status, const char *file, unsigned line) {
    if (status != XR_LIR_OK) lower_site(c, file, line);
    return lower_build(c, status);
}
#define LOWER_RECORD(fn, c, ...) fn(lower_site((c), __FILE__, __LINE__), __VA_ARGS__)
#define lower_error_source(...) LOWER_RECORD(lower_error_source, __VA_ARGS__)
#define lower_error(...) LOWER_RECORD(lower_error, __VA_ARGS__)
#define lower_unsupported(...) LOWER_RECORD(lower_unsupported, __VA_ARGS__)
#define lower_build(...) lower_build_at(__VA_ARGS__, __FILE__, __LINE__)
#endif

#include "xlir_lower_type_layouts.inc.c"

#include "xlir_lower_opcodes.inc.c"

#include "xlir_lower_control.inc.c"
#include "xlir_lower_class_calls.inc.c"

#include "xlir_lower_storage_calls.inc.c"

static bool lower_direct_call(const Lower *c, uint32_t function, uint32_t instruction) {
    const XrXirInstruction *op = &c->source->functions[function].instructions[instruction];
    return op->op == XR_XIR_CALL && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count &&
        !lower_class_call(c, function, instruction) && !lower_core_builtin(c, (uint32_t)op->immediate);
}

/* A move parameter belongs to the regular entry, even if no direct call
 * reaches it. A consuming twin owns only the formals selected separately. */
static bool lower_adopts(const Lower *c, uint32_t function) {
    return c->function_flags && (c->function_flags[function] & LOWER_ADOPTS) != 0;
}

static uint32_t lower_hidden_state(const Lower *c, uint32_t function) {
    return c->state_layout.slot_count && c->state_required[function] ? 1u : 0u;
}

static bool lower_synthetic_status_projected(Lower *, XrLirFunction, XrLirBlock *,
    XrLirType, XrLirValue *, XrLirSource, XrLirValue *, uint32_t);
static bool lower_consumed_formals(Lower *, uint32_t, bool, uint32_t *, uint32_t **);
static bool lower_error_carried(Lower *, XrLirBlock, XrLirType bound, bool owned, XrLirValue *);
#include "xlir_lower_class_dispatch.inc.c"
static uint32_t lower_capture_prefix(const Lower *, uint32_t);
#include "xlir_lower_error_adapters.inc.c"
#include "xlir_lower_task_result.inc.c"

#include "xlir_lower_module_state.inc.c"

/* Reuse the bounded function worklist without changing the retained root set.
 * The second visit bit belongs only to this structural local-call walk. */
static bool lower_local_pure(Lower *c, uint32_t selected) {
    c->function = selected < c->source->function_count ? selected : c->function;
    c->block = 0;
    c->instruction = UINT32_MAX;
    if (selected >= c->source->function_count || !lower_active(c, selected))
        return lower_unsupported(c, "local function outside the retained program closure");
    c->queued = 1;
    c->queue[0] = selected;
    c->function_flags[selected] |= LOWER_LOCAL_VISIT;
    for (uint32_t at = 0; at < c->queued; ++at) {
        c->function = c->queue[at];
        const XrXirFunction *f = &c->source->functions[c->function];
        for (uint32_t b = 0; b < f->block_count; ++b) {
            c->block = b;
            for (uint32_t i = f->blocks[b].first; i < f->blocks[b].first + f->blocks[b].count;
                 ++i) {
                c->instruction = i;
                const XrXirInstruction *op = &f->instructions[i];
                const XrNativeEntry *native = op->op == XR_XIR_CALL && op->immediate >= 0 &&
                    (uint64_t) op->immediate < c->source->function_count ?
                    xr_native_entry(c->source->declarations->functions[op->immediate].native_callable) : NULL;
                if (op->op == XR_XIR_PRINT || op->op == XR_XIR_ASSERT_CONDITION ||
                    op->op == XR_XIR_INVOKE || op->op == XR_XIR_PANIC_ERROR || op->op == XR_XIR_THROW ||
                    (native && !(native->flags & XR_NATIVE_ENTRY_CTFE)) || !lower_known(op))
                    return lower_unsupported(c, "effect in local function closure");
                if (op->op != XR_XIR_CALL)
                    continue;
                if (op->immediate < 0 || (uint64_t) op->immediate >= c->source->function_count ||
                    !lower_active(c, (uint32_t)op->immediate))
                    return lower_unsupported(c, "local call outside the retained program closure");
                uint32_t callee = (uint32_t) op->immediate;
                if (!(c->function_flags[callee] & LOWER_LOCAL_VISIT)) {
                    c->function_flags[callee] |= LOWER_LOCAL_VISIT;
                    c->queue[c->queued++] = callee;
                }
            }
        }
    }
    return true;
}
/* A take is the same access to its binding. It differs only in that the owner
 * goes with the value instead of being shared. */
static bool lower_state_read(const XrXirFunction *f, const XrXirInstruction *op) {
    return xr_xir_op_reads_binding(f, op) || op->op == XR_XIR_PLACE_TAKE;
}
static bool lower_state_write(const XrXirFunction *f, const XrXirInstruction *op) {
    return xr_xir_op_writes_binding(f, op);
}
/* The binding that OP makes, or that it reads, writes or extends as a whole. */
static uint32_t lower_named_binding(const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op == XR_XIR_LOCAL_NEW) return f->parameter_count + (uint32_t)(op - f->instructions);
    return lower_state_read(f, op) || lower_state_write(f, op) || op->op == XR_XIR_STRING_APPEND ?
        op->args[0] : UINT32_MAX;
}
/* Whether OP makes, reads, writes or releases a variable that lives in an object. */
static bool lower_boxed_operation(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    uint32_t value = op->op == XR_XIR_RELEASE ? op->args[0] : lower_named_binding(f, op);
    return value != UINT32_MAX && lower_boxed(c, f, value);
}
static bool lower_binding_storage(const LowerFunction *function, const XrXirInstruction *op) {
    uint32_t value = function->frame_bindings ? lower_named_binding(function->source, op) : UINT32_MAX;
    return value < function->value_count && function->frame_bindings[value];
}
static bool lower_managed_storage(const LowerFunction *lower, const XrXirInstruction *op) {
    if (lower_binding_storage(lower, op)) return false;
    const Lower *c = lower->owner;
    uint32_t id = lower_named_binding(lower->source, op);
    if (id >= lower->value_count || (lower->promoted_arrays && lower->promoted_arrays[id]) ||
        lower_boxed(c, lower->source, id)) return false;
    XrXirType contents = lower_binding_contents(c, lower->source, id);
    return lower_array_element(c, contents) || lower_map_type(c, contents) || lower_hash_type(c, contents) ||
        contents == XR_XIR_STRING;
}
/* Whether OP reads or writes a whole value that a caller lent. The binding is
 * the caller's, so this function has no state of it. */
static bool lower_lent_reference(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    return (lower_state_read(f, op) || lower_state_write(f, op)) && op->args[0] < f->parameter_count &&
        !lower_boxed(c, f, op->args[0]) &&
        xr_lir_value_ref_payload(c->module, lower_type(c, f->parameters[op->args[0]]));
}
/* A module member, a captured binding and a caller's own binding stay
 * readable elsewhere: this function cannot leave them empty. */
static bool lower_shared_binding(const LowerFunction *lower, const XrXirInstruction *op) {
    const Lower *c = lower->owner;
    uint32_t binding = op->args[0];
    if (lower_module_slot(c, c->function, binding) != UINT32_MAX) return true;
    if (!lower_managed_storage(lower, op) && !lower_binding_storage(lower, op)) return false;
    return binding < lower->source->parameter_count || lower_owned_cell(c, c->function, binding);
}
static const LowerCatchPlan *lower_catch_plan(const Lower *c, const XrXirFunction *f) {
    if (!c->catch_errors) return NULL;
    const LowerCatchPlan *plan = &c->catch_errors[f - c->source->functions];
    return plan->types ? plan : NULL;
}

static const XrXirInstruction *lower_term(Lower *c, const XrXirFunction *f, uint32_t b) {
    if (b >= f->block_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked block target");
        return NULL;
    }
    const XrXirBlock *block = &f->blocks[b];
    if (!block->count || block->first >= f->instruction_count ||
        block->count > f->instruction_count - block->first) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked block range");
        return NULL;
    }
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    if (plan && plan->branches[b].op == XR_XIR_JUMP) return &plan->branches[b];
    return &f->instructions[block->first + block->count - 1];
}
static bool lower_empty_error(XrXirType type) {
    return type==XR_XIR_NEVER || type==XR_XIR_UNIT;
}

static XrLirType lower_initializer_error(const Lower *c, uint32_t function) {
    uint32_t owner = c->initializer_owner[function];
    return owner != UINT32_MAX && c->initializer_errors ?
        c->initializer_errors[owner] : XR_LIR_TYPE_INVALID;
}

/* The error that ends a function. That of a generator reaches whoever pulls,
 * so its Iterator names it and not the function. */
static XrXirType lower_thrown_error(const Lower *c, uint32_t function) {
    const XrXirFunction *f = &c->source->functions[function];
    return lower_generator_body(c, function) ? xr_xir_type_node(c->source->types, f->result)->result : f->error_type;
}
static bool lower_function_error(const Lower *c, uint32_t function) {
    return c->initializer_owner[function] != UINT32_MAX ? lower_initializer_error(c, function) != 0 :
        !lower_empty_error(lower_thrown_error(c, function));
}

static XrLirType lower_function_error_type(const Lower *c, uint32_t function) {
    return c->initializer_owner[function] != UINT32_MAX ? lower_initializer_error(c, function) :
        lower_type(c, lower_thrown_error(c, function));
}

/* A thrown or propagated error reaches its function's bound unchanged,
 * through SUM_WIDEN into an error union bound that holds all of it, or
 * through ERROR_SNAPSHOT into the bound `Error`, which holds every error. */
static bool lower_error_reaches(const Lower *c, XrXirType error, uint32_t function) {
    if (lower_empty_error(error)) return false;
    if (c->initializer_owner[function] != UINT32_MAX) {
        XrLirType bound = lower_initializer_error(c, function);
        XrLirType actual = lower_type(c, error);
        if (!bound || !actual) return false;
        if (actual == bound) return true;
        if (bound == XR_LIR_ERASED_ERROR) return xr_lir_error_carrier(c->module, actual);
        uint32_t variants = 1;
        if (xr_lir_error_union(c->module, actual)) {
            XrLirTypeView shape;
            if (xr_lir_type_view(c->module, actual, &shape) != XR_LIR_OK) return false;
            variants = shape.count;
        }
        for (uint32_t n = 0; n < variants; ++n) {
            uint32_t widened;
            if (!xr_lir_sum_widen_variant(c->module, actual, bound, n, &widened)) return false;
        }
        return true;
    }
    XrXirType bound = lower_thrown_error(c, function);
    if (lower_empty_error(bound)) return false;
    if (error == bound) return true;
    if (bound == XR_XIR_ERROR) return lower_is_reportable_error(c, error);
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, bound);
    if (!node || node->kind != XR_XIR_TYPE_UNION) return false;
    const LowerCatchUnion *extra = lower_extra_catch_union(c, error);
    if (!extra) return xr_xir_error_bound_accepts(c->source->types, error, bound);
    for (uint32_t p = 0; p < extra->node.parameter_count; ++p)
        if (!xr_xir_error_bound_accepts(c->source->types, extra->node.parameters[p].type, bound)) return false;
    return true;
}

static bool lower_buffer_scoped_call(const Lower *, const XrXirInstruction *);
static const XrXirTypeNode *lower_invoke_callable(const Lower *, const XrXirFunction *,
    const XrXirInstruction *);

/* A generic body leaves on the error of a function value that it calls. The
 * edge is impossible where the specialised function does not throw. */
static bool lower_empty_invoke(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call) {
    const XrXirTypeNode *signature = call->op == XR_XIR_INVOKE_INDIRECT ? lower_invoke_callable(c, f, call) : NULL;
    return signature && lower_empty_error(signature->element);
}

/* An await of a worker that may throw leaves on its business error too. */
static uint32_t lower_edge_count(const Lower *c, const XrXirFunction *f, const XrXirInstruction *term) {
    switch (lower_terminator_op(term->op)) {
        case XR_LIR_TASK_AWAIT:
            return term->op == XR_XIR_TASK_AWAIT &&
                lower_task_error(c, xr_xir_operand_type(f, term->args[0])) != XR_XIR_NEVER ? 2 : 1;
        /* A group whose members may throw reports the first business error
         * on its second edge, as an await of a throwing worker does. */
        case XR_LIR_SCOPE_JOIN:
            return lower_task_error(c, xr_xir_operand_type(f, term->args[0])) != XR_XIR_NEVER ? 2 : 1;
        case XR_LIR_TASK_WAIT_RESULT: return 1;
        case XR_LIR_BR:
            /* Nothing goes wrong where a pull abandons its generator. */
            return lower_iterator_pull(term->op) && term->op != XR_XIR_ITERATOR_CLOSE &&
                lower_iterator_throws(c, xr_xir_operand_type(f, term->args[0])) ? 2 : 1;
        case XR_LIR_CONDBR: return 2;
        case XR_LIR_INVOKE_INDIRECT: return lower_empty_invoke(c,f,term) ? 1 : 2;
        case XR_LIR_INVOKE:
            return lower_empty_error(c->source->functions[term->immediate].error_type) ? 1 : 2;
        default: return 0;
    }
}
/* Whether this calls Task.first or Task.all, and which of them. */
static bool lower_task_gather(const Lower *c, const XrXirInstruction *op, XrLirTaskGather *kind) {
    if (op->op != XR_XIR_CALL || op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count)
        return false;
    uint32_t target = (uint32_t)op->immediate;
    uint32_t native = c->source->declarations->functions[target].native_callable;
    if (!xir_task_aggregate_native(native) || xir_native_callable_verify(c->source,target) != XR_XIR_OK) return false;
    *kind = native == XR_NATIVE_OPERATION_TASK_FIRST_BEGIN ? XR_LIR_GATHER_FIRST : XR_LIR_GATHER_ALL;
    return true;
}
static bool lower_literal_valid(Lower *c, const XrXirFunction *f, uint32_t index) {
    const XrXirInstruction *literal = &f->instructions[index];
    const XrXirDeclarations *d = c->source->declarations;
    if (literal->type != XR_XIR_STRING || literal->immediate < 0 ||
        (uint64_t)literal->immediate >= d->literal_count || !d->literals ||
        (d->literals[literal->immediate].length && !d->literals[literal->immediate].bytes)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked string literal identity");
        return false;
    }
    return true;
}

/* A network handle belongs to the scheduler that polls it. */
static bool lower_net_task_placement(XrXirOp op) {
    return op == XR_XIR_GO || op == XR_XIR_GO_MAIN || op == XR_XIR_SCOPED_GO || op == XR_XIR_SCOPED_GO_MAIN;
}

static bool lower_receive_container(Lower *, XrXirType);
static bool lower_receive_contents(Lower *, const XrXirFunction *, const XrXirInstruction *);
static bool lower_receive_part(Lower *, const XrXirFunction *, const XrXirInstruction *);
static bool lower_receive_class_field(Lower *, XrXirType, uint64_t, XrXirType);
static uint32_t lower_part(const Lower *, const XrXirFunction *, const XrXirInstruction *, uint32_t);
static void lower_part_cells(LowerFunction *, const XrXirInstruction *);
static bool lower_edits_in_cell(const Lower *, const XrXirFunction *, const XrXirInstruction *);
static uint32_t lower_operand_count(const Lower *, const XrXirFunction *, const XrXirInstruction *);
static uint32_t lower_operand_at(const XrXirFunction *, const XrXirInstruction *, uint32_t);
static bool lower_path_drop(LowerFunction *, XrLirBlock, XrLirValue *);
static bool lower_call_edits(const LowerFunction *, const XrXirInstruction *, uint32_t);
static void lower_path_liveness(LowerFunction *, uint32_t, const XrXirInstruction *);
static void lower_way_end(LowerFunction *);

#include "xlir_lower_string_length.inc.c"

/* Checked XIR places the cleanup of temporary loans and owners after the
 * receiving marker on each selected edge. No user operation belongs to this prefix. */
static const XrXirInstruction *lower_invoke_landing_exit(const XrXirFunction *f,
    const XrXirBlock *landing) {
    if (landing->count < 2) return NULL;
    const XrXirInstruction *first = &f->instructions[landing->first];
    const XrXirInstruction *exit = first + landing->count - 1;
    for (const XrXirInstruction *cleanup = first + 1; cleanup < exit; ++cleanup)
        if (cleanup->op != XR_XIR_BORROW_END && cleanup->op != XR_XIR_RELEASE) return NULL;
    return exit;
}

/* The checked Core recipe consumes the call's business error by returning
 * from its dedicated error landing. No ordinary return gains this role. */
static bool lower_invoke_consumes_error(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *call, const XrXirBlock *failure, const XrXirInstruction *exit) {
    return call->op == XR_XIR_INVOKE_INDIRECT && exit->op == XR_XIR_RETURN &&
        xr_xir_next_operation(f, failure->first + 1) == failure->first + failure->count - 1 && lower_core_builtin(c, (uint32_t)(f - c->source->functions)) ==
            XR_CORE_BUILTIN_EXPECT_THROWS;
}

#include "xlir_lower_optional_error.inc.c"

/* Ordinary operands saturate at three. Keep a distinct nonzero use for a
 * reference used solely as a CALL receiver, outside the operand table. */
enum { LOWER_CALL_RECEIVER = 4, LOWER_INVOKE_RECEIVER = 8 };
static bool lower_reference_uses(Lower *c, const XrXirFunction *body, uint8_t **cache) {
    if (*cache) return true;
    uint8_t *uses = *cache = lower_alloc(c, body->instruction_count, 1);
    if (!uses) return false;
    lower_count_operand_uses(c, body, uses);
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        uint32_t callee = (uint32_t)op->immediate - body->parameter_count;
        if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) &&
            (uint32_t)op->immediate >= body->parameter_count && callee < body->instruction_count)
            uses[callee] |= op->op == XR_XIR_CALL_INDIRECT ? LOWER_CALL_RECEIVER : LOWER_INVOKE_RECEIVER;
    }
    return true;
}

static bool lower_unused_scope_reference(Lower *c, const XrXirFunction *body, uint32_t instruction,
    const uint8_t *uses) {
    XrXirLifetime lifetime;
    return !uses[instruction] && xr_xir_compile_closure_placement(c->request->closed, c->function,
        body->parameter_count + instruction, &lifetime) == XR_XIR_OK && lifetime == XR_XIR_LIFETIME_ACTIVATION;
}

#include "xlir_lower_catch.inc.c"
static XrLirPredicate lower_predicate(const XrXirInstruction *op);
static bool lower_fail_shapes(LowerFunction *, XrLirBlock, const XrLirValue *, uint32_t, uint32_t);
static bool lower_block_state_parameter(const LowerFunction *, uint32_t block, uint32_t cell);
static XrLirOp lower_fail_release(const LowerFunction *, XrLirType);
static bool lower_declare_function(Lower *, uint32_t, LowerForm, XrLirFunction *);
static bool lower_formal_adopted(const Lower *, uint32_t, bool, uint32_t);

/* The owners alive at a failure point. Both successors receive them. */
typedef struct LowerGuardOwners {
    uint32_t *forward;
    XrLirValue *values;
    XrLirType *types;
    uint32_t count, original_count;
} LowerGuardOwners;

static void lower_parts_forward(LowerFunction *, const LowerGuardOwners *);
static void lower_guard_forward(const LowerGuardOwners *owners, XrLirValue *values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = values[i].id;
        if (id && id <= owners->original_count && owners->forward[id - 1])
            values[i].id = owners->forward[id - 1];
    }
}

static bool lower_block_open(LowerFunction *, uint32_t b);
static XrLirType lower_value_type(const LowerFunction *, XrLirValue);

#include "xlir_lower_unwind.inc.c"
#include "xlir_lower_fail.inc.c"

#include "xlir_lower_call_contracts.inc.c"
static bool lower_admit_instruction(Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    bool *unit_cells_checked, uint8_t **reference_uses) {
    if (op->op == XR_XIR_RELEASE) return true;
    /* A reference to a whole binding is its storage. */
    if (xr_xir_op_borrows_binding(f, op) && lower_binding_contents(c, f, op->args[0]) != XR_XIR_NEVER) return true;
    if (lower_buffer_pointer_operation(op->op)) return lower_buffer_pointer_admit(c, f, op);
    if (lower_buffer_scoped_call(c, op)) return lower_buffer_scoped_admit(c, f, op);
    uint32_t buffer_receiver;
    if (lower_buffer_receiver_call(c, f, op, XR_NATIVE_VALUE_BYTE_VIEW, &buffer_receiver))
        return lower_buffer_bytes_admit(c, xr_xir_operand_type(f, buffer_receiver), op->type);
    if (op->op == XR_XIR_CLASS_NEW && lower_private_storage(c, op->type))
        return lower_private_payload(c, op->type, xr_xir_operand_type(f, f->operands[op->args[0]]));
    if (op->op == XR_XIR_OBJECT_PLACE && op->type != xr_xir_operand_type(f, op->args[0]))
        return lower_private_payload(c, xr_xir_operand_type(f, op->args[0]), op->type);
    if (xr_xir_op_reads_object(f, op)) return true;
    if (op->op == XR_XIR_PLACE_BORROW && xr_xir_place_is_contents(f, op->args[0]))
        return xr_xir_cell_element(c->source->types, op->type) == XR_XIR_I64;
    if (op->op == XR_XIR_STRING_RUNES) return lower_receive_type(c, op->type);
    if (op->op == XR_XIR_GENERATOR_NEW || op->op == XR_XIR_GENERATOR_YIELD || lower_iterator_pull(op->op)) return lower_generator_admit(c, f, op);
    if (op->op == XR_XIR_CLASS_METHOD_REF) {
        /* Checked authorized the static slot. A selected override need not be
         * imported by the module that defines the base class. */
        const LowerClassCall *method = lower_class_call(c, c->function, c->instruction);
        if (method) return lower_method_value_admit(c, f, op, method);
        method = lower_class_direct(c, c->function, c->instruction);
        if (!method) return lower_unsupported(c,xr_xir_op_name(op->op));
        if (lower_buffer_receiver_call(c, f, op + 1, XR_NATIVE_VALUE_BYTE_VIEW, &buffer_receiver))
            return lower_buffer_bytes_admit(c, xr_xir_operand_type(f, buffer_receiver), op[1].type);
        bool invoke = op[1].op == XR_XIR_INVOKE_INDIRECT;
        if (!lower_receive_type(c,xr_xir_operand_type(f,method->receiver)) ||
            !lower_call_target_valid(c,method->callee - 1,invoke,true) || !lower_mark(c,method->callee - 1)) return false;
        for (uint32_t j = 0; j < method->override_count; ++j)
            if (!lower_call_target_valid(c,method->overrides[j],invoke,true) || !lower_mark(c,method->overrides[j]))
                return false;
        return true;
    }
    const LowerByteLength *byte_lengths = lower_byte_length_plan(c);
    if (byte_lengths && (byte_lengths[c->instruction].omit || byte_lengths[c->instruction].consumer)) return true;
    if (op->op==XR_XIR_ERROR_ERASE) {
        XrXirType exact=lower_catch_type(c,f,f->parameter_count+c->instruction);
        if (!exact) exact = xr_xir_operand_type(f, op->args[0]);
        return lower_receive_type(c,exact);
    }
    if (op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW) {
        XrXirType exact = lower_catch_type(c,f,op->args[0]);
        uint32_t variant = 0;
        if (exact == XR_XIR_ERROR) {
            XrXirType target = op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type;
            return (lower_is_reportable_error_enum(c, target) && lower_receive_type(c, target)) ||
                lower_unsupported(c, "nominal error type in a dynamic catch");
        }
        if (exact && lower_is_error_union(c,exact))
            return lower_error_union_member(c,exact,op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type,
                &variant) || lower_unsupported(c,"catch-all over an error union");
        return (exact && exact != XR_XIR_NEVER && (op->op == XR_XIR_ERROR_IS || op->type == exact)) ||
            lower_unsupported(c,xr_xir_op_name(op->op));
    }
    /* The join passes on what a member threw as the error of the group. */
    if (op->op == XR_XIR_SCOPE_JOIN) {
        XrXirType error = lower_task_error(c, xr_xir_operand_type(f, op->args[0]));
        const XrXirTypeNode *shape = xr_xir_type_node(c->source->types, error);
        return error == XR_XIR_NEVER || (lower_is_reportable_error(c, error) && lower_receive_type(c, error) &&
                (shape->kind != XR_XIR_TYPE_UNION || shape->parameter_count <= XR_LIR_SCOPE_ERROR_LIMIT)) ||
            lower_unsupported(c, "task scope error type");
    }
    if (xr_xir_op_is_spawn(op->op)) {
        uint32_t first, count;
        if (!xr_xir_direct_argument_range(op, &first, &count)) return lower_unsupported(c, "go argument range");
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count)
            return lower_unsupported(c, "go Task result or error type");
        if (!lower_receive_type(c, op->type)) return false;
        uint32_t target = (uint32_t)op->immediate;
        const XrXirFunction *worker = &c->source->functions[target];
        bool typed = lower_task_error(c, op->type) != XR_XIR_NEVER;
        if (typed && lower_task_error(c, op->type) != worker->error_type)
            return lower_unsupported(c,"go Task result or error type");
        if (!worker->block_count ||
            worker->result != xr_xir_task_element(c->source->types, op->type) ||
            worker->parameter_count != count || (!typed && !lower_empty_error(worker->error_type)))
            return lower_unsupported(c, "go requires a verified worker signature");
        for (uint32_t a = 0; a < worker->parameter_count; ++a) {
            if (worker->parameters[a] == XR_XIR_I64) continue;
            uint32_t value = f->operands[first + a];
            XrLirType formal = lower_type(c, worker->parameters[a]);
            if (xr_lir_word_scalar(formal) && xr_xir_operand_type(f, value) == worker->parameters[a]) continue;
            if (xr_lir_task_callable_argument(c->module, formal)) {
                /* The type of the value says that any worker may run it. */
                const XrXirTypeNode *shape = xr_xir_callable_signature(c->source->types, worker->parameters[a]);
                if ((op->op != XR_XIR_GO && op->op != XR_XIR_SCOPED_GO) || !shape ||
                    !(shape->flags & XR_XIR_CALLABLE_SENDABLE) || (shape->flags & XR_XIR_CALLABLE_C_ABI) ||
                    xr_xir_operand_type(f, value) != worker->parameters[a])
                    return lower_unsupported(c, "worker callable parameter");
                continue;
            }
            bool owner = xr_lir_task_owner_argument(c->module, formal) &&
                (!xr_lir_net_argument_storage(c->module, formal) || lower_net_task_placement(op->op));
            if (xr_xir_operand_type(f, value) != worker->parameters[a] || (!owner &&
                    (!lower_task_boxes(c, formal) || !lower_receive_type(c, worker->parameters[a]) ||
                        !lower_receive_array_row(c, worker->parameters[a]) || !lower_array_row(c, worker->parameters[a]))))
                return lower_unsupported(c, "go worker argument type");
            c->arrays |= !owner;
        }
        if (!lower_direct_call_valid(c, target, typed) || !lower_mark(c, target)) return false;
        c->function_flags[target] |= LOWER_TASK_WORKER;
        return true;
    }
    if (op->op == XR_XIR_TASK_AWAIT || op->op == XR_XIR_TASK_AWAIT_RESULT)
        return lower_receive_type(c, xr_xir_operand_type(f, op->args[0]));
    if (op->op == XR_XIR_THREAD_JOIN || op->op == XR_XIR_THREAD_DONE)
        return lower_receive_type(c, xr_xir_operand_type(f, op->args[0])) &&
            (op->op == XR_XIR_THREAD_DONE || lower_receive_type(c, op->type));
    if (op->op == XR_XIR_INVOKE_INDIRECT) {
        const bool method = lower_invoke_method(c, f, op) != NULL;
        if (method) {
            if (!lower_receive_type(c, op->type)) return false;
            for (uint32_t a = 0; a < op->args[1]; ++a)
                if (!lower_receive_type(c, xr_xir_operand_type(f, f->operands[op->args[0] + a]))) return false;
        }
        return ((method || (lower_invoke_callable(c, f, op) &&
            lower_receive_type(c, xr_xir_operand_type(f, (uint32_t)op->immediate)))) && lower_invoke_contract(c, f, op)) ||
            lower_unsupported(c, method ? "checked class Invoke contract" : "indirect Invoke contract");
    }
    if (!lower_known(op))
        return lower_unsupported(c, xr_xir_op_name(op->op));
    if (op->op==XR_XIR_PHI && op->type==XR_XIR_ERROR) {
        if (lower_optional_error_join(c,c->block)) return true;
        XrXirType exact = lower_catch_type(c,f,f->parameter_count + c->instruction);
        if (exact && exact != XR_XIR_NEVER) return lower_receive_type(c,exact);
    }
    if (op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_DISCARD || op->op == XR_XIR_INVOKE_ERROR) {
        const XrXirInstruction *origin = lower_invoke_origin(c, f, c->block, op, op->op == XR_XIR_INVOKE_ERROR);
        if (!origin) return lower_unsupported(c, xr_xir_op_name(op->op));
        /* The owner inventory needs the concrete observation before following its match edges. */
        return origin->op != XR_XIR_TASK_AWAIT_RESULT || lower_receive_type(c, op->type);
    }
    if (op->op == XR_XIR_TASK_POLL) return lower_receive_type(c, op->type);
    if (op->op==XR_XIR_THROW && lower_function_error(c,c->function)) {
        XrXirType remainder=lower_catch_remainder(c,f,c->block,op->args[0]);
        XrXirType error=remainder ? remainder : lower_error_operand(c,f,op->args[0]);
        if (lower_error_reaches(c,error,c->function)) return true;
    }
    /* A narrower exit needs a proved member on the rejection edge. */
    if (op->op==XR_XIR_THROW && lower_is_error_union(c,lower_error_operand(c,f,op->args[0])))
        return lower_unsupported(c,"rethrow of a partly caught error union");
    if (op->op==XR_XIR_THROW) return lower_unsupported(c,xr_xir_op_name(op->op));
    if (op->op==XR_XIR_PANIC_ERROR) {
        const XrXirInstruction *marker=&f->instructions[f->blocks[c->block].first];
        if (marker->op==XR_XIR_INVOKE_ERROR && lower_invoke_origin(c,f,c->block,marker,true)) return true;
        /* An error that this function makes names its own type. */
        XrXirType error=lower_error_operand(c,f,op->args[0]);
        return error==XR_XIR_ERROR ? lower_unsupported(c,xr_xir_op_name(op->op)) : lower_receive_type(c,error);
    }
    const XrXirTypeNode *view = xr_xir_type_node(c->source->types, op->type);
    if (view && (view->kind == XR_XIR_TYPE_SLICE || view->kind == XR_XIR_TYPE_MUT_SLICE))
        c->views = c->arrays = true;
    XrXirType fixed = lower_fixed_loan(c, f, op);
    if (fixed != XR_XIR_NEVER) {
        if (!lower_receive_cell(c, fixed)) return false;
        c->scalar_bindings = true;
    }
    if (op->op == XR_XIR_BORROW_END)
        for (uint32_t p = 0; p < op->args[1]; ++p)
            if (!lower_byte_length_elided_view(byte_lengths, f, f->operands[op->args[0] + p]))
                c->views = c->arrays = true;
    if (op->op == XR_XIR_SLOT_PLACE) {
        const XrXirDeclarations *d = c->source->declarations;
        bool declared = op->immediate >= 0 && (uint64_t)op->immediate < d->slot_count;
        if (!declared || !c->state_slots || c->state_slots[op->immediate] == UINT32_MAX) {
            bool missing = declared && !c->state_slots;
            if (c->failure) c->failure->missing_module_state = missing;
            return lower_unsupported(c, missing ? "access without a module instance" : "module slot ordinal");
        }
        const XrXirSlot *slot = &d->slots[op->immediate];
        uint32_t reader = d->functions[c->function].module;
        return (op->type == slot->type && xr_xir_module_imports(d, reader, slot->module)) ||
            lower_unsupported(c, "module slot read authority");
    }
    if (op->op == XR_XIR_PLACE_INIT) {
        uint32_t slot = lower_module_slot(c, c->function, op->args[0]);
        return (slot != UINT32_MAX && c->initializer_owner[c->function] == c->source->declarations->slots[slot].module) ||
            lower_unsupported(c, "module slot publication authority");
    }
    bool binds = op->op == XR_XIR_LOCAL_NEW;
    XrXirType payload = op->type;
    if (!lower_receive_type(c, payload) || !lower_receive_contents(c, f, op)) return false;
    if (binds && lower_hash_type(c, payload) && !lower_receive_cell(c, payload)) return false;
    if (lower_array_element(c, payload) || lower_type(c, op->type) == XR_LIR_ARRAY_CELL)
        c->arrays = true;
    XrLirArrayOperation request = op->op == XR_XIR_ARRAY_CAPACITY ? XR_LIR_ARRAY_OP_CAPACITY :
        op->op == XR_XIR_ARRAY_RESERVE ? XR_LIR_ARRAY_OP_RESERVE : op->op == XR_XIR_ARRAY_REPEAT ? XR_LIR_ARRAY_OP_REPEAT :
        op->op == XR_XIR_ARRAY_WITH_CAPACITY ? XR_LIR_ARRAY_OP_WITH_CAPACITY : 0;
    if (request) {
        XrLirType element = lower_array_element(c, request == XR_LIR_ARRAY_OP_CAPACITY ?
            xr_xir_place_type(c->source->types, f, op->args[0]) : op->type);
        if (xr_lir_inline_array_ordinal(c->module, element))
            c->module->types[element - XR_LIR_TYPE_COUNT].inline_requests |= 1u << request;
    }
    c->maps |= lower_map_type(c, payload);
    if (op->op == XR_XIR_OBJECT_PLACE)
        return xr_xir_type_is_class(c->source->types,op->type) || lower_unsupported(c,"OBJECT_PLACE");
    if (op->op == XR_XIR_PLACE_BORROW) {
        XrXirType contents = xr_xir_cell_element(c->source->types, op->type);
        bool good = !lower_unfinished_field(f, op->args[0]) ? lower_receive_part(c, f, op) :
            lower_receive_cell(c, contents) && lower_cell_type(c, contents);
        return good || lower_unsupported(c, "unsupported field reference projection");
    }
    if (op->op == XR_XIR_INDEX_PLACE)
        return lower_receive_part(c, f, op) || lower_unsupported(c, "a place in an element of this path");
    if (op->op == XR_XIR_FIELD_PLACE || op->op == XR_XIR_UNWRAP_PLACE)
        return lower_receive_part(c, f, op) || lower_unsupported(c, xr_xir_op_name(op->op));
    if (op->op == XR_XIR_CLASS_SET)
        return lower_receive_class_field(c, xr_xir_operand_type(f, op->args[0]), (uint64_t)op->immediate,
            xr_xir_operand_type(f, op->args[1])) || lower_unsupported(c, xr_xir_op_name(op->op));
    if ((op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) &&
        !lower_state_read(f, op) && !lower_state_write(f, op)) {
        if (lower_receive_part(c, f, lower_place_definition(f, op->args[0]))) return true;
        return lower_receive_container(c, op->op == XR_XIR_PLACE_WRITE ? xr_xir_operand_type(f, op->args[0]) : op->type);
    }
    if (op->op == XR_XIR_STRING_APPEND) {
        c->string_appends = true;
        if (op->immediate && !lower_widen_for_text(xr_xir_operand_type(f, op->args[1]))) {
            XrLirType type = lower_type(c, xr_xir_operand_type(f, op->args[1]));
            if (type != XR_LIR_I64 && type != XR_LIR_F64 && !lower_display_type(c, xr_xir_operand_type(f, op->args[1])))
                return lower_unsupported(c, "String append scalar payload");
            c->displays |= type != XR_LIR_I64 && type != XR_LIR_F64;
        }
        return true;
    }
    if (op->op == XR_XIR_CONCAT_STRING) c->string_appends = true;
    if (op->op == XR_XIR_ATOMIC_TO_STRING) {
        XrXirType receiver = xr_xir_operand_type(f, f->operands[op->args[0]]);
        c->displays |= lower_display_type(c, xr_xir_atomic_element(c->source->types, receiver));
    }
    if (op->op == XR_XIR_CONST_STRING)
        return lower_literal_valid(c, f, (uint32_t)(op - f->instructions));
    if (op->op == XR_XIR_RANGE_CHECK || op->op == XR_XIR_INDEX_CHECK) {
        c->ranges = true;
        return true;
    }
    if (op->op == XR_XIR_TO_STRING && lower_type(c, xr_xir_operand_type(f, op->args[0])) == XR_LIR_MAP_STRING_I64) {
        c->maps = true;
        return true;
    }
    if (op->op == XR_XIR_TO_STRING &&
        lower_display_type(c, xr_xir_operand_type(f, op->args[0])))
        c->displays = true;
    if (op->op == XR_XIR_TO_STRING &&
        !lower_display_type(c, xr_xir_operand_type(f, op->args[0])) && xr_xir_operand_type(f, op->args[0]) != XR_XIR_I64 &&
        !lower_widen_for_text(xr_xir_operand_type(f, op->args[0])) &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_F64 &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_RUNE &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_STRING &&
        !lower_array_element(c, xr_xir_operand_type(f, op->args[0])))
        return lower_unsupported(c, "String conversion for this operand type");
    if (op->op == XR_XIR_CONVERT_NUMBER) {
        XrXirType source = xr_xir_operand_type(f, op->args[0]);
        XrLirType from = lower_type(c, source);
        XrLirType to = lower_type(c, op->type);
        bool from_integer = from >= XR_LIR_I8 && from <= XR_LIR_U64;
        bool to_integer = to >= XR_LIR_I8 && to <= XR_LIR_U64;
        const bool from_float = from == XR_LIR_F32 || from == XR_LIR_F64;
        const bool to_float = to == XR_LIR_F32 || to == XR_LIR_F64;
        if (!(from_integer || from_float) || !(to_integer || to_float))
            return lower_unsupported(c, "numeric conversion between these exact types");
    }
    if (op->op == XR_XIR_ENUM_GET && op->type == XR_XIR_ERROR) {
        XrXirType error = lower_task_result_error(c, f, op);
        return (error && lower_receive_type(c, xr_xir_operand_type(f, op->args[0])) && lower_receive_type(c, error)) ||
            lower_unsupported(c, "TaskResult error read requires a reportable worker error");
    }
    if (binds) {
        bool empty = lower_type(c, payload) <= XR_LIR_UNIT;
        if (empty && payload != XR_XIR_UNIT) return lower_unsupported(c, "non-scalar Cell");
        if (empty) {
            if (!*unit_cells_checked && !lower_unit_cell_uses(c, f)) return false;
            *unit_cells_checked = true;
        }
    } else if (!lower_type(c, op->type))
        return lower_unsupported(c, xr_xir_op_name(op->op));
    if (op->op == XR_XIR_FUNCTION_REF) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count)
            return lower_unsupported(c, "unresolved function reference");
        uint32_t callee = (uint32_t)op->immediate;
        if (op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return lower_unsupported(c, "function capture operand range");
        if (!op->args[1] && lower_direct_slice_reference(c, f, op, reference_uses))
            return lower_direct_call_valid(c, callee, false) && lower_mark(c, callee);
        if (c->status != XR_LIR_OK) return false;
        const XrXirFunction *target = &c->source->functions[callee];
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            XrLirType type = lower_type(c, target->parameters[p]);
            if (type == XR_LIR_I64_CELL || type == XR_LIR_MAP_STRING_I64_CELL) c->scalar_bindings = true;
            if ((type == XR_LIR_STRING_CELL || type == XR_LIR_STRING) && op->args[1] == 1) {
                if (lower_text_direct_capture(c, f, op)) return lower_mark(c, callee);
                if (c->status != XR_LIR_OK) return false;
            }
            if (xr_xir_type_is_cell(c->source->types, target->parameters[p]) && type != XR_LIR_I64_CELL &&
                type != XR_LIR_MAP_STRING_I64_CELL && !lower_receive_box(c, target->parameters[p])) return false;
        }
        return (lower_adapts_error(c, f, op) || lower_closure_type(c, callee, lower_type(c, op->type))) &&
            lower_mark(c, callee);
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN && !lower_adapts_error(c, f, op)) {
        if (!lower_receive_type(c, xr_xir_operand_type(f, op->args[0]))) return false;
        if (!xr_lir_callable_accepts(c->module, lower_type(c, op->type), lower_type(c, xr_xir_operand_type(f, op->args[0]))))
            return lower_unsupported(c, "function reference signature conversion");
    }
    if ((op->op == XR_XIR_DIV_INT || op->op == XR_XIR_REM_INT) && op->type != XR_XIR_I64) {
        uint32_t width = xr_xir_integer_bits(op->type);
        if (!width || width >= 64)
            return lower_unsupported(c, xr_xir_op_name(op->op));
    }
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) {
        if (op->op == XR_XIR_INVOKE && !lower_invoke_contract(c,f,op))
            return lower_unsupported(c,xr_xir_op_name(op->op));
        if (op->immediate < 0 || (uint64_t) op->immediate >= c->source->function_count)
            return lower_unsupported(c, "unresolved direct call");
        uint32_t callee = (uint32_t)op->immediate;
        XrLirTaskGather gather;
        if (lower_task_gather(c, op, &gather))
            return op->args[1] == 1 && lower_receive_type(c,c->source->functions[callee].parameters[0]) &&
                lower_receive_type(c, op->type);
        if (!lower_direct_call_valid(c,callee,op->op == XR_XIR_INVOKE)) return false;
        if (op->op == XR_XIR_CALL && xir_lossy_utf8_callable(c->source, callee)) {
            if (op->args[1] != 1 || op->args[0] >= f->operand_count)
                return lower_unsupported(c, "lossy UTF-8 call argument shape");
            c->views = c->lossy_utf8 = true;
            return lower_receive_type(c, c->source->functions[callee].parameters[0]);
        }
        if (op->op == XR_XIR_CALL && lower_native_direct(c, callee)) {
            const XrXirFunction *native = &c->source->functions[callee];
            for (uint32_t p = 0; p < native->parameter_count; ++p)
                if (!lower_receive_type(c, native->parameters[p])) return false;
            return lower_receive_type(c, op->type);
        }
        /* Strict decoding is an operation of its own: no function stands for it. */
        if (op->op == XR_XIR_INVOKE && xir_strict_utf8_callable(c->source, callee)) {
            const XrXirFunction *decoder = &c->source->functions[callee];
            c->views = true;
            return lower_receive_type(c, decoder->parameters[0]) && lower_receive_type(c, decoder->result) &&
                lower_receive_type(c, decoder->error_type);
        }
        return lower_mark(c,callee);
    }
    if (op->op == XR_XIR_PRINT) {
        if (!op->args[1]) return lower_unsupported(c, "print without an argument");
        if (op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return lower_unsupported(c, "print argument range");
        for (uint32_t a = 0; a < op->args[1]; ++a) {
            XrXirType type = xr_xir_operand_type(f, f->operands[op->args[0] + a]);
            if (!lower_receive_type(c, type)) return false;
            if (lower_print_direct(type) || lower_widen_for_text(type)) continue;
            if (!lower_display_type(c, type))
                return lower_unsupported(c, "print of a value without display text");
            c->displays = true;
        }
    }
    return true;
}

static bool lower_buffer_scoped_call(const Lower *c, const XrXirInstruction *op) {
    return op->op == XR_XIR_CALL && xir_native_opens_window(xir_native_callee(c->source, op->immediate));
}

static bool lower_buffer_scoped_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    bool accepted = false;
    const XrXirArtifact *artifact = c->request->closed;
    XrXirStatus status = xir_compile_buffer_scoped_site(xr_xir_compile_artifact_context(artifact),
        (XirEffectInput){c->source, xr_xir_compile_artifact_construction(artifact), NULL},
        c->function, c->instruction, &accepted);
    if (status != XR_XIR_OK || !accepted || op->args[1] != 3)
        return lower_unsupported(c, "Buffer window requires a verified callback site");
    const uint32_t *arguments = f->operands + op->args[0];
    uint32_t buffer = xr_xir_borrowed_binding(f, arguments[2]);
    const XrXirInstruction *binding = lower_place_definition(f, buffer);
    if (!binding || binding->op != XR_XIR_LOCAL_NEW ||
        !xir_mem_buffer_ref(c->source->types, xr_xir_operand_type(f, arguments[2])))
        return lower_unsupported(c, "Buffer window requires an actual local mutable Buffer binding");
    c->views = c->arrays = true;
    return lower_receive_type(c, op->type) &&
        lower_receive_type(c, xr_xir_operand_type(f, arguments[0])) &&
        lower_receive_type(c, lower_binding_contents(c, f, buffer));
}

/* The function of the parallel library that the compiler gives a body, or
 * XR_LIR_OP_INVALID. */
static XrLirOp lower_parallel_primitive(const Lower *c, uint32_t function) {
    static const struct {
        const char *name;
        size_t length;
        XrLirOp operation;
    } primitives[] = {
        {"_runRange", sizeof("_runRange") - 1, XR_LIR_PARALLEL_RANGE},
        {"_runLanes", sizeof("_runLanes") - 1, XR_LIR_PARALLEL_RANGE},
        {"_fillRange", sizeof("_fillRange") - 1, XR_LIR_PARALLEL_FILL},
        {"_fillLanes", sizeof("_fillLanes") - 1, XR_LIR_PARALLEL_FILL},
        {"_laneCount", sizeof("_laneCount") - 1, XR_LIR_PARALLEL_LANES}
    };
    for (size_t i = 0; i < sizeof(primitives) / sizeof(primitives[0]); ++i)
        if (xir_parallel_declaration(c->source, function, primitives[i].name, primitives[i].length, false))
            return primitives[i].operation;
    return XR_LIR_OP_INVALID;
}

static bool lower_admit_function(Lower *c, uint32_t function, uint8_t *direct) {
    c->function = function;
    c->block = 0;
    c->instruction = UINT32_MAX;
    const XrXirFunction *f = &c->source->functions[function];
    XR_DCHECK(lower_active(c, function), "only executable functions enter admission");
    if (lower_parallel_primitive(c, function) == XR_LIR_PARALLEL_FILL &&
        !lower_array_element(c, xr_xir_cell_element(c->source->types, f->parameters[f->parameter_count - 1])))
        return lower_unsupported(c, "result type of a parallel batch");
    if (!lower_class_calls_plan(c,function) ||
        !lower_receive_type(c, f->result)) return false;
    if (lower_function_error(c,function)) {
        const XrXirType bound = lower_thrown_error(c, function);
        if (!lower_generator_body(c, function) &&
            !xr_lir_internal_invoke_result_type(c->module,lower_type(c,f->result)))
            return lower_unsupported(c,"typed function success result");
        if (c->initializer_owner[function] == UINT32_MAX && bound != XR_XIR_ERROR) {
            XrXirType error = bound;
            uint32_t type_id = (uint32_t)error;
            uint32_t ordinal = type_id - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (type_id < XR_XIR_CONSTRUCTED_TYPE_BASE || !c->error_types || ordinal >= c->source->types->count ||
                (c->error_types[ordinal] != LOWER_ERROR_PLAIN && c->error_types[ordinal] != LOWER_ERROR_UNION &&
                    c->error_types[ordinal] != LOWER_ERROR_STRUCTURED))
                return lower_error_refused(c, error, "typed function error boundary");
            if (!lower_receive_type(c, error)) return false;
        }
        if (!xr_lir_error_carrier(c->module, lower_function_error_type(c, function)))
            return lower_unsupported(c,"typed function error boundary");
    }
    if (!lower_type(c, f->result) || lower_type(c, f->result) == XR_LIR_I64_CELL ||
        lower_type(c, f->result) == XR_LIR_ARRAY_CELL ||
        lower_type(c, f->result) == XR_LIR_MAP_STRING_I64_CELL || xr_lir_hash_ref_payload(c->module, lower_type(c, f->result)))
        return lower_unsupported(c, "function result type");
    bool slice_result = xr_lir_internal_slice_type(c->module, lower_type(c, f->result));
    c->views |= slice_result;
    c->arrays |= lower_array_element(c, f->result) != XR_LIR_TYPE_INVALID;
    c->maps |= xr_lir_hash_type(c->module, lower_type(c, f->result));
    bool class_ref = false;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        if (lower_boxed_formal(c, f, p)) continue;
        if (!lower_receive_type(c, f->parameters[p])) return false;
        if (xr_lir_class_ref_payload(c->module, lower_type(c, f->parameters[p]))) {
            uint8_t control = lower_control(c, function);
            const XrXirFunctionIdentity *identity = &c->source->declarations->functions[function];
            if (p < identity->capture_count || lower_function_error(c, function) ||
                !(control & LOWER_HAS_CONTROL) ||
                ((control & LOWER_MAY_SUSPEND) && (!c->closure_types || !c->closure_types[function] ||
                    lower_type(c, f->result) != XR_LIR_UNIT ||
                    p != identity->capture_count || p + 1 != f->parameter_count)))
                return lower_unsupported(c, "Class ref requires an ordinary synchronous direct entry");
            if (class_ref) return lower_unsupported(c, "multiple Class refs in one call");
            class_ref = true;
        }
        bool slice_parameter = xr_lir_internal_slice_type(c->module, lower_type(c, f->parameters[p]));
        c->views |= slice_parameter;
        c->string_appends |= lower_type(c, f->parameters[p]) == XR_LIR_STRING_CELL;
        c->arrays |= lower_type(c, f->parameters[p]) == XR_LIR_ARRAY ||
            lower_type(c, f->parameters[p]) == XR_LIR_ARRAY_CELL;
        c->maps |= xr_lir_hash_type(c->module, lower_type(c, f->parameters[p])) ||
            lower_type(c, f->parameters[p]) == XR_LIR_MAP_STRING_I64_CELL ||
            xr_lir_hash_ref_payload(c->module, lower_type(c, f->parameters[p]));
        c->scalar_bindings |= lower_type(c, f->parameters[p]) == XR_LIR_I64_CELL ||
            xr_lir_class_ref_payload(c->module, lower_type(c, f->parameters[p]));
        bool lent = xr_lir_inline_ref_payload(c->module, lower_type(c, f->parameters[p])) != XR_LIR_TYPE_INVALID;
        if (lower_type(c, f->parameters[p]) <= XR_LIR_UNIT ||
            (lent && (!f->block_count || lower_generator_body(c, function))))
            return lower_unsupported(c, "function parameter type");
    }
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    uint32_t origin = UINT32_MAX;
    if (xr_xir_compile_specialization_origin(c->request->closed, function, &origin) != XR_XIR_OK ||
        !debug || origin >= debug->function_count ||
        debug->functions[origin].parameter_count != f->parameter_count ||
        debug->functions[origin].instruction_count != f->instruction_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "Checked specialization source mapping differs");
        return false;
    }
    if (!f->block_count || !f->blocks || !f->instructions) {
        return lower_package_c_i64(c, function) || lower_native_entry(c, function) ||
            lower_unsupported(c, "function without a scalar body");
    }
    if (!lower_byte_lengths(c, f) || !lower_optional_errors(c,f) || !lower_catch_errors(c,f) ||
        !lower_call_arguments(c, f, direct)) return false;
    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *queue = lower_alloc(c, f->block_count, sizeof(*queue));
    if (!seen || !queue) {
        xr_free(seen);
        xr_free(queue);
        return false;
    }
    uint32_t count = 1;
    queue[0] = 0;
    seen[0] = 1;
    uint8_t *reference_uses = NULL;
    bool unit_cells_checked = false;
    bool good = true;
    for (uint32_t at = 0; at < count && good; ++at) {
        uint32_t b = queue[at];
        c->block = b;
        const XrXirInstruction *term = lower_term(c, f, b);
        if (!term) {
            good = false;
            break;
        }
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            c->instruction = i;
            const XrXirInstruction *instruction = &f->instructions[i];
            if (lower_direct_worker_reference(c, block, f, instruction)) {
                if (!lower_reference_uses(c, f, &reference_uses)) { good = false; break; }
                if (lower_unused_scope_reference(c, f, i, reference_uses)) continue;
            }
            if (instruction->op == XR_XIR_SCOPE_BEGIN) continue;
            if (!lower_admit_instruction(c, f, instruction, &unit_cells_checked, &reference_uses)) {
                good = false;
                break;
            }
        }
        if (good && lower_checked_terminator_op(c, term->op) == XR_LIR_OP_INVALID) {
            good = false;
            break;
        }
        uint32_t edges = lower_edge_count(c, f, term), unwind = lower_unwind_block(c, f, b);
        for (uint32_t e = 0; e < edges + (unwind != 0) && good; ++e) {
            uint32_t target = e < edges ? term->targets[e] : unwind - 1;
            if (target >= f->block_count) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked branch");
                good = false;
                break;
            }
            if (!seen[target]) {
                seen[target] = 1;
                queue[count++] = target;
            }
        }
    }
    xr_free(seen);
    xr_free(queue);
    xr_free(reference_uses);
    return good;
}

#include "xlir_lower_closures.inc.c"

#include "xlir_lower_declarations.inc.c"

#include "xlir_lower_slice_facts.inc.c"

#include "xlir_lower_blocks.inc.c"

#include "xlir_lower_scalar.inc.c"

#include "xlir_lower_instructions.inc.c"

#include "xlir_lower_terminators.inc.c"

#include "xlir_lower_entries.inc.c"

/* Calls end their blocks while callee failure facts are unknown, and every
 * copy of a cleanup starts one. Once the module is finished, the edges after
 * callees that cannot fail and the jumps into blocks nothing else enters go
 * away, so owner elision sees each straight run of code whole. *changed
 * reports whether any edge went away. */
enum { LOWER_JOIN_ROUNDS = 8 };
static bool lower_block_join(Lower *c, XrLirFunction *entry, bool *changed) {
    XrLirModule *joined = NULL;
    XrLirStatus status = xr_lir_block_join(c->module, &joined);
    *changed = joined != NULL;
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "block joining failed");
        return false;
    }
    if (!joined) return true;
    XR_DCHECK(entry->module == c->module, "the entry belongs to the joined module");
    xr_lir_module_destroy(c->module);
    c->module = joined;
    entry->module = joined;
    return true;
}

/* Only inspect a finished module. Elision needs a retained String, Array
 * or Map result, and held chains start at String or Array values. With
 * none of those SSA types both projections would rebuild the same module. */
static bool lower_has_consumable_values(const XrLirModule *module) {
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrLirFunctionData *function = &module->functions[i];
        if (function->kind == XR_LIR_FUNCTION_EXTERNAL) continue;
        for (uint32_t v = 0; v < function->value_count; ++v) {
            XrLirType type = function->values[v].type;
            if (type == XR_LIR_STRING || type == XR_LIR_ARRAY || type == XR_LIR_MAP_STRING_I64) return true;
        }
    }
    return false;
}

/* Copy bindings above retain unconditionally and blocks drop every remaining
 * owner. The published module shares one reference wherever a copy or its
 * source would otherwise only be dropped; the entry handle follows it. */
static bool lower_elide(Lower *c, XrLirFunction *entry) {
    XrLirModule *elided = NULL;
    XrLirStatus status = xr_lir_owner_elide(c->module, &elided);
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "owner reference elision failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the elided module");
    xr_lir_module_destroy(c->module);
    c->module = elided;
    entry->module = elided;
    return true;
}

/* Local Arrays of fixed scalar elements are held between their aliases, so
 * both backends execute element access through one verified view. */
static bool lower_hold(Lower *c, XrLirFunction *entry) {
    XrLirModule *held = NULL;
    XrLirStatus status = xr_lir_array_hold(c->module, &held);
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "held Array projection failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the held module");
    xr_lir_module_destroy(c->module);
    c->module = held;
    entry->module = held;
    return true;
}

/* Small direct calls expand into their callers, including calls that pass or
 * return managed values. An expansion that does not verify keeps the module
 * as it was: inlining only removes calls, it never decides admission. */
static bool lower_inline(Lower *c, XrLirFunction *entry) {
    XrLirModule *inlined = NULL;
    XrLirStatus status = xr_lir_inline_managed(c->module, &inlined);
    if (status == XR_LIR_OUT_OF_MEMORY) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "call inlining failed");
        return false;
    }
    XR_DCHECK(status == XR_LIR_OK, "managed inlining produces a verified module");
    if (status != XR_LIR_OK || !inlined) return true;
    XR_DCHECK(entry->module == c->module, "the entry belongs to the inlined module");
    xr_lir_module_destroy(c->module);
    c->module = inlined;
    entry->module = inlined;
    return true;
}

/* Repeated pure integer work and held reads inside a block share one result,
 * so both backends execute every equivalent spelling of an expression once.
 * What a block then only takes apart is read where it lies. */
static bool lower_number(Lower *c, XrLirFunction *entry) {
    XrLirModule *numbered = NULL, *result = NULL;
    XrLirStatus status = xr_lir_value_number(c->module, &numbered);
    if (status == XR_LIR_OK) status = xr_lir_part_reads(numbered, &result);
    if (result) xr_lir_module_destroy(numbered);
    else result = numbered;
    if (status != XR_LIR_OK) {
        xr_lir_module_destroy(result);
        c->instruction = UINT32_MAX;
        lower_error(c, status, "value numbering failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the numbered module");
    xr_lir_module_destroy(c->module);
    c->module = result;
    entry->module = result;
    return true;
}

XR_FUNC void xr_lir_lowered_free(XrLirLowered *result) {
    if (!result)
        return;
    xr_lir_module_destroy(result->module);
    *result = (XrLirLowered) {0};
}
XR_FUNC void xr_lir_lower_failure_free(XrLirLowerFailure *failure) {
    if (!failure)
        return;
    xr_free(failure->owned_path);
    *failure = (XrLirLowerFailure) {0};
}

#include "xlir_lower_error_types.inc.c"

typedef enum LowerRootKind {
    LOWER_ROOT_PROGRAM,
    LOWER_ROOT_LOCAL,
    LOWER_ROOT_TEST,
    LOWER_ROOT_TEST_PLAN,
    LOWER_ROOT_STDLIB_EXPORT
} LowerRootKind;

static bool lower_test_session_error(const Lower *c, XrXirType error) {
    if (xir_test_failure_type(c->source->types, error)) return true;
    const XrXirTypeNode *bound = xr_xir_type_node(c->source->types, error);
    if (!bound || bound->kind != XR_XIR_TYPE_UNION || !bound->parameters || bound->parameter_count < 2)
        return false;
    bool test_failure = false;
    for (uint32_t i = 0; i < bound->parameter_count; ++i) {
        XrXirType member = bound->parameters[i].type;
        if (!lower_is_reportable_error_enum(c, member)) return false;
        test_failure |= xir_test_failure_type(c->source->types, member);
    }
    return test_failure;
}

/* A timed suspend is confined to a verified scalar timer wrapper. The DFS
 * in lower_order rejects cyclic callers and both backends recheck the leaf. */
static bool lower_test_timer(const Lower *c, const XrXirFunction *test) {
    bool timer = false;
    for (uint32_t n = 0; n < test->instruction_count; ++n) {
        const XrXirInstruction *op = &test->instructions[n];
        switch (op->op) {
        case XR_XIR_CONST_INT: case XR_XIR_CONST_BOOL: case XR_XIR_PRINT:
        case XR_XIR_CLEANUP_ENTER: case XR_XIR_CLEANUP_EXIT:
        case XR_XIR_CLEANUP_ABANDON: case XR_XIR_UNWIND:
        case XR_XIR_BRANCH: case XR_XIR_JUMP: case XR_XIR_RETURN: break;
        case XR_XIR_CALL:
            if (!lower_sleep_call(c->source, op)) return false;
            timer = true;
            break;
        default: return false;
        }
    }
    return timer;
}

static bool lower_test_role(Lower *c, uint32_t function, XrXirTestRole role, bool session, bool automatic_deadline) {
    const XrXirDeclarations *d = c->source->declarations;
    if (function >= c->source->function_count || !d->functions ||
        role < XR_XIR_TEST_ROLE_TEST || role > XR_XIR_TEST_ROLE_AFTER_EACH ||
        d->functions[function].module != d->root_module ||
        d->functions[function].test_role != (uint32_t)role) {
        lower_error(c, XR_LIR_INVALID_ARGUMENT, "expected a root-module @test declaration");
        return false;
    }
    if (role == XR_XIR_TEST_ROLE_SKIP) return true;
    c->function = function;
    const XrXirFunction *test = &c->source->functions[function];
    if (d->functions[function].test_timeout_milliseconds && !automatic_deadline)
        return lower_unsupported(c, "test-role startup with a deadline");
    if (automatic_deadline) {
        XrXirFunctionEffects control;
        if (!session || role != XR_XIR_TEST_ROLE_TEST ||
            !d->functions[function].test_timeout_milliseconds ||
            xr_xir_compile_specialization_control(c->request->closed, function, &control) != XR_XIR_OK ||
            (control.suspend != XR_XIR_EFFECT_NONE &&
                (control.suspend != XR_XIR_EFFECT_MAY || !lower_test_timer(c, test))) ||
            !xir_test_failure_type(c->source->types, test->error_type))
            return lower_unsupported(c, "test deadline requires a synchronous action throwing only TestFailure");
    }
    if (test->parameter_count || test->result != XR_XIR_UNIT || !test->block_count ||
        !(session ? lower_test_session_error(c, test->error_type) :
            xir_test_failure_type(c->source->types, test->error_type)))
        return lower_unsupported(c, "test-role startup signature or typed errors");
    return true;
}

#include "xlir_lower_settle_loans.inc.c"
/* The tests that a program is lowered for, and the function that it then
 * starts with, which a plan of several tests does not have. */
static bool lower_test_roots(Lower *c, uint32_t selected, LowerRootKind root_kind, const XrLirTestBinding *roles,
    uint32_t role_count, uint32_t *program_entry) {
    if (root_kind == LOWER_ROOT_TEST) {
        *program_entry = selected;
        return lower_test_role(c, selected, XR_XIR_TEST_ROLE_TEST, false, false);
    }
    if (root_kind != LOWER_ROOT_TEST_PLAN) return true;
    if (role_count > c->source->function_count || (role_count && !roles)) {
        lower_error(c, XR_LIR_INVALID_ARGUMENT, "invalid test role inventory");
        return false;
    }
    for (uint32_t i = 0; i < role_count; ++i)
        if (!lower_test_role(c, roles[i].function, roles[i].role, true, roles[i].automatic_deadline)) return false;
    c->function = c->source->declarations->modules[0].initializer;
    *program_entry = UINT32_MAX;
    return true;
}
static XrLirStatus lower_checked(const XrLirLowerRequest *request, uint32_t selected, LowerRootKind root_kind,
                               XrLirTestBinding *roles, uint32_t role_count, XrLirLibraryEntry library,
                               XrLirLowered *output, XrLirLowerFailure *failure) {
    if (!request || !request->closed || !request->snapshot || !output || output->module ||
        output->entry.module || output->entry.id || (failure && failure->owned_path))
        return XR_LIR_INVALID_ARGUMENT;
    if (failure)
        *failure = (XrLirLowerFailure) {0};
    Lower c = {.request = request,
               .source = xr_xir_compile_artifact_module(request->closed),
               .failure = failure,
               .library = library,
               .instruction = UINT32_MAX};
    const XrXirModule *source = c.source;
    if (!source || source->stage != XR_XIR_CHECKED || source->linkage_kind != XR_XIR_PROGRAM ||
        !source->declarations)
        return lower_error(&c, XR_LIR_INVALID_ARGUMENT,
                           "source-backed Closed Checked program required");
    if (library.symbol && library.function >= source->function_count)
        return lower_error(&c, XR_LIR_INVALID_ARGUMENT, "invalid compiled library function");
    bool local = root_kind == LOWER_ROOT_LOCAL;
    bool exporting = root_kind == LOWER_ROOT_STDLIB_EXPORT;
    c.allow_class_calls = !local && !exporting && xir_effect_evidence_is_instance(source);
    const XrXirDeclarations *d = source->declarations;
    c.function = d->modules && d->module_count ? d->modules[0].initializer : d->entry_function;
    if (!d->module_count || !d->modules || d->root_module >= d->module_count ||
        (local && (d->module_count != 1 || d->root_module != 0 || d->slot_count ||
                   d->modules[0].dependency_count)))
        return lower_unsupported(&c, "module imports, slots or receiving storage"), c.status;
    if (d->entry_function >= source->function_count ||
        d->modules[0].initializer >= source->function_count)
        return lower_error(&c, XR_LIR_VERIFY_ERROR, "invalid Checked program entry");
    if (exporting && (selected >= source->function_count ||
            d->functions[selected].module != d->root_module ||
            !d->functions[selected].exported || d->functions[selected].method_kind != XR_XIR_NON_MEMBER ||
            d->functions[selected].native_callable ||
            d->functions[selected].capture_owner ||
            (source->generics && source->generics[selected].parameter_count)))
        return lower_unsupported(&c, "standard library export root"), c.status;
    uint32_t program_entry = d->entry_function;
    if (!lower_error_questions(&c) ||
        !lower_test_roots(&c, selected, root_kind, roles, role_count, &program_entry) ||
        !lower_build(&c, xr_lir_module_create(NULL, &c.module))) {
        lower_modules_free(&c);
        return c.status;
    }
    /* The export uses the same import authority as a program. There is no
     * module instance to construct or to receive slot references. */
    bool settled = lower_settle_loans(&c);
    source = c.source;
    if (!settled || !lower_map_literals(&c) ||
        !lower_modules(&c, xr_xir_compile_artifact_context(request->closed)) ||
        (!exporting && !lower_initializer_errors(&c)) ||
        (local && c.initializer_errors && !lower_unsupported(&c,"typed module startup in local evaluation")) ||
        !lower_error_types(&c) ||
        (!exporting && (!lower_state_layout(&c) || !lower_state_publications(&c)))) {
        lower_free_error_plans(&c);
        lower_modules_free(&c);
        xr_lir_module_destroy(c.module);
        lower_settled_free(c.settled, source->function_count);
        return c.status;
    }
    c.functions = lower_alloc(&c, source->function_count, sizeof(*c.functions));
    c.bodies = lower_alloc(&c, source->function_count, sizeof(*c.bodies));
    c.function_flags = lower_alloc(&c, source->function_count, 1);
    c.queue = lower_alloc(&c, source->function_count, sizeof(*c.queue));
    uint8_t *direct = lower_alloc(&c, source->function_count, 1);
    bool good = c.functions && c.bodies && c.function_flags && c.queue && direct;
    if (exporting) {
        good = good && lower_mark(&c, selected);
    } else {
        for (uint32_t m = 0; m < c.initialization_count && good; ++m)
            good = lower_mark(&c, d->modules[c.module_order[m]].initializer);
        if (good && program_entry != UINT32_MAX) good = lower_mark(&c, program_entry);
        for (uint32_t i = 0; i < role_count && good; ++i) {
            if (roles[i].role == XR_XIR_TEST_ROLE_SKIP) continue;
            good = lower_mark(&c, roles[i].function);
            if (good && roles[i].automatic_deadline)
                c.function_flags[roles[i].function] |= LOWER_TEST_DEADLINE;
        }
    }
    for (uint32_t at = 0; at < c.queued && good; ++at)
        good = lower_admit_function(&c, c.queue[at], direct);
    if (good) good = lower_iterator_plan(&c) && lower_closures(&c);
    if (good) good = lower_consumed_inventory(&c, direct);
    xr_free(direct);
    if (good && local)
        good = lower_local_pure(&c, selected);
    for (uint32_t s = 0; s < c.state_layout.slot_count; ++s) {
        c.arrays |= c.state_layout.slots[s].payload == XR_LIR_ARRAY;
        const XrLirType payload = c.state_layout.slots[s].payload;
        c.maps |= xr_lir_hash_type(c.module, payload);
        /* A change goes through a reference to the slot, and the catalog has a
         * row only for a reference type that exists when it is installed. */
        XrLirType reference = XR_LIR_TYPE_INVALID;
        if (good && xr_lir_hash_table_type(c.module, payload))
            good = lower_build(&c, xr_lir_value_ref_type(c.module, payload, &reference));
    }
    /* A selected aggregate can receive an inline Array field even when no
     * instruction in the program performs an Array operation. */
    c.arrays |= c.module->inline_array_count != 0;
    if (good && c.views) {
        uint32_t flags = (c.displays ? XR_LIR_SLICE_LIBRARY_DISPLAY : 0) |
            (c.string_appends ? XR_LIR_SLICE_LIBRARY_STRING : 0) |
            (c.ranges ? XR_LIR_SLICE_LIBRARY_RANGE : 0) | (c.maps ? XR_LIR_SLICE_LIBRARY_MAP : 0) |
            (c.lossy_utf8 ? XR_LIR_SLICE_LIBRARY_LOSSY_UTF8 : 0);
        good = lower_build(&c, xr_lir_slice_library_catalog_install(c.module, flags));
    } else if (good && c.maps)
        good = lower_build(&c, xr_lir_map_catalog_install(c.module, c.views, c.arrays, c.displays, c.string_appends, c.ranges));
    else if (good && c.ranges)
        good = lower_build(&c, xr_lir_range_catalog_install(c.module, c.views, c.arrays, c.displays, c.string_appends));
    else if (good && c.string_appends)
        good = lower_build(&c, xr_lir_string_catalog_install(c.module, c.views, c.arrays, c.displays));
    else if (good && c.displays)
        good = lower_build(&c, xr_lir_display_catalog_install(c.module, c.views, c.arrays));
    else if (good && c.arrays)
        good = lower_build(&c, xr_lir_array_catalog_install(c.module));
    if (good && c.state_layout.slot_count)
        good = lower_build(&c, xr_lir_set_state_layout(c.module, &c.state_layout));
    if (good && library.symbol && lower_active(&c, library.function)) {
        static const XrLirType parameters[] = {XR_LIR_F64, XR_LIR_F64, XR_LIR_F64};
        const XrLirFunctionSpec spec = {.name=library.symbol, .name_length=strlen(library.symbol),
            .parameters=parameters, .parameter_count=3, .result=XR_LIR_F64,
            .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=XR_LIR_EXTERN_LIBRARY_F64_TERNARY};
        good = lower_build(&c, xr_lir_declare_function(c.module, &spec, &c.library_call));
    }
    if (good && request->overflow_checks != XR_OVERFLOW_CHECKS_OFF) {
        static const XrLirType parameters[] = {XR_LIR_I64, XR_LIR_I64, XR_LIR_I64};
        const XrLirFunctionSpec spec = {.name="xrt_overflow_check", .name_length=sizeof("xrt_overflow_check") - 1,
            .parameters=parameters, .parameter_count=3, .result=XR_LIR_UNIT,
            .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=XR_LIR_EXTERN_OVERFLOW_CHECK};
        good = lower_build(&c, xr_lir_declare_function(c.module, &spec, &c.overflow_check));
    }
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        if (lower_active(&c, f))
            good = lower_declare(&c, f);
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        good = lower_declare_consuming(&c, f);
    XrLirFunction entry = {0};
    XrLirFunction *test_actions = NULL;
    if (good && role_count) {
        test_actions = lower_alloc(&c, role_count, sizeof(*test_actions));
        good = test_actions != NULL;
        for (uint32_t i = 0; i < role_count && good; ++i)
            if (roles[i].role != XR_XIR_TEST_ROLE_SKIP)
                good = lower_test_action(&c, roles[i].function, &test_actions[i]);
    }
    /* Slice contracts refer to the final function directory. Declare the
     * ordinary entry before receiving them; no source body is executed here. */
    if (good && c.views && !local && !exporting) good = lower_wrapper(&c, program_entry, &entry);
    for (uint32_t f = 0; good && f < source->function_count; ++f) {
        if (!lower_active(&c, f)) continue;
        const XrXirFunction *function = &source->functions[f];
        LowerFunction context = {.owner=&c, .source=function};
        for (uint32_t i = 0; good && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            XrXirType optional = lower_nullable_equality_type(&context, op);
            if (optional != XR_XIR_UNIT) good = lower_define_nullable_equality(&c, optional);
        }
    }
    if (good && c.views && c.class_calls) good = lower_prepare_class_dispatch(&c);
    if (good) good = lower_error_adapters(&c) && lower_task_workers(&c) && lower_slice_effects(&c);
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        if (lower_active(&c, f) && !lower_core_assertion(&c, f))
            good = lower_function(&c, f);
    if (good && (local || exporting))
        entry = c.functions[selected];
    else if (good && !entry.id)
        good = lower_wrapper(&c, program_entry, &entry);
    if (good)
        good = lower_build(&c, xr_lir_module_finish(c.module, NULL));
    /* A callee's own copies count as failure points until elision removes
     * them, so removing its callers' edges waits for the next round. A
     * remaining edge only costs a status test. */
    bool joined = false;
    if (good)
        good = lower_block_join(&c, &entry, &joined);
    bool consumable = good && lower_has_consumable_values(c.module);
    if (consumable)
        good = lower_elide(&c, &entry);
    for (uint32_t round = 0; good && consumable && round < LOWER_JOIN_ROUNDS; ++round) {
        good = lower_block_join(&c, &entry, &joined);
        if (!good || !joined) break;
        good = lower_elide(&c, &entry);
    }
    if (good && consumable)
        good = lower_hold(&c, &entry);
    if (good && request->inline_calls)
        good = lower_inline(&c, &entry) && lower_block_join(&c, &entry, &joined);
    if (good)
        good = lower_number(&c, &entry);
    XR_DCHECK(!good || c.status == XR_LIR_OK, "only a complete successful module is published");
    if (good && c.status != XR_LIR_OK) good = false;
    if (good) {
        /* String elision retains function ordinals in the new module. */
        for (uint32_t i = 0; i < role_count; ++i)
            roles[i].function = roles[i].role == XR_XIR_TEST_ROLE_SKIP ? UINT32_MAX :
                test_actions[i].id - 1;
        *output = (XrLirLowered) {c.module, entry};
        c.module = NULL;
    }
    xr_free(test_actions);
    xir_compile_view_root_resolver_free(c.pointer_roots);
    xr_lir_module_destroy(c.module);
    xr_free(c.functions);
    xr_free(c.bodies);
    xr_free(c.nullable_equal);
    xr_free(c.formal_states);
    xr_free(c.consumed);
    xr_free(c.consuming);
    xr_free(c.closure_types);
    xr_free(c.error_adapters);
    for (uint32_t n = 0; c.argument_bounds && n < source->function_count; ++n) xr_free(c.argument_bounds[n]);
    xr_free(c.argument_bounds);
    if (c.direct_refs) {
        for (uint32_t f=0; f<source->function_count; ++f) xr_free(c.direct_refs[f]);
        xr_free(c.direct_refs);
    }
    if (c.byte_lengths) {
        for (uint32_t f = 0; f < source->function_count; ++f) xr_free(c.byte_lengths[f]);
        xr_free(c.byte_lengths);
    }
    lower_free_error_plans(&c);
    if (c.closures) {
        for (uint32_t f = 0; f < source->function_count; ++f) xr_free(c.closures[f]);
        xr_free(c.closures);
    }
    xr_free(c.function_flags);
    xr_free(c.queue);
    lower_modules_free(&c);
    lower_settled_free(c.settled, source->function_count);
    return good ? XR_LIR_OK : (c.status == XR_LIR_OK ? XR_LIR_VERIFY_ERROR : c.status);
}

XR_FUNC XrLirStatus xr_lir_lower_program_checked(const XrLirLowerRequest *request,
                                                 XrLirLowered *output, XrLirLowerFailure *failure) {
    return xr_lir_lower_program_with_archive(request, (XrLirLibraryEntry){0}, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_program_with_archive(const XrLirLowerRequest *request,
    XrLirLibraryEntry library, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, 0, LOWER_ROOT_PROGRAM, NULL, 0, library, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_test_checked(const XrLirLowerRequest *request, uint32_t selected,
                                              XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_TEST, NULL, 0, (XrLirLibraryEntry){0}, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_test_plan_checked(const XrLirLowerRequest *request,
    XrLirTestBinding *roles, uint32_t count, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, 0, LOWER_ROOT_TEST_PLAN, roles, count, (XrLirLibraryEntry){0}, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_local_checked(const XrLirLowerRequest *request, uint32_t selected,
                                               XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_LOCAL, NULL, 0, (XrLirLibraryEntry){0}, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_stdlib_export_checked(const XrLirLowerRequest *request,
    uint32_t selected, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_STDLIB_EXPORT, NULL, 0, (XrLirLibraryEntry){0}, output, failure);
}
