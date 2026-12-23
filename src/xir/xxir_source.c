/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source.c - Declaration checking directly into typed Built XIR
 *
 * KEY CONCEPT:
 *   Source names are resolved before lowering and never rediscovered at runtime.
 */
#include "xxir_type_layout.h"
#include "xxir_nominal_access.h"
#include "xxir_overflow.h"
#include "xxir_source.h"
#include "xxir_test_failure.h"
#include "xxir_json_codec_selection.h"
#include "xxir_display.h"
#include "xxir_format.h"
#include "xxir_stringable_internal.h"
#include "../hir/xhir_items.h"
#include "xxir_typed_body.h"
#include "xxir_escape.h"
#include "xxir_typed_tuple.h"
#include "xxir_typed_nominal.h"
#include "xxir_typed_nominal_source.h"
#include "xxir_typed_collection.h"
#include "xxir_source_corpus.h"
#include "xxir_map.h"
#include "xxir_ctfe.h"
#include "xxir_ctfe_batch_internal.h"
#include "xxir_source_instance_internal.h"
#include "xxir_source_comptime_instances_internal.h"
#include "xxir_literal_internal.h"
#include "../base/xsha256.h"
#include "xxir_internal.h"
#include "xxir_operand_roles.h"
#include "xxir_library_catalog.h"
#include "xxir_constraint_proof.h"
#include "xxir_constraint_proof_internal.h"
#include "xxir_hashable_internal.h"
#include "xxir_view_types_internal.h"
#include "xxir_implementation.h"
#include "xxir_implementation_verify.h"
#include "../types/xty_interface_members.h"
#include "xxir_initialization.h"
#include "xxir_source_query_internal.h"
#include "xxir_generic.h"
#include "../types/xty_pool.h"
#include "xxir_internal_storage.h"
#include "../types/xty_data_union.h"
#include "../types/xty_json_domain.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "xxir_class_method_internal.h"
#include "xxir_pointer.h"
#include "../types/xty_task_result.h"
#include "../types/xty_nominal.h"
#include "xxir_float.h"
#include "xxir_typed_literal.h"
#include "xxir_typed_conversion.h"
#include "xxir_typed_binary.h"
#include "xxir_typed_conditional.h"
#include "xxir_typed_unary.h"
#include "xxir_typed_boolean.h"
#include "xxir_typed_cast.h"
#include "xxir_typed_nullable.h"
#include "../types/xcompile_memory.h"
#include "../shared/xnative_declaration.h"
#include "../shared/xr_core_intrinsic.h"
#include "../shared/xr_type_names_core.h"
#include "../module/xmodule_graph.h"
#include "../module/xlockfile.h"
#include "../module/xnative_package.h"
#include "../toolchain/xcompiler_session.h"
#include "../toolchain/xcompiler_arena_backing.h"
#include "../os/os_file_read.h"
#include "xxir_source_syntax.h"
#include "../frontend/xdiag_fmt.h"
#include "../base/xmalloc.h"
#include <stdio.h>
#include <limits.h>

#include "xxir_construction.h"

typedef struct SourceMemory { struct SourceMemory *next; struct SourceMemory **previous; } SourceMemory;
typedef enum SourceKind { SOURCE_SLOT, SOURCE_UNIT_SLOT, SOURCE_FUNCTION, SOURCE_MODULE, SOURCE_IMPORT, SOURCE_LOCAL, SOURCE_UNIT_LOCAL, SOURCE_NOMINAL, SOURCE_INTERFACE, SOURCE_PENDING } SourceKind;
typedef struct SourceFact SourceFact;
typedef struct SourceEpoch SourceEpoch;
typedef struct SourceConditionFlow SourceConditionFlow;
/* Borrowed from this Source replay's checked comptime site. */
typedef struct SourceConstantObject {
    const XrXirValue *value;
    bool is_null;
} SourceConstantObject;

typedef struct SourceName {
    struct SourceName *next;
    const char *name, *imported;
    SourceNode *node;
    SourceKind kind;
    uint32_t index, module;
    XrXirType type;
    bool mutable, construction, declared_const;
    bool direct_borrowed; /* Physical local SSA storage, never language immutability. */
    uint32_t declaration;
    bool inferred;
    bool checked_library;
    uint32_t reader;
    bool hidden;
    uint32_t debug_function, debug_binding;
    uint32_t hir_item,binding_function;
    XrXirTypedBodyBinding typed_binding;
    XrParamMode declared_mode;
    XrXirType annotation;
    bool has_annotation,is_parameter;
    XrXirConstantKey constant_key;
    SourceConstantObject constant_object;
    int64_t static_integer;
    bool has_static_integer;
    struct SourceName *initializer_locals;
    struct SourceName *const_origin; /* Original declaration of a captured const. */
} SourceName;
/* SOURCE_UNIT_LOCAL is an initialized logical declaration with no runtime
 * payload. Its index is never an executable value or a capture ordinal.
 * SOURCE_PENDING reserves a nested function name for its whole block before the
 * declaration runs, so an earlier use fails instead of resolving to an outer name. */
static bool source_local_name(const SourceName *name) {
    return name && (name->kind == SOURCE_LOCAL || name->kind == SOURCE_UNIT_LOCAL);
}
static bool source_name_ready(const SourceName *name) {
    return name && (name->kind == SOURCE_UNIT_LOCAL || name->kind == SOURCE_UNIT_SLOT ||
        ((name->kind == SOURCE_LOCAL || name->kind == SOURCE_SLOT) && name->type != XR_XIR_UNIT) ||
        (name->kind == SOURCE_LOCAL && name->mutable && name->type == XR_XIR_UNIT));
}
typedef struct SourceErrorContext SourceErrorContext;
typedef struct SourceErrorEdge SourceErrorEdge;
/* `infer_result` leaves a callable context's result open so a closure's own body decides it. */
typedef struct SourceExpectedType { bool present; XrXirType type; bool infer_result, inferred; } SourceExpectedType;
typedef struct SourceInteger { bool present, negative; uint64_t magnitude; } SourceInteger;

typedef struct SourceDecimal { SourceNode *node; bool negative; } SourceDecimal;



/* `static_type` is the expression's own checked type before any contextual
 * conversion. A data-union conversion rewrites `type` to the union, which would
 * otherwise erase the first-member fact module storage must decide on. */
typedef struct SourceValue { uint32_t id; XrXirType type, static_type; XrXirTypedBodyPlace place; } SourceValue;
typedef struct SourceBlockReference { uint32_t owner, identity; } SourceBlockReference;

typedef enum SourceTermState { SOURCE_TERM_UNRESOLVED, SOURCE_TERM_CHECKING, SOURCE_TERM_GROUND, SOURCE_TERM_FAILED, SOURCE_TERM_DISCARDED } SourceTermState;
typedef struct SourceExpressionPlan {
    struct SourceExpressionPlan *parent, *left, *right, *condition;
    XrXirTypedConditional *conditional;
    struct SourceMatchPlan *match;

    XrXirTypedBinary *binary;
    union { struct SourceTuplePrefix *tuple_prefix; struct SourceCallProjection *call_projection; };
    SourceNode *syntax;
    SourceName *binding;
    uint32_t owner, identity;
    SourceExpectedType expected;
    SourceExpectedType task_element_context;
    SourceExpectedType collection_expected;
    SourceBlockReference entry, exit;
    SourceTermState state;
    bool type_ready, conversion_ready, statement_match, collection_element;
    XrXirType ground_type;
    XrXirTypedConversion conversion;
    /* One checked read owns the automatic-layer claims. They are never a
     * property of a runtime value and never cross calls, conversions or phi. */
    XrXirType read_declared, read_member;
    uint32_t read_prefix, read_claims, present_prefix;
    SourceName *read_binding;
    uint64_t read_epoch;
    SourceInteger integer;
    SourceDecimal decimal;
    XrXirTypedLiteral numeric;
    SourceValue value;
    SourceConditionFlow *condition_flow,*planning_flow;
} SourceExpressionPlan;
typedef struct SourceExpressionStorage {
    struct SourceExpressionStorage *next;
    uint32_t count;
    bool binary_started;
    XrXirTypedBinary *binary_spare;
    SourceExpressionPlan expressions[32];
} SourceExpressionStorage;
typedef struct SourceRootValue { uint8_t kind; XrXirType declared; uint32_t peer; } SourceRootValue;
typedef struct SourceInstructionRecipe {
    XrXirInstruction instruction;
    uint32_t owner, value;
    SourceRootValue root;
    XrXirSourceDebugPoint debug;
    uint32_t lexical_scope, lexical_statement, lexical_parent_statement;
    /* One plus the frontier that this exit returns to, or zero. The cleanups
     * registered above it are copied in front of the target at emission. */
    uint32_t leave;
    /* One plus the error value that this exit carries to a handler, or zero. */
    uint32_t error;
} SourceInstructionRecipe;
typedef struct SourceBlockRecipe {
    XrXirBlock block;
    uint32_t frontier, owner, identity, runtime;
    struct SourceCleanupCopy *copy; /* The copied cleanup that this block is part of. */
    bool unwinding; /* Leads from one cleanup of a cancelled wait to the next. */
} SourceBlockRecipe;
typedef struct SourceRecipeStorage { struct SourceRecipeStorage *next; } SourceRecipeStorage;
typedef struct SourceThrowRecipe {
    struct SourceThrowRecipe *next;
    uint32_t instruction,operand;
} SourceThrowRecipe;
#include "xxir_source_handler_types.inc.c"
typedef struct SourceLocalHandler {
    struct SourceLocalHandler *previous;
    const XrXirType *types;
    const bool *complete;
    uint32_t count;
    bool infer_binding;
    XrXirType incoming;
} SourceLocalHandler;

typedef struct SourceTryRegion {
    struct SourceTryRegion *parent,*next;
    SourceNode *node;
    bool throwing;
} SourceTryRegion;
typedef struct SourcePendingError {
    struct SourcePendingError *next;
    SourceLocalHandler *handler;
    SourceNode *node;
    uint32_t target;
    const XrXirType *arguments;
    uint32_t argument_count;
    bool asserted;
    SourceTryRegion *try_region;
    bool cleanup;
} SourcePendingError;
typedef enum SourceInitializerState {
    SOURCE_INITIALIZER_UNPREPARED,
    SOURCE_INITIALIZER_PREPARING,
    SOURCE_INITIALIZER_PREPARED,
    SOURCE_INITIALIZER_READY
} SourceInitializerState;
typedef struct SourceHirProjection {
    struct SourceHirProjection *next;
    XrXirTypedBodyUse use;
    uint32_t value,recipe,block,formal,argument;
    XrXirType type;
    bool instruction,has_value,defaulted;
    /* Free slots following this record in its fixed recipe allocation.
     * Restoring a saved list head also restores its allocation cursor. */
    uint8_t spare;
} SourceHirProjection;
_Static_assert(_Alignof(SourceMemory)>=_Alignof(SourceRecipeStorage) &&
    _Alignof(SourceRecipeStorage)>=_Alignof(SourceHirProjection) &&
    sizeof(SourceRecipeStorage)%_Alignof(SourceHirProjection)==0,
    "recipe storage must align typed projection records");
_Static_assert(_Alignof(SourceRecipeStorage)>=_Alignof(SourceExpressionStorage) &&
    _Alignof(SourceRecipeStorage)>=_Alignof(XrXirTypedBinary),
    "recipe storage must align expression blocks and binary records");
/* One scope, full expression or binding of the source, and what it stands in.
 * A scope and an expression name the one around them. A binding names its value
 * and the scope of its declaration. The plan of the releases reads from these
 * notes how long a value lives. */
typedef enum SourceNestingKind { SOURCE_NESTING_SCOPE, SOURCE_NESTING_EXPRESSION, SOURCE_NESTING_BINDING } SourceNestingKind;
typedef struct SourceNesting {
    struct SourceNesting *next;
    uint32_t block, name, within;
    SourceNestingKind kind;
} SourceNesting;

/* A registered cleanup and the blocks built from its body. The blocks and
 * recipes are contiguous. `exit` ends the body, or is UINT32_MAX when control
 * never reaches its end. */
typedef struct SourceCleanup {
    struct SourceCleanup *next;
    uint32_t marker, parent;
    uint32_t first_block, block_count, first, count, exit;
    uint32_t scope; /* The lexical scope that registered it. */
    /* Where its first copy starts, or UINT32_MAX when no exit runs it. */
    uint32_t copy_block, copy_first;
    uint32_t unit_return; /* The block that returns nothing behind it. */
    /* The copied cleanup that registered it, or NULL for the function itself. */
    struct SourceCleanupCopy *within;
    /* A task scope does not run its template for a cancelled wait. This block
     * joins the group instead, and that jump follows a join without an error.
     * UINT32_MAX for every other cleanup and when nothing in the scope waits. */
    uint32_t unwind_join, unwind_jump;
    uint32_t unwind; /* Where a cancelled wait behind it continues, once known. */
} SourceCleanup;

/* A copied cleanup owns its scopes and full expressions. Their identities carry
 * this bit and index the tables of their function. */
#define SOURCE_NAME_COPY UINT32_C(0x80000000)
typedef struct SourceScopeCopy { uint32_t original, parent; } SourceScopeCopy;

typedef struct SourceFullExpression {
    /* Each enclosing emitter saves its own pair across nested expression
     * emission. Recipes only observe the current pair. */
    uint32_t statement, parent_statement;
} SourceFullExpression;
typedef struct SourceFunction {
    XrXirLiteral *call_parameter_names;
    /* The body only creates and returns its generator's Iterator. */
    bool generator_factory;
    bool call_parameter_namespace;
    XrXirTypedBodyScope typed_scope;
    SourceHirProjection *typed_projections;
    SourceNesting *nestings;
    SourceFullExpression expression;
    /* Unused slots following nestings. A body snapshot restores both. */
    uint8_t nesting_spare;
    SourceNode *node, *type_owner;
    const SourceNode *no_closure_writes; /* Exact body proved free of closure writes by N-11.4. */
    bool checked_library;
    const XrXirFunctionEffectContract *library_effect;
    SourceGenericParameter **type_parameters;
    uint32_t type_parameter_count;
    bool infer_result, saw_return, constructor_captured, constructor_shared;
    uint32_t module, count, capacity;
    XrXirType *parameters;
    uint32_t *operands, operand_count, operand_capacity;
    uint32_t type_capacity;
    SourceBlockRecipe *blocks;
    uint32_t block_count, block_capacity, frontier, lexical_depth;
    SourceCleanup *cleanups;
    uint32_t cleanup_depth; /* Nonzero while a cleanup body is being built. */
    SourceScopeCopy *scope_copies;
    uint32_t scope_copy_count, scope_copy_capacity;
    uint32_t statement_copies;
    SourceBlockReference current_block;
    SourceInstructionRecipe *recipes;
    SourceRecipeStorage *recipe_storage;
    bool region_sealed;
    const XrXirSourceDebugPoint *debug_points;
    SourceThrowRecipe *throw_recipes;
    XrXirSourceDebugThrow *debug_throws;
    uint32_t throw_count;
    SourceHandlerRecipe *handler_recipes;
    SourceRouteRecipe *route_recipes;
    XrXirSourceDebugHandler *debug_handlers;
    XrXirSourceDebugRoute *debug_routes;
    uint32_t handler_count, route_count;
    XrXirSourceDebugBinding *debug_bindings;
    uint32_t debug_binding_count, debug_binding_capacity;
    SourceRootValue *root_values;
    bool *root_captures; uint32_t root_capture_count;
    const char **root_capture_names;
    XrXirEffectParameter *effect_parameters;
    XrXirRootTerm *effect_terms;
    XrXirRootValueIdentity *effect_values;
    XrXirEffectCallBinding *effect_bindings;
    uint32_t effect_value_capacity, effect_binding_capacity;
    SourceExpressionStorage *expressions;
    uint32_t expression_count;
    uint32_t declaration, generic_owner, parameter_scope;
    /* Written declaration of a generated callable factory. Execution/debug
     * retain their separate synthetic declaration above. */
    uint32_t call_declaration;
    uint32_t *constructor_places;
    uint32_t constructor_stage;
    bool constructor_super;
    SourceNode *default_expression;
    SourceErrorContext *error_context;
    SourceLocalHandler *local_handler, *catch_inference_boundary;
    SourceTryRegion *active_try,*try_regions;
    bool infer_errors, infer_initializer;
    uint32_t unsafe_depth;
    SourceInitializerState initializer_state;
    XrXirType initializer_seed, initializer_bound;
    SourcePendingError *pending_errors;
    XrXirInitializationRegion *initialization_regions, *initialization_parent;
} SourceFunction;
typedef struct SourcePatch { struct SourcePatch *next; uint32_t instruction; } SourcePatch;
typedef struct SourceLoop {
    struct SourceLoop *parent;
    SourcePatch *breaks, *continues;
    uint32_t frontier;
    XrXirTypedBodyScope lexical_scope;
    const char *label;
} SourceLoop;
typedef struct SourceTaskScope {
    struct SourceTaskScope *parent; uint32_t function; SourceValue group; SourceLocalHandler *handler;
    XrXirType body_error;
    XrXirType child_error;
    uint32_t begin,mode;
    uint32_t frontier, outer; /* With this scope's cleanup, and without it. */
    SourceErrorContext *error_context;
} SourceTaskScope;
struct SourceErrorEdge {
    struct SourceErrorEdge *next;
    uint32_t block, jump;
    SourceValue value;
    uint32_t input, source, producer;
};
struct SourceErrorContext {
    SourceErrorEdge *edges;
    uint32_t count, frontier;
    SourceHandlerRecipe *route;
    bool asserted;
    XrXirSourceRange assertion;
};

typedef struct SourceTypeScope {
    bool active;
    SourceNode *node;
    SourceGenericParameter **parameters;
    uint32_t count, generic_owner;
    uint32_t interface_member;
} SourceTypeScope;
typedef struct SourceRootFlow SourceRootFlow;
typedef struct SourceRootQuery {
    struct SourceRootQuery *next, *pending;
    uint32_t function, value, record;
    bool expression, cell;
} SourceRootQuery;
typedef struct SourceLibraryUnit SourceLibraryUnit;
typedef struct SourceSemanticEnvironment SourceSemanticEnvironment;
typedef struct SourceComptimeSite SourceComptimeSite;
typedef struct SourceInstanceBatch {
    const XirCtfeInstanceView *views;
    uint32_t *providers;
    uint32_t count;
} SourceInstanceBatch;
typedef struct SourceMaterialization SourceMaterialization;
#include "xxir_source_context.inc.c"
static bool source_semantic_capture(SourceContext *ctx,SourceSemanticEnvironment **output);
static const XrXirModule *source_history_module(SourceContext *ctx,const SourceHistoryUnit *unit);
static SourceName *source_history_name(SourceContext *ctx,const char *name);
typedef enum SourceBindingAccessor { SOURCE_ACCESS_READ, SOURCE_ACCESS_WRITE, SOURCE_ACCESS_PUSH } SourceBindingAccessor;
static bool source_history_binding_push(SourceContext *ctx,const SourceName *symbol,SourceValue input,SourceValue *value);

static XrXirModule source_module_view(SourceContext *ctx, XrXirDeclarations *declarations) {
    *declarations = (XrXirDeclarations){ctx->modules,ctx->module_count,ctx->identities,
        ctx->slots,ctx->slot_count,ctx->literals,ctx->literal_count,
        ctx->linkage_kind == XR_XIR_LIBRARY ? UINT32_MAX : (uint32_t)ctx->graph->entry_index,
        ctx->linkage_kind == XR_XIR_LIBRARY ? UINT32_MAX : ctx->entry_function,
        ctx->implementations.count ? &ctx->implementations : NULL,ctx->map_literals,ctx->map_literal_count,
        ctx->parameter_names,ctx->parameter_name_count,ctx->hashable_witnesses,ctx->hashable_witness_count,
        {ctx->type_bindings[XR_XIR_BIND_NOMINAL],ctx->type_bindings[XR_XIR_BIND_INTERFACE]}};
    return (XrXirModule){XR_XIR_BUILT,ctx->functions,ctx->function_count,declarations,
        ctx->has_generics ? ctx->generics : NULL,
        ctx->types.count || ctx->types.nominals || ctx->types.interfaces ? &ctx->types : NULL,ctx->effect_evidence,ctx->linkage_kind,
        ctx->defaults.count ? &ctx->defaults : NULL};
}
static XrDiagStatus source_format(SourceContext *ctx, char *output, size_t capacity,
    const char *format, ...) {
    if (!ctx || !output || !capacity || !format) return XR_DIAG_BAD_ARGUMENT;
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(output, capacity, format, arguments);
    va_end(arguments);
    return count < 0 || (size_t)count >= capacity ? XR_DIAG_BAD_ARGUMENT : XR_DIAG_OK;
}
static bool source_fail(SourceContext *ctx, SourceNode *node, XrXirStatus status, const char *message) {
    if (ctx->diagnostic.status == XR_XIR_OK) {
        if (!node && ctx->type_scope.active) node = ctx->type_scope.node;
        ctx->diagnostic.status = status;
        ctx->diagnostic.module = ctx->module;
        ctx->diagnostic.line = node ? source_span(ctx, node).line : 0;
        ctx->diagnostic.column = node ? source_span(ctx, node).column : 0;
        if (message) snprintf(ctx->diagnostic.message, sizeof(ctx->diagnostic.message), "%s", message);
    }
    return false;
}
static bool source_fail_at(SourceContext *ctx, int line, int column, XrXirStatus status, const char *message) {
    if (ctx->diagnostic.status == XR_XIR_OK) {
        source_fail(ctx, NULL, status, message);
        ctx->diagnostic.line = line;
        ctx->diagnostic.column = column;
    }
    return false;
}
static SourceNode *source_module_root(const SourceContext *ctx, uint32_t module) {
    return ctx->roots ? ctx->roots[module] : (SourceNode *)ctx->graph->specs[module].ast;
}
/* Poll at declaration, function and bounded traversal boundaries. Memory
 * contexts remain reusable after a failed request and contain no callback. */
static bool source_request_poll(SourceContext *ctx, SourceNode *site) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!ctx->request) return true;
    XrXirStatus status = xir_compile_resource_status(xr_compile_request_control_poll(ctx->request));
    return status == XR_XIR_OK || source_fail(ctx, site, status, "source request interrupted");
}
/* Unsupported surface syntax names the feature without exposing parser identifiers. */
static bool source_fail_feature(SourceContext *ctx, SourceNode *node, XrXirStatus status,
    const char *feature) {
    char message[128];
    if (source_format(ctx, message, sizeof(message), "%s is not yet supported by the compiler",
            feature) != XR_DIAG_OK)
        return source_fail(ctx, node, status, "this language feature is not yet supported by the compiler");
    return source_fail(ctx, node, status, message);
}
static bool source_fail_syntax(SourceContext *ctx, SourceNode *node, const char *family) {
    const char *feature = !strcmp(family,"statement") ? "this statement syntax" : "this expression syntax";
    if (node) switch (source_form(ctx, node)) {
    case AST_FIXED_BYTES_LITERAL: feature = "fixed byte literal syntax"; break;
    case AST_LITERAL_BIGINT: feature = "big integer literal syntax"; break;
    case AST_SCOPE_BLOCK: feature = "scope statement syntax"; break;
    case AST_SELECT_STMT: feature = "select statement syntax"; break;
    case AST_DESTRUCTURE_ASSIGN: feature = "destructuring assignment syntax"; break;
    case AST_UNSAFE_EXPR: feature = "unsafe expression syntax"; break;
    default: break;
    }
    return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, feature);
}
static XrXirSourceRange source_query_range(SourceContext *,SourceNode *,const char *);
static XrXirType source_symbol_type(SourceContext *,const SourceName *);
static bool source_union_member_value(SourceContext *,SourceValue,XrXirType,SourceValue *);
static bool source_path_prelude_type(SourceContext *,XrXirType *);
static bool source_hir_binding_receive(SourceContext *,const SourceName *,XrXirTypedBodyBinding *);
static bool source_hir_binding_register(SourceContext *,SourceName *,XrXirTypedBodyBinding *);
static bool source_recipe_record(SourceContext *,XrXirInstruction,SourceValue *);
static bool source_recipe_group(SourceContext *,XrXirInstruction,const SourceValue *,uint32_t,SourceValue *);
static XrXirTypedBodyStorage source_hir_storage(const SourceName *symbol) {
    return !symbol?XR_XIR_TYPED_BODY_TEMPORARY:symbol->kind==SOURCE_LOCAL?XR_XIR_TYPED_BODY_LOCAL:
        symbol->kind==SOURCE_SLOT?XR_XIR_TYPED_BODY_SLOT:symbol->kind==SOURCE_UNIT_LOCAL?XR_XIR_TYPED_BODY_UNIT_LOCAL:
        symbol->kind==SOURCE_UNIT_SLOT?XR_XIR_TYPED_BODY_UNIT_SLOT:XR_XIR_TYPED_BODY_TEMPORARY;
}
static bool source_module_fail(SourceContext *ctx, SourceNode *node, XrModuleStatus status, const char *message) {
    XrXirStatus mapped = status == XR_MODULE_OUT_OF_MEMORY ? XR_XIR_OUT_OF_MEMORY :
        status == XR_MODULE_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT :
        status == XR_MODULE_OVERFLOW ? XR_XIR_OVERFLOW :
        status == XR_MODULE_CANCELLED ? XR_XIR_CANCELLED :
        status == XR_MODULE_DEADLINE ? XR_XIR_DEADLINE :
        status == XR_MODULE_CLOCK_FAILURE ? XR_XIR_CLOCK_FAILURE :
        status == XR_MODULE_BUDGET ? XR_XIR_BUDGET :
        status == XR_MODULE_IO ? XR_XIR_IO :
        status == XR_MODULE_NOT_FOUND ? XR_XIR_UNRESOLVED : XR_XIR_BAD_STRUCTURE;
    return source_fail(ctx, node, mapped, message);
}
static void *source_alloc(SourceContext *ctx, size_t count, size_t size) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    if (!size || count > (SIZE_MAX - sizeof(SourceMemory)) / size) {
        source_fail(ctx, NULL, XR_XIR_BUDGET, "source metadata budget exhausted"); return NULL;
    }
    size_t bytes = sizeof(SourceMemory) + count * size;
    XrXirStatus status = XR_XIR_OK;
    SourceMemory *memory = xir_compile_calloc(&ctx->compile, 1, bytes, &status);
    if (!memory) { source_fail(ctx, NULL, status, "source allocation failed"); return NULL; }
    memory->next = ctx->memory; memory->previous = &ctx->memory;
    if (ctx->memory) ctx->memory->previous = &memory->next;
    ctx->memory = memory;
    return memory + 1;
}
#include "xxir_source_made.inc.c"
static void source_release_private(void *pointer) {
    SourceMemory *memory=(SourceMemory *)pointer-1;
    *memory->previous=memory->next;
    if (memory->next) memory->next->previous=memory->previous;
    xr_compile_resources_free(memory);
}
/* Array element borrows remain valid while semantic construction is active.
 * Obsolete versions are released only at checker or snapshot-copy handoff. */
static void source_retire_array(SourceContext *ctx,const void *array) {
    if (!array) return;
    SourceMemory *memory=(SourceMemory *)array-1;
    XR_CHECK(memory->previous,"retired source array must still have its original owner");
    *memory->previous=memory->next;
    if (memory->next) memory->next->previous=memory->previous;
    memory->previous=NULL;memory->next=ctx->retired_arrays;ctx->retired_arrays=memory;
}
static void source_release_retired_arrays(SourceContext *ctx) {
    while (ctx->retired_arrays) {
        SourceMemory *memory=ctx->retired_arrays;ctx->retired_arrays=memory->next;
        XR_CHECK(!memory->previous,"retired source storage has no active arena list link");
        xr_compile_resources_free(memory);
    }
}
static void *source_recipe_storage(SourceContext *ctx, uint32_t count, size_t size) {
    if (count>(SIZE_MAX-sizeof(SourceRecipeStorage))/size) {
        source_fail(ctx,NULL,XR_XIR_BUDGET,"source region storage exhausted"); return NULL;
    }
    SourceFunction *body=&ctx->bodies[ctx->function];
    SourceRecipeStorage *storage=source_alloc(ctx,1,sizeof(*storage)+(size_t)count*size);
    if (!storage) return NULL;
    storage->next=body->recipe_storage; body->recipe_storage=storage;
    return storage+1;
}
static bool source_text_length(SourceContext *ctx, SourceNode *node, const char *text, size_t *output) {
    if (!text) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "source text is missing");
    for (size_t length = 0;; ++length) {
        if (!(length % 4096) && !source_request_poll(ctx, node)) return false;
        if (!text[length]) { *output = length; return true; }
        if (length == SIZE_MAX - 1)
            return source_fail(ctx, node, XR_XIR_BUDGET, "source text size exhausted");
    }
}
/* Names are encoded with a u32 byte length. A failed scan records the precise
 * failure on the construction context; no later owner may be published. */
static size_t source_text_size(SourceContext *ctx, const char *text) {
    size_t length = 0;
    if (!source_text_length(ctx, NULL, text, &length)) return 0;
    if (length > UINT32_MAX) {
        source_fail(ctx, NULL, XR_XIR_BUDGET, "source name length exhausted"); return 0;
    }
    return length;
}
static bool source_copy_bytes(SourceContext *ctx, SourceNode *node, void *destination,
    const void *source, size_t bytes) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!ctx->request) { if (bytes) memcpy(destination, source, bytes); return true; }
    unsigned char *to = destination;
    const unsigned char *from = source;
    for (size_t offset = 0; offset < bytes;) {
        if (!source_request_poll(ctx, node)) return false;
        size_t count = bytes - offset < 4096 ? bytes - offset : 4096;
        memcpy(to + offset, from + offset, count); offset += count;
    }
    return true;
}
static const char *source_text_find(SourceContext *ctx, const char *text, char needle) {
    if (!text) return NULL;
    for (size_t i = 0;; ++i) {
        if (!(i % 4096) && !source_request_poll(ctx, NULL)) return NULL;
        if (text[i] == needle) return text + i;
        if (!text[i]) return NULL;
        if (i == SIZE_MAX - 1) {
            source_fail(ctx, NULL, XR_XIR_BUDGET, "source text size exhausted"); return NULL;
        }
    }
}
static bool source_text_same(SourceContext *ctx, SourceNode *node, const char *first, const char *second) {
    if (!first || !second) return first == second;
    for (size_t i = 0;; ++i) {
        if (!(i % 4096) && !source_request_poll(ctx, node)) return false;
        char a = first[i], b = second[i];
        if (a != b) return false;
        if (!a) return true;
    }
}
static bool source_span_same(SourceContext *ctx, SourceNode *node,
    const void *first, const void *second, size_t length) {
    const unsigned char *a = first, *b = second;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!ctx->request) return !length || !memcmp(a, b, length);
    for (size_t offset = 0; offset < length;) {
        if (!source_request_poll(ctx, node)) return false;
        size_t count = length - offset < 4096 ? length - offset : 4096;
        if (memcmp(a + offset, b + offset, count)) return false;
        offset += count;
    }
    return true;
}
static bool source_native_admit(SourceContext *ctx, const XrNativeTypeDeclaration *declaration) {
    return xr_native_declaration_validate(declaration) ||
        source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "native declaration authority is inconsistent");
}
static const XrNativeTypeDeclaration *source_native_find(SourceContext *ctx, const char *name) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    return xr_native_declaration_by_name(name);
}
static const XrNativeMemberDeclaration *source_native_member(SourceContext *ctx,
    const XrNativeTypeDeclaration *declaration, const char *name) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    return xr_native_declaration_member(declaration, name);
}
static void *source_scratch(SourceContext *ctx, size_t count, size_t size, bool clear) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    if (!size || count > SIZE_MAX / size) {
        source_fail(ctx, NULL, XR_XIR_BUDGET, "source temporary storage exhausted"); return NULL;
    }
    XrXirStatus status = XR_XIR_OK;
    void *memory = clear ? xir_compile_calloc(&ctx->compile, count, size, &status) :
        xir_compile_alloc(&ctx->compile, count * size, &status);
    if (status != XR_XIR_OK) source_fail(ctx, NULL, status, "source temporary allocation failed");
    return memory;
}
static void *source_array_append(SourceContext *ctx, const void *array, uint32_t *count,
    uint32_t *capacity, size_t size) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    if (*count == *capacity) {
        if (*capacity > UINT32_MAX / 2) { source_fail(ctx, NULL, XR_XIR_BUDGET, "source query identity exhausted"); return NULL; }
        uint32_t next = *capacity ? *capacity * 2 : 16;
        void *grown = source_alloc(ctx, next, size);
        if (!grown) return NULL;
        if (!source_copy_bytes(ctx, NULL, grown, array, (size_t) *count * size)) return NULL;
        array = grown; *capacity = next;
    }
    ++*count;
    return (void *) array;
}
static void *source_query_append(SourceContext *ctx, const void *array, uint32_t *count,
    uint32_t *capacity, size_t size) {
    void *grown = source_array_append(ctx, array, count, capacity, size);
    if (grown && grown != array) source_retire_array(ctx,array);
    return grown;
}
/* Expression refinement and call observations retain indices. No producer
 * borrows an expression, reference or selection across another append to
 * that table. Snapshots copy the final rows after construction. */
static XrXirSourceExpression *source_query_expression_slot(SourceContext *ctx) {
    const XrXirSourceExpression *old = ctx->query.expressions;
    XrXirSourceExpression *records = source_array_append(ctx, old, &ctx->query.expression_count,
        &ctx->expression_capacity, sizeof(*records));
    if (!records) return NULL;
    ctx->query.expressions = records;
    if (old && old != records) source_release_private((void *)old);
    return &records[ctx->query.expression_count - 1];
}
static XrXirSourceReference *source_query_reference_slot(SourceContext *ctx) {
    const XrXirSourceReference *old = ctx->query.references;
    XrXirSourceReference *records = source_array_append(ctx, old, &ctx->query.reference_count,
        &ctx->reference_capacity, sizeof(*records));
    if (!records) return NULL;
    ctx->query.references = records;
    if (old && old != records) source_release_private((void *)old);
    return &records[ctx->query.reference_count - 1];
}
static XrXirSourceRange *source_query_selection_slot(SourceContext *ctx) {
    const XrXirSourceRange *old = ctx->syntax.references;
    XrXirSourceRange *records = source_array_append(ctx, old, &ctx->syntax.reference_count,
        &ctx->syntax_reference_capacity, sizeof(*records));
    if (!records) return NULL;
    ctx->syntax.references = records;
    if (old && old != records) source_release_private((void *)old);
    return &records[ctx->syntax.reference_count - 1];
}
static XrXirSourceRange source_query_range(SourceContext *ctx, SourceNode *node, const char *name) {
    XrXirSourceRange range = {ctx->module, 0, 0, 0, 0};
    if (!node) return range;
    range.line = source_span(ctx, node).line; range.column = source_span(ctx, node).column;
    range.end_line = source_span(ctx, node).end_line; range.end_column = source_span(ctx, node).end_column;
    if (name && range.line > 0 && range.column > 0 && source_text_size(ctx, name) <= (size_t) (INT_MAX - range.column)) {
        range.end_line = range.line; range.end_column = range.column + (int) source_text_size(ctx, name);
    }
    return range;
}
#include "xxir_source_syntax_collect.inc.c"
static XrXirSourceType source_query_type(SourceContext *ctx, XrXirType type) {
    uint32_t owner = 0;
    if (xr_xir_type_span(&ctx->types, type))
        owner = ctx->type_scope.active ? ctx->type_scope.generic_owner : ctx->bodies[ctx->function].generic_owner;
    return (XrXirSourceType) {type, owner, true};
}
static bool source_query_declare(SourceContext *ctx, SourceName *symbol,
    XrXirSourceDeclarationKind kind, uint32_t parent, XrXirSourceRange range) {
    XrXirSourceDeclaration *records = source_query_append(ctx, ctx->query.declarations,
        &ctx->query.declaration_count, &ctx->declaration_capacity, sizeof(*records));
    if (!records) return false;
    ctx->query.declarations = records;
    XrXirSourceDeclaration *record = &records[ctx->query.declaration_count - 1];
    if (!source_query_syntax_declaration(ctx, range)) return false;
    symbol->declaration = ctx->query.declaration_count;
    *record = (XrXirSourceDeclaration) {.id=symbol->declaration,.parent=parent,.kind=kind,
        .name=symbol->name,.range=range,.mutable=symbol->mutable,
        .exported=(kind==XR_XIR_SOURCE_FUNCTION || kind==XR_XIR_SOURCE_TYPE || kind==XR_XIR_SOURCE_BINDING) &&
            !parent && symbol->node && source_is_exported(ctx, symbol->node)};
    if(kind==XR_XIR_SOURCE_BINDING&&symbol->node&&(source_form(ctx, symbol->node)==AST_VAR_DECL||source_form(ctx, symbol->node)==AST_CONST_DECL)&&
        source_var_decl_form(ctx, symbol->node).initializer&&!source_var_decl_form(ctx, symbol->node).type_annotation)
        ((XrXirSourceDeclarationSyntax *)ctx->syntax.declarations)[symbol->declaration-1].flags|=XR_XIR_SOURCE_SYNTAX_INFERRED_BINDING;
    return true;
}
static bool source_root_type(SourceContext *ctx, XrXirType type);
/* Keep refinement order independent of nested body completion and speculative
 * body snapshots. Allocate the index on the first callable observation.
 * No pointer to an index slot survives growth of the declaration inventory. */
static bool source_root_query_record(SourceContext *ctx, uint32_t value, uint32_t record,
    bool expression, bool cell) {
    if (value == UINT32_MAX) return true;
    if (ctx->function >= ctx->function_count || ctx->function_count > ctx->function_capacity)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source query function is invalid");
    if (ctx->function >= ctx->pending_root_capacity) {
        if (!source_request_poll(ctx,NULL)) return false;
        SourceRootQuery **heads = source_alloc(ctx,ctx->function_capacity,sizeof(*heads));
        if (!heads) return false;
        if (ctx->pending_root_queries) {
            if (!source_copy_bytes(ctx,NULL,heads,ctx->pending_root_queries,
                    (size_t)ctx->pending_root_capacity*sizeof(*heads))) {
                source_release_private(heads);
                return false;
            }
            source_release_private(ctx->pending_root_queries);
        }
        ctx->pending_root_queries = heads;
        ctx->pending_root_capacity = ctx->function_capacity;
    }
    SourceRootQuery *binding = source_alloc(ctx,1,sizeof(*binding));
    if (!binding) return false;
    *binding = (SourceRootQuery){ctx->root_queries,ctx->pending_root_queries[ctx->function],
        ctx->function,value,record,expression,cell};
    ctx->pending_root_queries[ctx->function] = binding;
    ctx->root_queries = binding; return true;
}
static void source_query_binding_type(SourceContext *ctx, SourceName *symbol) {
    XrXirSourceDeclaration *records = (XrXirSourceDeclaration *) ctx->query.declarations;
    if (symbol->declaration) records[symbol->declaration - 1].type = source_query_type(ctx, symbol->type);
    if (symbol->declaration && symbol->kind == SOURCE_LOCAL && source_root_type(ctx,symbol->type))
        (void)source_root_query_record(ctx,symbol->index,symbol->declaration - 1,false,symbol->mutable);
}
static bool source_query_reference(SourceContext *ctx, SourceNode *node, SourceName *binding,
    SourceName *target, XrXirSourceAccess access) {
    if (!binding || !target || !binding->declaration || !target->declaration) return true;
    /* Name scanning may poll the request. Resolve the reserved row afterwards. */
    if (!source_query_reference_slot(ctx)) return false;
    uint32_t reference=ctx->query.reference_count-1;
    XrXirSourceRange selection=source_query_token_range(ctx,node);
    XrXirSourceReference *record=(XrXirSourceReference *)&ctx->query.references[reference];
    /* Variable leaves carry a start token but need no parser-owned end span. */
    *record = (XrXirSourceReference) {node && source_form(ctx, node)==AST_VARIABLE ? selection : source_query_range(ctx,node,NULL),
        binding->declaration,target->declaration,access};
    return source_query_syntax_reference(ctx,selection);
}
static bool source_query_module_qualifier(SourceContext *ctx,SourceNode *node,SourceName *binding) {
    if(!binding||binding->kind!=SOURCE_MODULE||!node||source_form(ctx, node)!=AST_MEMBER_ACCESS)return true;
    SourceNode *qualifier=source_member_access_form(ctx, node).object;
    return !qualifier||source_form(ctx, qualifier)!=AST_VARIABLE||
        source_query_reference(ctx,qualifier,binding,binding,XR_XIR_SOURCE_READ);
}
static bool source_query_expression(SourceContext *ctx, SourceNode *node, XrXirType type) {
    XrXirSourceExpression *record = source_query_expression_slot(ctx);
    if (!record) return false;
    *record = (XrXirSourceExpression) {source_origin(ctx, node), source_query_range(ctx, node, NULL), source_query_type(ctx, type)};
    return true;
}
static bool source_query_parameters(SourceContext *ctx, uint32_t declaration) {
    const XrXirFunction *function = &ctx->functions[ctx->function];
    XrXirSourceType *parameters = function->parameter_count ? source_alloc(ctx, function->parameter_count, sizeof(*parameters)) : NULL;
    if (function->parameter_count && !parameters) return false;
    for (uint32_t p = 0; p < function->parameter_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirType shown = function->parameters[p];
        if (xr_xir_type_is_cell(&ctx->types, shown)) shown = xr_xir_cell_element(&ctx->types, shown);
        parameters[p] = source_query_type(ctx, shown);
    }
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[declaration - 1];
    record->type = source_query_type(ctx, function->result);
    record->parameters = parameters; record->parameter_count = function->parameter_count;
    record->flags=ctx->identities[ctx->function].promises&XR_XIR_FUNCTION_REST?XR_XIR_SOURCE_DECL_REST:0;
    record->generic_parameter_count = ctx->generics[ctx->function].parameter_count;
    record->generic_constraints = ctx->generics[ctx->function].constraints;
    record->type_parameter_kinds = ctx->generics[ctx->function].parameter_kinds;
    uint32_t owner = ctx->bodies[ctx->function].generic_owner;
    if (owner && owner != declaration) {
        record->generic_parent = owner;
        record->generic_parent_count = record->generic_parameter_count;
    }
    return true;
}
#include "xxir_source_intern.inc.c"
#include "xxir_source_fixed_bytes.inc.c"
static XrXirStatus source_hir_tuple_intern(void *owner,const XrXirTypeNode *node,XrXirType *out) {
    SourceContext *ctx=owner;XrXirTypeNode received=*node;
    XrXirCallableParameter *fields=source_alloc(ctx,node->parameter_count,sizeof(*fields));
    if(!fields||!source_copy_bytes(ctx,NULL,fields,node->parameters,(size_t)node->parameter_count*sizeof(*fields)))return ctx->diagnostic.status;
    received.parameters=fields;
    return source_intern_type(ctx,received,out)?XR_XIR_OK:ctx->diagnostic.status;
}
static bool source_hir_tuple_type(SourceContext *ctx,const XrXirCallableParameter *fields,uint32_t count,XrXirType *out) {
    XrXirTypedTuplePool pool={&ctx->compile,&ctx->types,ctx->request,ctx,source_hir_tuple_intern};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_tuple_type(&pool,fields,count,out,&reason);
    return status==XR_XIR_OK||source_fail(ctx,NULL,status,reason?reason:"Tuple receiving type is invalid");
}
#include "xxir_source_native.inc.c"
#include "xxir_source_json.inc.c"
#include "xxir_source_hash_type.inc.c"
#include "xxir_source_atomic.inc.c"
#include "xxir_source_task_type.inc.c"
static bool source_native_thread_type(SourceContext *, SourceTypeRef *, XrXirType *);
#include "xxir_source_channel_type.inc.c"
#include "xxir_source_iterator_type.inc.c"
#include "xxir_source_view_type.inc.c"
#include "xxir_source_pointer_type.inc.c"
static bool source_owned_checked(const XrModuleSpec *spec);
#include "xxir_source_mem.inc.c"
static XrXirType source_decimal_spelling(SourceContext *, const SourceNode *);
static XrXirType source_decimal_static_receiver(SourceContext *, const SourceMemberAccessForm *);
static bool source_decimal_static_call(SourceContext *, SourceNode *, XrXirType, SourceValue *);
#include "xxir_source_ordering.inc.c"
typedef struct SourceSubstitution { const XrXirType *types; uint32_t count; } SourceSubstitution;
static bool source_substitute(SourceContext *ctx, const SourceSubstitution *sub,
    XrXirType type, uint32_t depth, XrXirType *output) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth == 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "constructed type substitution depth exhausted");
    if ((uint32_t) type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t) type < XR_XIR_TYPE_PARAMETER_LIMIT) {
        uint32_t index = (uint32_t) type - XR_XIR_TYPE_PARAMETER_BASE;
        if (index >= sub->count) return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "type parameter escapes declaration");
        *output = sub->types[index]; return true;
    }
    const XrXirTypeNode *found = xr_xir_type_node(&ctx->types, type);
    if (!found || !found->parameter_span) { *output = type; return true; }
    XrXirTypeNode node = *found;
    if (node.kind == XR_XIR_TYPE_NOMINAL) {
        XrXirType *arguments = source_alloc(ctx, node.nominal.argument_count, sizeof(*arguments));
        if (!arguments) return false;
        for (uint32_t a = 0; a < node.nominal.argument_count; ++a)
            if (!source_substitute(ctx, sub, node.nominal.arguments[a], depth + 1, &arguments[a])) return false;
        node.nominal.arguments = arguments;
        /* Derived fields belong to the substituted identity, never its template. */
        node.nominal.fields = NULL; node.nominal.field_count = 0;
        return source_intern_type(ctx, node, output);
    }
    if (node.kind != XR_XIR_TYPE_CALLABLE && node.kind != XR_XIR_TYPE_TUPLE && node.kind != XR_XIR_TYPE_UNION && node.kind != XR_XIR_TYPE_DATA_UNION) {
        if (!source_substitute(ctx, sub, node.element, depth + 1, &node.element)) return false;
        if ((node.kind == XR_XIR_TYPE_MAP || node.kind == XR_XIR_TYPE_TASK || node.kind == XR_XIR_TYPE_ITERATOR) &&
            !source_substitute(ctx, sub, node.result, depth + 1, &node.result)) return false;
        return source_intern_type(ctx, node, output);
    }
    XrXirCallableParameter *parameters = node.parameter_count ? source_alloc(ctx, node.parameter_count, sizeof(*parameters)) : NULL;
    if (node.parameter_count && !parameters) return false;
    for (uint32_t p = 0; p < node.parameter_count; ++p) {
        parameters[p].mode = node.parameters[p].mode;
        parameters[p].escaping = node.parameters[p].escaping;
        if (!source_substitute(ctx, sub, node.parameters[p].type, depth + 1, &parameters[p].type)) return false;
        if (node.kind == XR_XIR_TYPE_CALLABLE &&
            !xr_xir_callable_signature(&ctx->types,node.parameters[p].type) &&
            xr_xir_callable_signature(&ctx->types,parameters[p].type) &&
            !xr_xir_type_is_c_callable(&ctx->types,parameters[p].type)) parameters[p].escaping = 1;
    }
    node.parameters = parameters;
    if(node.kind==XR_XIR_TYPE_TUPLE)return source_hir_tuple_type(ctx,parameters,node.parameter_count,output);
    if (node.kind == XR_XIR_TYPE_CALLABLE && !source_substitute(ctx, sub, node.result, depth + 1, &node.result)) return false;
    if (node.kind == XR_XIR_TYPE_CALLABLE && !source_substitute(ctx, sub, node.element, depth + 1, &node.element)) return false;
    return source_intern_type(ctx, node, output);
}
static bool source_error_clause_type(SourceContext *ctx, SourceNode *node,
    const SourceThrowsClause *clause, XrXirType *output);
static bool source_callable_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (!source_type_ref_form(ctx, ref).nchildren || !source_type_ref_form(ctx, ref).children || source_type_ref_form(ctx, ref).requires_nothrow || source_type_ref_form(ctx, ref).borrow_origin_syntax || source_type_ref_form(ctx, ref).borrow_origin_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "callable promises require an implemented contract");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth;
    uint32_t count = source_type_ref_form(ctx, ref).nchildren - 1;
    XrXirCallableParameter *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        uint32_t mode = source_type_ref_form(ctx, ref).function_param_modes ? source_type_ref_form(ctx, ref).function_param_modes[p] : XR_PARAM_READ;
        if (mode != XR_PARAM_READ && mode != XR_PARAM_REF && mode != XR_PARAM_MOVE)
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "callable mode requires an implemented contract");
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_type(ctx, source_type_ref_form(ctx, ref).children[p], &parameters[p].type)) return false;
        if (source_type_ref_form(ctx, ref).function_rest && p + 1 == count &&
            (mode != XR_PARAM_READ || !source_array_element_type(ctx,parameters[p].type,&parameters[p].type))) return false;
        parameters[p].mode = mode;
        parameters[p].escaping = source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[p]).parameter_escaping;
        if (mode == XR_PARAM_REF && !source_cell_type(ctx, parameters[p].type, &parameters[p].type)) return false;
    }
    XrXirType result, error;
    const SourceThrowsClause throws = source_type_ref_form(ctx, ref).throws_clause;
    if (!source_type(ctx, source_type_ref_form(ctx, ref).children[count], &result) ||
        !source_error_clause_type(ctx, NULL, &throws, &error)) return false;
    --ctx->depth;
    if (!source_signature(ctx, parameters, count, result, error, type)) return false;
    if (!source_type_ref_form(ctx, ref).requires_nosuspend && !source_type_ref_form(ctx, ref).function_rest && !source_type_ref_form(ctx, ref).callable_root) return true;
    XrXirTypeNode qualified = *xr_xir_callable_signature(&ctx->types, *type);
    if (source_type_ref_form(ctx, ref).requires_nosuspend) qualified.flags |= XR_XIR_CALLABLE_NO_SUSPEND;
    if (source_type_ref_form(ctx, ref).function_rest) qualified.flags |= XR_XIR_CALLABLE_REST;
    if (source_type_ref_form(ctx, ref).callable_root == XR_CALLABLE_ROOT_MAIN)
        qualified.flags = (qualified.flags & ~XR_XIR_CALLABLE_ROOT_MASK) | XR_XIR_CALLABLE_ROOT_REQUIRED;
    if (source_type_ref_form(ctx, ref).callable_root == XR_CALLABLE_ROOT_SENDABLE)
        qualified.flags = (qualified.flags & ~XR_XIR_CALLABLE_ROOT_MASK) |
            XR_XIR_CALLABLE_ROOT_NONE | XR_XIR_CALLABLE_SENDABLE;
    if (source_type_ref_form(ctx, ref).callable_root == XR_CALLABLE_ROOT_PINNED)
        qualified.flags = (qualified.flags & ~XR_XIR_CALLABLE_ROOT_MASK) | XR_XIR_CALLABLE_ROOT_PINNED;
    return source_intern_type(ctx, qualified, type);
}
static bool source_c_callable_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children || !source_type_ref_form(ctx, ref).children[0] ||
        source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[0]).kind != XR_TREF_FUNCTION)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn requires one function type");
    if (!source_type(ctx, source_type_ref_form(ctx, ref).children[0], type)) return false;
    const XrXirTypeNode *found = xr_xir_callable_signature(&ctx->types, *type);
    if (!found || found->element != XR_XIR_NEVER)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks must not throw business errors");
    if (found->flags & XR_XIR_CALLABLE_REST)
        return source_fail_feature(ctx, NULL, XR_XIR_BAD_TYPE, "variadic C callback type");
    if (found->flags & XR_XIR_CALLABLE_ROOT_REQUIRED)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks cannot require the main execution domain");
    /* C may call back on any thread, so nothing pins the callback's thread. */
    if (found->flags & XR_XIR_CALLABLE_ROOT_PINNED)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks cannot require a pinned thread");
    XrXirTypeNode signature = *found;
    signature.flags |= XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND;
    return source_intern_type(ctx, signature, type);
}
static bool source_type_ref(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type);
#include "xxir_source_nominal_reserve.inc.c"
static bool source_tuple_type_ref(SourceContext *ctx,SourceTypeRef *ref,XrXirType *type) {
    if (source_type_ref_form(ctx, ref).nchildren <= 0) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"empty type syntax must use Unit");
    if (!source_type_ref_form(ctx, ref).children || ctx->depth>=128)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Tuple annotation requires bounded ordered fields");
    XrXirCallableParameter *fields=source_alloc(ctx,source_type_ref_form(ctx, ref).nchildren,sizeof(*fields));
    if (!fields) return false;
    ++ctx->depth;
    for (uint32_t i=0;i<(uint32_t)source_type_ref_form(ctx, ref).nchildren;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_type(ctx,source_type_ref_form(ctx, ref).children[i],&fields[i].type)) {--ctx->depth;return false;}
    }
    --ctx->depth;
    return source_hir_tuple_type(ctx,fields,(uint32_t)source_type_ref_form(ctx, ref).nchildren,type);
}
/* A type failure raised without an owning AST node reports the annotation that caused it. */
static bool source_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    bool valid = source_type_ref(ctx, ref, type);
    if (!valid && ctx->diagnostic.status != XR_XIR_OK && !ctx->diagnostic.line) {
        /* Shared primitive references carry no position; the owning declaration is the nearest one. */
        const SourceNode *owner = ctx->type_scope.active ? ctx->type_scope.node : ctx->bodies[ctx->function].node;
        const XrXirSourceRange *site = &ctx->debug_point.range;
        bool current_site = ctx->debug_function == ctx->function && site->module == ctx->module;
        int line = ref && source_type_ref_form(ctx, ref).line ? source_type_ref_form(ctx, ref).line : owner ? source_span(ctx, owner).line : current_site ? site->line : 0;
        int column = ref && source_type_ref_form(ctx, ref).line ? source_type_ref_form(ctx, ref).column : owner ? source_span(ctx, owner).column : current_site ? site->column : 0;
        if (line) {
            ctx->diagnostic.module = ctx->module;
            ctx->diagnostic.line = line;
            ctx->diagnostic.column = column;
        }
    }
    return valid;
}
static bool source_type_ref(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (ref && source_type_ref_form(ctx, ref).nchildren < 0) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"source type child count is negative");
    if (!ref) { *type = XR_XIR_UNIT; return true; }
    switch (source_type_ref_form(ctx, ref).kind) {
    case XR_TREF_OPTIONAL: {
        if (source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children || ctx->depth >= 128)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"nullable type requires one bounded element");
        XrXirType element; ++ctx->depth;
        bool valid = source_type(ctx,source_type_ref_form(ctx, ref).children[0],&element); --ctx->depth;
        return valid && source_nullable_type(ctx,element,type);
    }
    case XR_TREF_UNION: {
        if(source_type_ref_form(ctx, ref).nchildren<1 || !source_type_ref_form(ctx, ref).children || ctx->depth>=128)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"data union requires bounded members");
        /* `T | null` normalizes to `T?`: null is not a data-union member, it is
         * the Optional absence marker. A member with a type parameter still
         * fails below because it is not a closed atom or Class identity. */
        int nulls=0;
        for(int p=0;p<source_type_ref_form(ctx, ref).nchildren;++p)
            if(source_type_ref_form(ctx, ref).children[p] && source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[p]).kind==XR_TREF_NULL)++nulls;
        if(nulls) {
            if(nulls>1 || source_type_ref_form(ctx, ref).nchildren-nulls<1)
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"nullable union requires exactly one non-null member");
            if(source_type_ref_form(ctx, ref).nchildren-nulls==1) {
                int only=0;
                while(source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[only]).kind==XR_TREF_NULL)++only;
                XrXirType element;
                ++ctx->depth;
                bool valid=source_type(ctx,source_type_ref_form(ctx, ref).children[only],&element);
                --ctx->depth;
                if(!valid)return false;
                if(xr_xir_type_is_nullable(&ctx->types,element)) {*type=element;return true;}
                return source_nullable_type(ctx,element,type);
            }
            /* Several non-null members: Optional of their synthesized union. */
            XrXirCallableParameter *rest=source_alloc(ctx,(size_t)(source_type_ref_form(ctx, ref).nchildren-nulls),sizeof(*rest));
            if(!rest)return false;
            int used=0;bool valid=true;
            ++ctx->depth;
            for(int p=0;p<source_type_ref_form(ctx, ref).nchildren && valid;++p) {
                if(source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[p]).kind==XR_TREF_NULL)continue;
                valid=source_type(ctx,source_type_ref_form(ctx, ref).children[p],&rest[used++].type);
            }
            --ctx->depth;
            XrXirType element=XR_XIR_UNIT;
            if(valid)valid=source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_DATA_UNION,
                .parameters=rest,.parameter_count=(uint32_t)used},&element);
            source_retire_array(ctx,rest);
            return valid && source_nullable_type(ctx,element,type);
        }
        XrXirCallableParameter *members=source_alloc(ctx,(size_t)source_type_ref_form(ctx, ref).nchildren,sizeof(*members));
        if(!members)return false;
        ++ctx->depth;
        bool valid=true;
        for(int p=0;p<source_type_ref_form(ctx, ref).nchildren && valid;++p)
            valid=source_type(ctx,source_type_ref_form(ctx, ref).children[p],&members[p].type);
        --ctx->depth;
        if(valid)valid=source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_DATA_UNION,
            .parameters=members,.parameter_count=(uint32_t)source_type_ref_form(ctx, ref).nchildren},type);
        source_retire_array(ctx,members);return valid;
    }
    case XR_TREF_FUNCTION: return source_callable_type(ctx, ref, type);
    case XR_TREF_TUPLE: return source_tuple_type_ref(ctx,ref,type);
    case XR_TREF_FIXED_ARRAY: return source_fixed_type_ref(ctx,ref,type);
    case XR_TREF_UNIT: *type = XR_XIR_UNIT; return true;
    case XR_TREF_BOOL: *type = XR_XIR_BOOL; return true;
    case XR_TREF_STRING: *type = XR_XIR_STRING; return true;
    case XR_TREF_RUNE: *type = XR_XIR_RUNE; return true;
    case XR_TREF_NAMED: case XR_TREF_TYPE_PARAM: {
        if (!source_type_ref_form(ctx, ref).name) break;
        int count;
        SourceGenericParameter **parameters = source_type_parameters(ctx, &count);
        for (int i = 0; i < count; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, source_generic_parameter_form(ctx, parameters[i]).name)) {
                *type = (XrXirType) (XR_XIR_TYPE_PARAMETER_BASE + (uint32_t) i); return true;
            }
        }
        bool json_matched=false;
        if(!source_json_type_ref(ctx,source_type_ref_form(ctx, ref).name,&json_matched,type))return false;
        if(json_matched)return true;
        if (source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, "Error") && !source_nominal_name(ctx, source_type_ref_form(ctx, ref).name)) {
            *type = XR_XIR_ERROR; return true;
        }
        if (!source_native_type_shadowed(ctx,source_type_ref_form(ctx, ref).name)) {
            const XrModuleSpec *spec_=&ctx->graph->specs[ctx->module];
            const XrInternalStorageType *storage_=spec_->authority.namespace_id ?
                xir_internal_storage_lookup(source_owned_text(ctx,spec_->authority.namespace_id),
                    source_owned_text(ctx,source_type_ref_form(ctx, ref).name)) : NULL;
            if (storage_ && storage_->carrier==XR_INTERNAL_STORAGE_BUFFER) {
                *type=XR_XIR_BUFFER_STORAGE;return true;
            }
        }
        if(source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Path")&&!source_native_type_shadowed(ctx,source_type_ref_form(ctx, ref).name))
            return source_path_prelude_type(ctx,type);
        return source_nominal_type(ctx, source_type_ref_form(ctx, ref).name, type);
    }
    case XR_TREF_SCALAR:
        switch (source_type_ref_form(ctx, ref).scalar_rep) {
        case XR_NATIVE_I8: *type = XR_XIR_I8; return true;
        case XR_NATIVE_I16: *type = XR_XIR_I16; return true;
        case XR_NATIVE_I32: *type = XR_XIR_I32; return true;
        case XR_NATIVE_I64: *type = XR_XIR_I64; return true;
        case XR_NATIVE_U8: *type = XR_XIR_U8; return true;
        case XR_NATIVE_U16: *type = XR_XIR_U16; return true;
        case XR_NATIVE_U32: *type = XR_XIR_U32; return true;
        case XR_NATIVE_F32: *type = XR_XIR_F32; return true;
        case XR_NATIVE_F64: *type = XR_XIR_F64; return true;
        case XR_NATIVE_U64: *type = XR_XIR_U64; return true;
        default: break;
        }
        break;
    case XR_TREF_GENERIC:
        if (source_nominal_name(ctx, source_type_ref_form(ctx, ref).name))
            return source_nominal_arguments(ctx, source_type_ref_form(ctx, ref).name, source_type_ref_form(ctx, ref).children, source_type_ref_form(ctx, ref).nchildren, type);
        if (source_type_ref_form(ctx, ref).name && source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, "CFn"))
            return source_c_callable_type(ctx, ref, type);
        if (source_type_ref_form(ctx, ref).name && (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Ptr") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"MutPtr")))
            return source_pointer_type_ref(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Atomic"))
            return source_native_atomic_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Task"))
            return source_native_task_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Thread"))
            return source_native_thread_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Channel") ||
            source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Sender") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Receiver")))
            return source_native_channel_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Iterator"))
            return source_native_iterator_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Slice") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"MutSlice")))
            return source_view_type_ref(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Map") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Set")))
            return source_native_hash_type(ctx,ref,type);
        if (source_type_ref_form(ctx, ref).name && source_native_find(ctx,source_type_ref_form(ctx, ref).name))
            return source_native_array_type(ctx, ref, type);
        return source_nominal_arguments(ctx, source_type_ref_form(ctx, ref).name, source_type_ref_form(ctx, ref).children, source_type_ref_form(ctx, ref).nchildren, type);
    default: break;
    }
    const char *feature = source_type_ref_form(ctx, ref).kind == XR_TREF_FIXED_ARRAY ? "fixed array type syntax" :
        source_type_ref_form(ctx, ref).kind == XR_TREF_SCALAR && source_type_ref_form(ctx, ref).scalar_rep == XR_NATIVE_ISIZE ? "isize type" :
        source_type_ref_form(ctx, ref).kind == XR_TREF_SCALAR && source_type_ref_form(ctx, ref).scalar_rep == XR_NATIVE_USIZE ? "usize type" :
        source_type_ref_form(ctx, ref).kind == XR_TREF_SCALAR ? "this scalar type" : "this type syntax";
    return source_fail_feature(ctx, NULL, XR_XIR_BAD_TYPE, feature);
}
#include "xxir_source_local_errors.inc.c"
static bool source_hir_current_scope(SourceContext *, XrXirTypedBodyScope *);
#include "xxir_source_nesting.inc.c"
#include "xxir_source_region_emit.inc.c"
static bool begin_block(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (body->region_sealed) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source region is sealed");
    if (!ctx->remaining_blocks) return source_fail(ctx, body->node, XR_XIR_BUDGET, "block budget exhausted");
    if (body->block_count == body->block_capacity) {
        uint32_t capacity = body->block_capacity ? body->block_capacity * 2 : 4;
        if (capacity < body->block_capacity) return source_fail(ctx, NULL, XR_XIR_BUDGET, "block capacity overflow");
        SourceBlockRecipe *blocks = source_recipe_storage(ctx, capacity, sizeof(*blocks));
        if (!blocks) return false;
        if (!source_copy_bytes(ctx, NULL, blocks, body->blocks, body->block_count * sizeof(*blocks))) return false;
        body->blocks = blocks; body->block_capacity = capacity;
    }
    body->blocks[body->block_count] = (SourceBlockRecipe){{.first=body->count},body->frontier,ctx->function,body->block_count,body->block_count,NULL,false};
    body->current_block=(SourceBlockReference){ctx->function,body->block_count};
    ++body->block_count;
    --ctx->remaining_blocks; ctx->returned = false; return true;
}
#include "xxir_source_debug_bindings.inc.c"
static bool source_recipe_append(SourceContext *ctx, XrXirInstruction op, SourceValue *result) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    XrXirTypedBodyScope lexical_scope = {0};
    if (!source_hir_current_scope(ctx, &lexical_scope)) return false;
    if (body->count>UINT32_MAX-ctx->functions[ctx->function].parameter_count)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"source region value identity exhausted");
    if (body->region_sealed) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source region is sealed");
    if (!body->block_count) {
        bool terminated = ctx->returned;
        if (!begin_block(ctx)) return false;
        ctx->returned = terminated;
    }
    if (body->current_block.owner!=ctx->function || body->current_block.identity>=body->block_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source block reference has a foreign owner");
    if (!ctx->remaining_instructions) return source_fail(ctx, body->node, XR_XIR_BUDGET, "instruction budget exhausted");
    if (body->count == body->capacity) {
        uint32_t capacity = body->capacity ? body->capacity * 2 : 16;
        if (capacity < body->capacity) return source_fail(ctx, NULL, XR_XIR_BUDGET, "instruction capacity overflow");
        SourceInstructionRecipe *ops = source_recipe_storage(ctx, capacity, sizeof(*ops));
        if (!ops) return false;
        if (!source_copy_bytes(ctx, NULL, ops, body->recipes, body->count * sizeof(*ops))) return false;
        body->recipes = ops; body->capacity = capacity;
    }
    if (result) *result = (SourceValue) {.id=ctx->functions[ctx->function].parameter_count + body->count, .type=op.type,.place={0}};
    uint32_t environment=0;
    if (!source_debug_environment(ctx,&environment)) return false;
    body->recipes[body->count] = (SourceInstructionRecipe) {
        op,
        ctx->function,
        ctx->functions[ctx->function].parameter_count + body->count,
        {0, op.type, UINT32_MAX},
        ctx->debug_function == ctx->function ? ctx->debug_point
                                             : (XrXirSourceDebugPoint) {.flags = 0},
        lexical_scope.index,
        body->expression.statement, body->expression.parent_statement, 0, 0};
    body->recipes[body->count].debug.environment=environment;
    if (ctx->debug_function==ctx->function && ctx->debug_entry && (op.op!=XR_XIR_JUMP || ctx->debug_jump_entry)) {
        body->recipes[body->count].debug.flags=XR_XIR_SOURCE_DEBUG_ENTRY;
        ctx->debug_entry=false;
    }
    uint32_t own = ctx->functions[ctx->function].parameter_count + body->count;
    if (op.op == XR_XIR_PHI || op.op == XR_XIR_ARRAY_NEW) {
        for (uint32_t a = op.op == XR_XIR_PHI ? 1 : 0; a < op.args[1]; a += op.op == XR_XIR_PHI ? 2 : 1) {
            uint32_t input = body->operands[op.args[0] + a], parameters = ctx->functions[ctx->function].parameter_count;
            if (input >= parameters && input - parameters < body->count && body->recipes[input - parameters].root.kind == 2)
                body->recipes[input - parameters].root.peer = own;
        }
    } else if (xr_xir_op_makes_cell(op.op) || op.op == XR_XIR_CELL_WRITE) {
        bool construct=xr_xir_op_makes_cell(op.op);
        uint32_t input = op.args[construct?0:1], parameters = ctx->functions[ctx->function].parameter_count;
        if (input >= parameters && input - parameters < body->count && body->recipes[input - parameters].root.kind == 2)
            body->recipes[input - parameters].root.peer = construct ? own : op.args[0];
    }
    ++body->count; ++body->blocks[body->current_block.identity].block.count; --ctx->remaining_instructions;
    return true;
}
/* End the block by an exit to TARGET that first runs the cleanups registered
 * above FRONTIER. */
static bool source_leave(SourceContext *ctx, uint32_t target, uint32_t frontier) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!source_recipe_append(ctx, (XrXirInstruction){.op=XR_XIR_JUMP, .type=XR_XIR_UNIT, .targets={target}}, NULL))
        return false;
    if (body->frontier != frontier) body->recipes[body->count - 1].leave = frontier + 1;
    return true;
}
#include "xxir_source_typed_body.inc.c"
#include "xxir_source_collection_construct.inc.c"
#include "xxir_source_borrow_call.inc.c"
#include "xxir_source_invoke.inc.c"
static bool source_slot_fact(SourceContext *,uint32_t,const char *,uint32_t,uint32_t);
#include "xxir_source_binding_cell.inc.c"
static bool source_root_type(SourceContext *ctx, XrXirType type) {
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    bool contains=false;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_conversion_contains_callable(&ctx->types,type,ctx->request,&contains,&reason);
    if(status!=XR_XIR_OK)source_fail(ctx,NULL,status,reason);
    return status==XR_XIR_OK && contains;
}
static bool source_root_join_record(SourceContext *ctx, SourceValue *value) {
    if (!source_root_type(ctx,value->type)) return ctx->diagnostic.status == XR_XIR_OK;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_COPY,value->type,{value->id},{0},0,{0}},value)) return false;
    ctx->bodies[ctx->function].recipes[value->id - ctx->functions[ctx->function].parameter_count].root.kind = 2;
    return true;
}
static bool expression(SourceContext *ctx, SourceNode *node, SourceValue *value);
static bool source_plan_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value);
static bool source_thread_member(SourceContext *, SourceNode *, SourceValue, bool, SourceValue *);
static bool source_function_generates(SourceContext *ctx, uint32_t index);
static SourceExpressionPlan *source_plan_collect(SourceContext *ctx, SourceNode *node, SourceExpectedType context);
static bool source_plan_complete(SourceContext *ctx, SourceExpressionPlan *plan, SourceValue *value);
static bool source_collection_expression(SourceContext *,SourceNode *,SourceExpectedType,bool,SourceValue *);
static bool source_collection_type_failure(SourceContext *,SourceNode *,const XrXirTypedCollectionInput *,XrXirTypedCollectionError);
static bool source_plan_discard(SourceContext *ctx,uint32_t first);
static bool source_plan_binary_prepare(SourceContext *ctx,SourceExpressionPlan *plan,SourceExpectedType hint,bool default_literals);
static bool source_plan_numeric_prepare(SourceContext *ctx,SourceExpressionPlan *plan,SourceExpectedType hint,bool defaults);
static bool source_plan_soft_numeric(SourceContext *ctx,SourceExpressionPlan *plan,bool *soft);
static bool source_plan_awaits_check(const SourceContext *ctx, const SourceExpressionPlan *plan);
static bool source_ground_type(SourceContext *ctx,SourceNode *node,uint32_t depth,SourceExpectedType *output);
#include "xxir_source_conversion.inc.c"
#include "xxir_source_try_assert.inc.c"

static bool source_direct_integer(SourceContext *ctx, SourceNode *node, SourceInteger *literal) {
    *literal = (SourceInteger) {0};
    bool negative = false;
    for (uint32_t depth = ctx->depth; node; ++depth) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "integer literal depth exhausted");
        if (source_form(ctx, node) == AST_GROUPING) { node = source_grouping_form(ctx, node); continue; }
        if (source_form(ctx, node) == AST_UNARY_NEG && !negative) { negative = true; node = source_unary_form(ctx, node).operand; continue; }
        if (source_form(ctx, node) != AST_LITERAL_INT) return true;
        uint64_t magnitude = source_literal_form(ctx, node).int_bits;
        if (!source_literal_form(ctx, node).int_overflows_i64 && magnitude > INT64_MAX) {
            magnitude = UINT64_C(0) - magnitude; negative = !negative;
        }
        *literal = (SourceInteger) {true, negative, magnitude}; return true;
    }
    return true;
}
static bool source_direct_decimal(SourceContext *ctx, SourceNode *node, SourceDecimal *literal) {
    *literal = (SourceDecimal) {0}; bool negative = false;
    for (unsigned depth = 0; node; ++depth) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "decimal literal depth exhausted");
        if (source_form(ctx, node) == AST_GROUPING) { node = source_grouping_form(ctx, node); continue; }
        if (source_form(ctx, node) == AST_UNARY_NEG && !negative) { negative = true; node = source_unary_form(ctx, node).operand; continue; }
        if (source_form(ctx, node) == AST_LITERAL_FLOAT) *literal = (SourceDecimal) {node, negative};
        return true;
    }
    return true;
}
#include "xxir_source_numeric_plan.inc.c"
static bool source_recipe_group(SourceContext *ctx, XrXirInstruction op, const SourceValue *args,
                       uint32_t count, SourceValue *value) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (count > UINT32_MAX - body->operand_count)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "operand capacity overflow");
    uint32_t needed = body->operand_count + count;
    if (needed > body->operand_capacity) {
        uint32_t capacity = needed <= UINT32_MAX / 2 ? needed * 2 : needed;
        uint32_t *operands = source_alloc(ctx, capacity, sizeof(*operands));
        if (!operands) return false;
        if (!source_copy_bytes(ctx, NULL, operands, body->operands, body->operand_count * sizeof(*operands))) return false;
        source_retire_array(ctx,body->operands);
        body->operands = operands; body->operand_capacity = capacity;
    }
    op.args[0] = count ? body->operand_count : 0; op.args[1] = count;
    for (uint32_t i = 0; i < count; ++i) body->operands[body->operand_count++] = args[i].id;
    return source_recipe_record(ctx, op, value);
}
static bool statement(SourceContext *ctx, SourceNode *node, bool top);
static SourceName *visible_name(SourceContext *ctx, const char *name) {
    SourceName *symbol = find_name(ctx, ctx->locals, name);
    if (!symbol) symbol=find_name(ctx,ctx->names[ctx->module],name);
    return symbol ? symbol : source_history_name(ctx,name);
}
static bool source_exported_const_syntax(SourceContext *ctx,SourceNode *node);
static bool source_exported_const(SourceContext *ctx,const SourceName *name);
static bool source_exported_const_ground(SourceContext *ctx,SourceName *binding,const char *name,SourceExpectedType *output);
static bool source_imported_value(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceName *target,SourceExpectedType expected,SourceValue *value);
/* Import visibility is a declaration fact shared by source and owned libraries. */
static bool source_declaration_exported(SourceContext *ctx, const SourceName *name) {
    if (!name) return false;
    switch (name->kind) {
    case SOURCE_SLOT:case SOURCE_UNIT_SLOT:return source_exported_const(ctx,name);
    case SOURCE_FUNCTION:
        return name->index < ctx->function_count && ctx->identities &&
            ctx->identities[name->index].exported != 0 &&
            !ctx->identities[name->index].nominal_owner &&
            ctx->identities[name->index].method_kind == XR_XIR_NON_MEMBER;
    case SOURCE_NOMINAL:
        return name->index < ctx->nominals.count && ctx->nominals.declarations &&
            ctx->nominals.declarations[name->index].exported != 0;
    case SOURCE_INTERFACE:
        return name->index < ctx->interfaces.count && ctx->interfaces.declarations &&
            ctx->interfaces.declarations[name->index].exported != 0;
    default:
        return false;
    }
}
static SourceName *imported_declaration(SourceContext *ctx, SourceName *symbol, const char *name) {
    SourceName *target = find_name(ctx, ctx->names[symbol->module], name);
    if (!target && ctx->reexports)
        target=xr_hir_items_reexport(ctx->items,symbol->module,name,NULL);
    if (!source_declaration_exported(ctx, target)) {
        source_fail(ctx, symbol->node, XR_XIR_BAD_STRUCTURE, "import requires an exported declaration"); return NULL;
    }
    if (symbol->kind == SOURCE_IMPORT && symbol->declaration) {
        XrXirSourceDeclaration *declarations = (XrXirSourceDeclaration *) ctx->query.declarations;
        declarations[symbol->declaration - 1].target = target->declaration;
    }
    return target;
}
/* Method selection consumes installed declaration facts. A missing body AST
 * does not grant access or identify a receiver mode. Definition building still
 * uses its own syntax; the common verifier independently checks these facts. */
static const XrXirFunctionIdentity *source_method_identity(SourceContext *ctx,
    SourceNode *node, const SourceName *method) {
    if (!method || method->kind != SOURCE_FUNCTION || method->index >= ctx->function_count ||
        !ctx->identities || !ctx->functions) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method identity is not installed"); return NULL;
    }
    const XrXirFunctionIdentity *identity = &ctx->identities[method->index];
    if (!identity->nominal_owner || identity->nominal_owner > ctx->nominals.count ||
        !ctx->nominals.declarations || identity->module != method->module ||
        (identity->method_kind != XR_XIR_READ_METHOD && identity->method_kind != XR_XIR_STATIC_METHOD)) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method declaration owner is invalid"); return NULL;
    }
    const XrXirFunction *function = &ctx->functions[method->index];
    if (identity->method_kind == XR_XIR_READ_METHOD &&
        (!function->parameter_count || !function->parameters)) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method receiver is not installed"); return NULL;
    }
    return identity;
}
#include "xxir_source_constraints.inc.c"
#include "xxir_source_interfaces.inc.c"
typedef struct SourceTypeArguments {
    SourceTypeRef **refs;
    uint32_t count;
    SourceSubstitution substitution;
} SourceTypeArguments;
static bool source_type_arguments(SourceContext *ctx, SourceNode *node, const XrXirType *types,
    uint32_t count, XrXirInstruction *op) {
    XrXirGeneric *caller = &ctx->generics[ctx->function];
    if (count > UINT32_MAX - caller->argument_count)
        return source_fail(ctx, node, XR_XIR_BUDGET, "type argument table overflow");
    uint32_t needed = caller->argument_count + count;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (needed > body->type_capacity) {
        uint32_t capacity = needed <= UINT32_MAX / 2 ? needed * 2 : needed;
        XrXirType *table = source_alloc(ctx, capacity, sizeof(*table));
        if (!table) return false;
        if (!source_copy_bytes(ctx, node, table, caller->arguments, caller->argument_count * sizeof(*table))) return false;
        source_retire_array(ctx,caller->arguments);
        caller->arguments = table; body->type_capacity = capacity;
    }
    op->type_arguments[0] = count ? caller->argument_count : 0; op->type_arguments[1] = count;
    if (count && !source_copy_bytes(ctx, node, (XrXirType *) caller->arguments + caller->argument_count, types, count * sizeof(*types))) return false;
    caller->argument_count = needed; return true;
}
/* A reference place has one authentic named root. Selectors are evaluated
 * by source_value_place; this finite syntax walk grants no storage authority. */
static SourceNode *source_ref_root_syntax(SourceContext *ctx, SourceNode *node) {
    uint32_t depth = 0;
    while (node && (source_form(ctx, node) == AST_MEMBER_ACCESS || source_form(ctx, node) == AST_INDEX_GET)) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        if (++depth >= 128 - ctx->depth) {
            source_fail(ctx,node,XR_XIR_BUDGET,"source reference place depth exhausted"); return NULL;
        }
        node = source_form(ctx, node) == AST_MEMBER_ACCESS ? source_member_access_form(ctx, node).object : source_index_get_form(ctx, node).array;
    }
    return node && (source_form(ctx, node) == AST_VARIABLE || source_form(ctx, node) == AST_THIS_EXPR) ? node : NULL;
}
static SourceName *source_ref_binding(SourceContext *ctx, SourceNode *node) {
    SourceNode *root = source_ref_root_syntax(ctx,node);
    return root ? visible_name(ctx,source_form(ctx, root) == AST_THIS_EXPR ? "this" : source_variable_form(ctx, root).name) : NULL;
}
typedef struct SourceReferencePlan SourceReferencePlan;
static bool source_reference_place(SourceContext *ctx, SourceNode *node, SourceValue *cell);
static bool source_reference_place_planned(SourceContext *ctx, SourceNode *node,
    const SourceReferencePlan *plan, SourceValue *cell);
static bool source_reference_effects(SourceContext *ctx, SourceNode *node, SourceReferencePlan **output);
static bool source_reference_disjoint(SourceContext *ctx, SourceNode *earlier, SourceNode *later);
#include "xxir_source_flow.inc.c"
static XrXirStatus source_json_class_argument(SourceContext *, SourceNode *, const XrXirProofContext *,
    uint32_t forwarder, uint32_t parameter, XrXirType);
static bool source_instantiation_prove(SourceContext *ctx, SourceNode *node,
    XrXirDeclarationContext callee, SourceSubstitution substitution) {
    XrXirDeclarations declarations;
    XrXirModule view = source_module_view(ctx,&declarations);
    XrXirProofContext context = {&view,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    for (uint32_t i = 0; i < substitution.count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirConstraintUse use = {&view,callee,i,substitution.types,substitution.count};
        bool result = callee.kind == XR_XIR_CONTEXT_FUNCTION &&
            xr_xir_binder_kind(&ctx->generics[callee.declaration],i) == XR_XIR_BINDER_RESULT_VARIABLE;
        XrXirStatus status = result ? xr_xir_compile_result_argument(&ctx->compile, &view, ctx->function, substitution.types[i]) : XR_XIR_OK;
        if (status == XR_XIR_OK) status = xir_compile_constraints_prove_controlled(&ctx->compile, &context, &use,ctx->request);
        if (status == XR_XIR_UNSUPPORTED &&
            callee.kind == XR_XIR_CONTEXT_FUNCTION &&
            xir_json_constructor_reader_schema(&ctx->types, substitution.types[i]))
            status = source_json_class_argument(ctx, node, &context, callee.declaration, i, substitution.types[i]);
        if (status == XR_XIR_OK)
            status = xr_xir_compile_type_access(&ctx->compile, &view, ctx->function, substitution.types[i]);
        if (status != XR_XIR_OK)
            return source_fail(ctx,node,status,"type argument does not prove the declared constraint");
    }
    return true;
}
static bool source_instantiation(SourceContext *ctx, SourceNode *node, XrXirDeclarationContext callee,
    SourceTypeArguments *arguments) {
    uint32_t expected = callee.kind == XR_XIR_CONTEXT_FUNCTION ? ctx->generics[callee.declaration].parameter_count :
        ctx->nominals.declarations[callee.declaration].parameter_count;
    uint32_t count = arguments->count;
    if (count > 65536 || count != expected || (count && !arguments->refs))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"declaration requires its exact explicit type arguments");
    XrXirType *types = count ? source_alloc(ctx,count,sizeof(*types)) : NULL;
    if (count && !types) return false;
    const XrXirConstraint *constraints=callee.kind==XR_XIR_CONTEXT_FUNCTION ?
        ctx->generics[callee.declaration].constraints : ctx->nominals.declarations[callee.declaration].constraints;
    if (count && !constraints) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"type argument binder is missing");
    uint32_t *markers=count ? source_alloc(ctx,count,sizeof(*markers)) : NULL;
    if (count && !markers) return false;
    for (uint32_t i=0;i<count;++i) markers[i]=constraints[i].markers;
    for (uint32_t i=0;i<count;++i) {
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        bool ok=(markers[i] & XR_XIR_CONSTRAINT_ERROR) ?
            source_error_type_ref(ctx,arguments->refs[i],&types[i]) : source_type(ctx,arguments->refs[i],&types[i]);
        if (!ok) return false;
    }
    source_retire_array(ctx,markers);
    SourceSubstitution substitution = {types,count};
    if (!source_instantiation_prove(ctx,node,callee,substitution)) return false;
    arguments->substitution = substitution; return true;
}
#include "xxir_source_arguments.inc.c"
#include "xxir_source_inference_result.inc.c"
#include "xxir_source_tuple.inc.c"
static bool source_json_encoding_operand(SourceContext *, SourceNode *, SourceValue *);
static bool source_json_encode_record(SourceContext *, SourceNode *, SourceValue, unsigned, SourceValue *);
static bool source_json_carrier(SourceContext *, SourceNode *, SourceValue *);
#include "xxir_source_call_plan.inc.c"
#include "xxir_source_rest_arguments.inc.c"
static bool source_unsafe_call(SourceContext *,SourceNode *,uint32_t);
static bool source_unsafe_value(SourceContext *,SourceNode *,uint32_t);
#include "xxir_source_direct_arguments.inc.c"
#include "xxir_source_indirect_call.inc.c"
#include "xxir_source_native_read_arguments.inc.c"
static bool source_value_place(SourceContext *ctx, SourceNode *node, SourceValue *place);
typedef enum SourceArrayRecipe {
    SOURCE_ARRAY_NONE, SOURCE_ARRAY_MAP, SOURCE_ARRAY_FILTER, SOURCE_ARRAY_REDUCE, SOURCE_ARRAY_FOR_EACH,
    SOURCE_ARRAY_FIND, SOURCE_ARRAY_FIND_INDEX, SOURCE_ARRAY_EVERY, SOURCE_ARRAY_SOME,
    SOURCE_ARRAY_CONTAINS, SOURCE_ARRAY_INDEX_OF, SOURCE_ARRAY_JOIN, SOURCE_ARRAY_CLEAR,
    SOURCE_ARRAY_REVERSE, SOURCE_ARRAY_UNSHIFT, SOURCE_ARRAY_POP, SOURCE_ARRAY_SHIFT, SOURCE_ARRAY_RESIZE,
    SOURCE_ARRAY_ENTRIES, SOURCE_ARRAY_FILL, SOURCE_ARRAY_CONCAT, SOURCE_ARRAY_SORT
} SourceArrayRecipe;
/* A guarded recipe region rejoins the actual current CFG. */
typedef struct SourceGuard { uint32_t branch, jump; bool jumped, when_false; } SourceGuard;
static bool source_guard_open(SourceContext *ctx,SourceValue condition,bool when_false,SourceGuard *guard);
static bool source_guard_close(SourceContext *ctx,SourceGuard *guard);
typedef struct SourceCounter {
    SourceValue cursor, index, bound;
    uint32_t head, branch, last_branch;
    bool inclusive;
    SourceLoop loop;
} SourceCounter;
static bool source_counter_open(SourceContext *, SourceValue, SourceValue, bool, SourceCounter *);
static bool source_counter_close(SourceContext *, SourceCounter *);
static SourceArrayRecipe source_array_recipe(XrNativeOperation operation);
static bool source_string_join_call(SourceContext *, SourceNode *, SourceValue *);
static bool source_array_recipe_call(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    const SourceValue *evaluated, SourceValue *value);
static bool source_range_is(SourceContext *ctx,XrXirType type);
static bool source_range_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value);
static bool source_range_index(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceNode *index,SourceValue *value);
static bool source_mem_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value);
static bool source_scalar_text(SourceContext *, SourceNode *, SourceValue, XrXirTypedCastRole, SourceValue *);
static bool source_copy_result_type(SourceContext *, XrXirType, XrXirType *);
static bool source_interface_array(SourceContext *,SourceNode *,const XrXirTypedArrayInterface *,SourceValue *,XrXirTypedCollectionEntry *);
static bool source_interface_call(SourceContext *,SourceNode *,SourceValue,const XrXirTypedInterfaceView *,SourceValue *);
#include "xxir_source_array.inc.c"
#include "xxir_source_pointer.inc.c"
static bool source_hash_for_each(SourceContext *ctx, SourceNode *node, const SourceValue *evaluated,
    XrXirType receiver_type, SourceValue *value);
#include "xxir_source_map_literal_metadata.inc.c"
#include "xxir_source_collection_key.inc.c"
#include "xxir_source_hash.inc.c"
#include "xxir_source_index.inc.c"
static bool source_string_owned_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
static bool source_string_runes_signature(SourceContext *ctx,SourceNode *node,
    XrXirType receiver,const XrNativeMemberDeclaration *member,XrXirType *type);
static bool source_string_runes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
#include "xxir_source_string.inc.c"
static bool source_literal_append(SourceContext *ctx, SourceNode *node, const char *bytes,
    size_t length, uint32_t *literal);
#include "xxir_source_integer_methods.inc.c"
#include "xxir_source_scalar_methods.inc.c"
static SourceName *source_constructor_receiver(SourceContext *ctx, SourceNode *node);
static bool source_constructor_field(SourceContext *ctx, SourceNode *node, const char *name, SourceValue *value, SourceNode *incoming);
static bool source_constructor_array_place(SourceContext *ctx, SourceNode *node, XrXirType receiver, SourceValue *place);
#include "xxir_source_nominal_contract.inc.c"
#include "xxir_source_struct.inc.c"
#include "xxir_source_path_prelude.inc.c"
#include "xxir_source_path.inc.c"
#include "xxir_source_ref_overlap.inc.c"
static bool source_literal_append(SourceContext *ctx, SourceNode *node, const char *bytes,
    size_t length, uint32_t *literal) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!literal || (length && !bytes))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "string literal bytes are missing");
    if (length > UINT32_MAX || ctx->literal_count == UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BUDGET, "string literal exceeds format limit");
    bool grow = ctx->literal_count == ctx->literal_capacity;
    uint32_t capacity = ctx->literal_capacity;
    if (grow) {
        if (capacity > UINT32_MAX / 2)
            return source_fail(ctx, node, XR_XIR_BUDGET, "literal capacity overflow");
        capacity = capacity ? capacity * 2 : 16;
    }
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (grow) {

        XrXirLiteral *literals = source_alloc(ctx, capacity, sizeof(*literals));
        if (!literals) return false;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!source_copy_bytes(ctx, NULL, literals, ctx->literals, ctx->literal_count * sizeof(*literals))) return false;
        source_retire_array(ctx,ctx->literals);
        ctx->literals = literals; ctx->literal_capacity = capacity;
    }
    uint32_t id = ctx->literal_count;
    ctx->literals[id] = (XrXirLiteral){bytes, (uint32_t)length};
    ++ctx->literal_count; *literal = id;
    return true;
}
static bool source_string_literal(SourceContext *ctx, SourceNode *node, const char *bytes,
    size_t length, SourceValue *value) {
    uint32_t id;
    return source_literal_append(ctx, node, bytes, length, &id) &&
        source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_STRING, XR_XIR_STRING, {0, 0}, {0, 0}, id, {0}}, value);
}
/* A Unit expression has already run for its effects. Only print and
 * interpolation need this spelling, never an operand for a Unit SSA value. */
static const XrXirLiteral source_unit_display = {"()", 2};
static bool source_unit_text(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    return source_string_literal(ctx, node, source_unit_display.bytes, source_unit_display.length, value);
}
#include "xxir_source_nullable_text.inc.c"
#include "xxir_source_enum.inc.c"
#include "xxir_source_enum_text.inc.c"
#include "xxir_source_type_name.inc.c"
#include "xxir_source_collection_diagnostic.inc.c"
#include "xxir_source_type_obligation.inc.c"
#include "xxir_source_defaults.inc.c"
#include "xxir_source_atomic_calls.inc.c"
#include "xxir_source_channel_calls.inc.c"
static bool source_function_call(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceName *target,SourceExpectedType result_context,SourceValue *value);
#include "xxir_source_buffer_scoped.inc.c"
#include "xxir_source_protected_slot.inc.c"
#include "xxir_source_move.inc.c"
#include "xxir_source_constructors.inc.c"
#include "xxir_source_range.inc.c"
static bool finish_body(SourceContext *ctx);
static bool source_generator_yield(SourceContext *ctx,SourceNode *node,bool top);
#include "xxir_source_requirement_calls.inc.c"
#include "xxir_source_requirement_values.inc.c"
#include "xxir_source_methods.inc.c"
static bool source_mem_length_marker(SourceContext *ctx,uint32_t nominal,const SourceTypeRef *ref) {
    if (!ref || source_type_ref_form(ctx, ref).kind!=XR_TREF_NAMED || source_type_ref_form(ctx, ref).nchildren || !source_type_ref_form(ctx, ref).name ||
        !source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Lengthable") || !source_mem_buffer(ctx,nominal)) return false;
    uint32_t saved=ctx->module;ctx->module=ctx->nominal_sources[nominal]->module;
    bool shadowed=visible_name(ctx,source_type_ref_form(ctx, ref).name)!=NULL;ctx->module=saved;
    if (shadowed) return false;
    SourceName *method=find_name(ctx,ctx->nominal_methods[nominal],"__operator_len");
    if (!method || !method->node || source_form(ctx, method->node)!=AST_METHOD_DECL) return false;
    SourceMethodDeclForm declared=source_method_decl_form(ctx, method->node);
    if (!source_mem_method_contract(ctx,ctx->nominal_sources[nominal],&declared)) return false;
    const XrXirFunction *body=&ctx->functions[method->index];
    return body->parameter_count==1 && body->result==XR_XIR_I64 && body->error_type==XR_XIR_NEVER &&
        !ctx->generics[method->index].parameter_count;
}
static bool source_mem_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value) {
    const XrXirTypeNode *type=xr_xir_type_node(&ctx->types,receiver.type);
    if (!type || type->kind!=XR_XIR_TYPE_NOMINAL || !source_mem_buffer(ctx,type->nominal.declaration))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"len receiver family is not admitted");
    SourceName *method=source_method_find(ctx,receiver.type,"__operator_len");
    const XrXirFunctionIdentity *id=source_method_identity(ctx,node,method);
    if (!id) return false;
    const XrXirFunction *body=&ctx->functions[method->index];
    if (id->method_kind!=XR_XIR_READ_METHOD || body->parameter_count!=1 || body->parameters[0]!=receiver.type ||
        body->result!=XR_XIR_I64 || body->error_type!=XR_XIR_NEVER)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Buffer length declaration has an inconsistent signature");
    return source_query_target_token_reference(ctx,source_call_expr_form(ctx, node).callee,method->declaration,XR_XIR_SOURCE_CALL) &&
        source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_CALL,.type=XR_XIR_I64,.immediate=method->index},&receiver,1,value);
}
static SourceName *source_core_assertion(SourceContext *ctx, SourceNode *site, uint32_t intrinsic);
static SourceName *source_builtin_value(SourceContext *ctx, SourceNode *node, const char *name) {
    size_t length = source_text_size(ctx, name);
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    const XrCoreIntrinsicDesc *intrinsic = xr_core_intrinsic_by_source_name(name, length);
    return intrinsic && intrinsic->id == XR_CORE_BUILTIN_ASSERT ?
        source_core_assertion(ctx, node, intrinsic->id) : NULL;
}
static bool source_string_conversion(SourceContext *, SourceNode *, SourceValue, XrXirTypedCastRole, SourceValue *);
#include "xxir_source_rune.inc.c"
#include "xxir_source_json_class_decode.inc.c"
static bool source_json_parse_record(SourceContext *, SourceNode *, const SourceDirectArguments *,
    const SourceJsonClassSchema *, SourceValue *);
static bool source_json_parse_optional_record(SourceContext *, SourceNode *, const SourceDirectArguments *,
    const SourceJsonClassSchema *, XrXirType, SourceValue *);
static bool source_json_parse_record_collection(SourceContext *, SourceNode *, const SourceDirectArguments *,
    XrXirType, bool, const SourceJsonClassSchema *, SourceValue *);
static bool source_json_parse_optional_collection(SourceContext *, SourceNode *, const SourceDirectArguments *,
    XrXirType, XrXirType, const SourceJsonClassSchema *, SourceValue *);
static bool source_json_parse_nested_array(SourceContext *, SourceNode *, const SourceDirectArguments *, SourceValue *);
static bool source_json_parse_closed_record(SourceContext *, SourceNode *, const SourceDirectArguments *, SourceValue *);
static bool source_module_dependency(SourceContext *, uint32_t, uint32_t);
static bool source_function_call(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceName *target,SourceExpectedType result_context,SourceValue *value) {
    /* A governed host fact answers its private callable from the declared
     * compilation target, so no body or runtime entry exists for the call. */
    const XrNativeEntry *fact = xr_native_entry(ctx->identities[target->index].native_callable);
    if (fact && (fact->flags & XR_NATIVE_ENTRY_TARGET)) {
        bool matches = false;
        if (!xr_target_fact_matches(&ctx->target, fact->target, &matches))
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "host fact has no admitted target query");
        SourceNode *reference=source_form(ctx, node)==AST_CALL_EXPR?source_call_expr_form(ctx, node).callee:node;
        if (!source_query_reference(ctx,reference,binding,target,XR_XIR_SOURCE_CALL)) return false;
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},
            matches ? 1 : 0,{0}},value);
    }
    const bool encoding = source_form(ctx, node) == AST_CALL_EXPR && ctx->json_encode_module &&
        ctx->identities[target->index].module + 1 == ctx->json_encode_module &&
        source_json_member(ctx, source_call_expr_form(ctx, node).callee, "stringify");
    const bool path_reader = source_form(ctx, node) == AST_CALL_EXPR && ctx->json_dynamic_module &&
        ctx->identities[target->index].module + 1 == ctx->json_dynamic_module;
    const bool path_get = path_reader && source_json_member(ctx, source_call_expr_form(ctx, node).callee, "get");
    const bool path_require = source_form(ctx, node) == AST_CALL_EXPR && ctx->json_require_module &&
        ctx->identities[target->index].module + 1 == ctx->json_require_module &&
        source_json_member(ctx, source_call_expr_form(ctx, node).callee, "require");
    const bool path_root = path_get || path_require ||
        (path_reader && source_json_member(ctx, source_call_expr_form(ctx, node).callee, "containsPath"));
    const bool lexical_parse = source_form(ctx, node) == AST_CALL_EXPR && ctx->json_parse_module &&
        target->index == ctx->json_parse.caller && source_json_member(ctx, source_call_expr_form(ctx, node).callee, "parse");
    SourceJsonClassSchema *classes = NULL;
    SourceDirectRequest direct={.function=target->index,.expected_result=result_context,
        .json_encoding=encoding,.json_path_root=path_root,.json_path_projection=path_get || path_require,
        .json_parse_classes=lexical_parse ? &classes : NULL};
    SourceDirectArguments prepared={0};
    if (!source_direct_arguments(ctx,node,&direct,&prepared)) return false;
    /* An inferred WithRest result carries the same public type dependency as
     * writing its name. Do not add a source-level namespace import. */
    if (ctx->json_types_module && xir_json_with_rest_payload(&ctx->types, prepared.result) &&
        !source_module_dependency(ctx, ctx->module, ctx->json_types_module - 1)) return false;
    XrXirOp kind=(ctx->identities[target->index].promises & XR_XIR_FUNCTION_GENERATOR) ?
        XR_XIR_GENERATOR_NEW : XR_XIR_CALL;
    XrXirInstruction call_op={kind,prepared.result,{0},{0},target->index,{0}};
    SourceNode *reference=source_form(ctx, node)==AST_CALL_EXPR?source_call_expr_form(ctx, node).callee:node;
    uint32_t reference_before=ctx->query.reference_count;
    XrXirType optional_record = lexical_parse ? source_json_optional_record_payload(ctx, prepared.result) : XR_XIR_UNIT;
    XrXirType optional_payload = lexical_parse ? xr_xir_nullable_element(&ctx->types, prepared.result) : XR_XIR_UNIT;
    XrXirType record_element = lexical_parse ?
        xir_json_lexical_record_array_element(&ctx->types, optional_payload ? optional_payload : prepared.result) : XR_XIR_UNIT;
    XrXirType record_map = lexical_parse ?
        xir_json_record_map_element(&ctx->types, optional_payload ? optional_payload : prepared.result) : XR_XIR_UNIT;
    bool nested_array = lexical_parse && xir_json_scalar_tree_leaf(&ctx->types, prepared.result);
    if (lexical_parse && (xr_xir_type_is_struct(&ctx->types, prepared.result) || classes || optional_record ||
            record_element || record_map || nested_array)) {
        if (!source_query_reference(ctx,reference,binding,target,XR_XIR_SOURCE_CALL) ||
            !source_direct_call_signature(ctx,node,target->index,&prepared,reference_before)) return false;
        if (optional_record)
            return source_json_parse_optional_record(ctx, node, &prepared, classes, optional_record, value);
        if ((record_element || record_map) && optional_payload)
            return source_json_parse_optional_collection(ctx, node, &prepared, optional_payload, record_map, classes, value);
        if (record_element)
            return source_json_parse_record_collection(ctx, node, &prepared, record_element, false, classes, value);
        if (record_map)
            return source_json_parse_record_collection(ctx, node, &prepared, record_map, true, classes, value);
        if (nested_array)
            return source_json_parse_nested_array(ctx, node, &prepared, value);
        if (!classes && !ctx->comptime_capacity && !ctx->literal_definition &&
            !ctx->identities[ctx->function].nominal_owner && !xr_xir_type_span(&ctx->types, prepared.result))
            return source_json_parse_closed_record(ctx, node, &prepared, value);
        return source_json_parse_record(ctx, node, &prepared, classes, value);
    }
    return source_type_arguments(ctx,node,prepared.substitution.types,prepared.substitution.count,&call_op) &&
        source_query_reference(ctx,reference,binding,target,XR_XIR_SOURCE_CALL) &&
        source_direct_call_signature(ctx,node,target->index,&prepared,reference_before) &&
        source_hir_call_group(ctx,prepared.signature,call_op,prepared.values,value);
}
#include "xxir_source_task_call.inc.c"
#include "xxir_source_thread.inc.c"
#include "xxir_source_iterator_call.inc.c"
#include "xxir_source_from_utf8.inc.c"
#include "xxir_source_from_utf8_lossy.inc.c"
#include "xxir_source_task_aggregate.inc.c"
static bool source_json_parse_argument(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    XrXirType parameter;
    if (ctx->function != ctx->json_parse.caller || ctx->has_json_parse ||
        ctx->active_expression->binding || !source_type(ctx, call.type_args[0], &parameter) ||
        parameter != (XrXirType)XR_XIR_TYPE_PARAMETER_BASE)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "invalid JSON scalar reader selection");
    SourceValue arguments[2];
    if (!source_plan_expression(ctx, call.arguments[0],
            (SourceExpectedType){.present=true, .type=XR_XIR_STRING}, &arguments[0])) return false;
    if (arguments[0].type != XR_XIR_STRING || arguments[0].id != 0)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON scalar reader requires its text parameter");
    if (call.arg_count == 2) {
        XrXirType policy = ctx->functions[ctx->function].parameters[1];
        if (!source_plan_expression(ctx, call.arguments[1],
                (SourceExpectedType){.present=true,.type=policy}, &arguments[1])) return false;
        if (arguments[1].type != policy || arguments[1].id != 1)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON reader requires its policy parameter");
    }
    if (!source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_INVOKE_JSON_PARSE, .type=parameter},
            arguments, (uint32_t)call.arg_count, value)) return false;
    ctx->has_json_parse = true;
    return true;
}

/* Feed the governed indexed reader's owned String vectors into the same
 * checked Map constructor as materialized decoding. The marker is private
 * to that one declaration and has no public function binding. */
static bool source_json_string_map_construct(SourceContext *ctx, SourceNode *node,
    const SourceName *builder, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrXirFunction *function = &ctx->functions[builder->index];
    const XrXirType type = function->result;
    SourceName *error = source_json_nominal(ctx, "JSON", "ParseError");
    if (call.arg_count != 2 || call.type_arg_count || !call.arguments ||
        !error || function->error_type != error->type || function->parameter_count != 3 ||
        xr_xir_array_element(&ctx->types, function->parameters[0]) != XR_XIR_U8 ||
        xr_xir_array_element(&ctx->types, function->parameters[1]) != XR_XIR_I64 ||
        function->parameters[2] != XR_XIR_I64 || function->consume_parameter_count ||
        function->escaping_parameter_count || ctx->generics[builder->index].parameter_count ||
        !xr_xir_json_string_map_type(&ctx->types, type, XR_XIR_STRING))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "invalid indexed JSON String Map construction");

    XrXirType array;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &array) || !source_native_array_declaration(ctx))
        return false;
    SourceValue vectors[2] = {{0}};
    for (uint32_t a = 0; a < 2; ++a) {
        if (!call.arguments[a] || (call.arg_labels && call.arg_labels[a].name) ||
            (call.arg_accesses && call.arg_accesses[a] != XR_CALL_ARG_PLAIN))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "indexed JSON String Map requires two ordered String arrays");
        if (!source_plan_expression(ctx, call.arguments[a], (SourceExpectedType){.present=true,.type=array},
                &vectors[a])) return false;
        if (vectors[a].type != array)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "indexed JSON String Map requires two ordered String arrays");
    }
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_NEW,.type=type}, vectors, 2, value);
}

static SourceName *source_json_encoder(SourceContext *ctx, SourceNode *member) {
    SourceName *error = source_json_nominal(ctx, "JSON", "EncodeError");
    SourceName *writer = source_json_declaration(ctx, ctx->json_encode_module, "jsonWriteDocument");
    if (error && writer && writer->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, writer)) {
        uint32_t index = writer->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == 2 && function->parameters[0] == XR_XIR_JSON_VALUE &&
            function->parameters[1] == XR_XIR_I64 && function->result == XR_XIR_STRING &&
            function->error_type == error->type && !function->consume_parameter_count &&
            !function->escaping_parameter_count && !ctx->generics[index].parameter_count) {
            const XrXirDefaultBinding *value = NULL, *indent = NULL;
            if (!source_default_binding_get(ctx, member, index, 0, &value) ||
                !source_default_binding_get(ctx, member, index, 1, &indent)) return NULL;
            XrXirTypedSignatureInput signature = {.family=XR_XIR_TYPED_CALL_FUNCTION,.function=index,.count=2};
            XrXirTypedCallDeclarationNames names = {0};
            XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
            if (status == XR_XIR_OK && !value && indent && names.count == 2 && names.parameters &&
                names.parameters[0].length == 5 && names.parameters[1].length == 6 &&
                source_span_same(ctx, member, names.parameters[0].bytes, "value", 5) &&
                source_span_same(ctx, member, names.parameters[1].bytes, "indent", 6)) return writer;
        }
    }
    source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, "JSON.stringify requires its exported document encoder");
    return NULL;
}

static SourceName *source_json_path_declaration(SourceContext *ctx, SourceNode *member,
    uint32_t owner, const char *name, XrXirType result, XrXirType error) {
    SourceName *target = source_json_declaration(ctx, owner, name);
    XrXirType path;
    if (!source_json_path_type(ctx, &path)) return NULL;
    if (target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        const uint32_t index = target->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == 2 && function->parameters[0] == XR_XIR_JSON_VALUE &&
            function->parameters[1] == path && function->result == result &&
            function->error_type == error && !function->consume_parameter_count &&
            !function->escaping_parameter_count && !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            const XrXirDefaultBinding *root = NULL, *segments = NULL;
            if (!source_default_binding_get(ctx, member, index, 0, &root) ||
                !source_default_binding_get(ctx, member, index, 1, &segments)) return NULL;
            XrXirTypedSignatureInput signature = {.family=XR_XIR_TYPED_CALL_FUNCTION,.function=index,.count=2};
            XrXirTypedCallDeclarationNames names = {0};
            XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
            if (status == XR_XIR_OK && !root && !segments && names.count == 2 && names.parameters &&
                names.parameters[0].length == 4 && names.parameters[1].length == 4 &&
                source_span_same(ctx, member, names.parameters[0].bytes, "root", 4) &&
                source_span_same(ctx, member, names.parameters[1].bytes, "path", 4)) return target;
        }
    }
    source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, "JSON path access requires its exported reader");
    return NULL;
}

static SourceName *source_json_path_reader(SourceContext *ctx, SourceNode *member, bool locate) {
    XrXirType result = XR_XIR_BOOL;
    if (locate && !source_nullable_type(ctx, XR_XIR_JSON_VALUE, &result)) return NULL;
    return source_json_path_declaration(ctx, member, ctx->json_dynamic_module,
        locate ? "jsonLocatePath" : "jsonContainsPath", result, XR_XIR_NEVER);
}

static SourceName *source_json_callable(SourceContext *ctx, SourceNode *member) {
    if (!member || source_form(ctx, member)!=AST_MEMBER_ACCESS) return NULL;
    SourceMemberAccessForm access = source_member_access_form(ctx, member);
    if (!access.object || source_form(ctx, access.object)!=AST_VARIABLE ||
        !source_text_same(ctx, member, source_variable_form(ctx, access.object).name, "JSON")) return NULL;
    if (source_json_member(ctx, member, "stringify")) return source_json_encoder(ctx, member);
    if (source_json_member(ctx, member, "containsPath")) return source_json_path_reader(ctx, member, false);
    if (source_text_same(ctx, member, access.name, "parse")) {
        if (!source_json_namespace_available(ctx)) return NULL;
        SourceName *target = source_json_declaration(ctx, ctx->json_parse_module, "jsonParseScalarDocument");
        if (target && target->kind == SOURCE_FUNCTION && target->index == ctx->json_parse.caller) return target;
        source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported scalar reader");
        return NULL;
    }
    const char *dynamic = source_json_dynamic_declaration(ctx, access.name);
    bool syntax=source_text_same(ctx, member, access.name, "isValid");
    const SourceJsonInspector *inspector=(syntax || dynamic) ? NULL : source_json_inspector(ctx, access.name);
    if ((!syntax && !dynamic && !inspector) || !source_json_namespace_available(ctx)) return NULL;
    uint32_t owner=dynamic ? ctx->json_dynamic_module : syntax ? ctx->json_syntax_module : ctx->json_inspection_module;
    if (!owner) return NULL;
    const char *declaration=dynamic ? dynamic : syntax ? "jsonValid" : inspector->declaration;
    const char *label=(syntax || dynamic) ? "text" : "value";
    size_t label_length=(syntax || dynamic) ? 4 : 5;
    XrXirType parameter=(syntax || dynamic) ? XR_XIR_STRING : XR_XIR_JSON_VALUE;
    XrXirType result=dynamic ? XR_XIR_JSON_VALUE : syntax ? XR_XIR_BOOL : inspector->result;
    XrXirType error_type=XR_XIR_NEVER;
    if (dynamic) {
        SourceName *error=source_json_nominal(ctx, "JSON", "ParseError");
        if (!error) {
            source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, "JSON dynamic parsing requires its ParseError declaration");
            return NULL;
        }
        error_type=error->type;
        if (source_text_same(ctx, member, access.name, "parseObject") &&
            !source_json_object_type(ctx, &result)) return NULL;
    }
    SourceName *target = source_json_declaration(ctx, owner, declaration);
    if (target && target->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, target)) {
        uint32_t index = target->index;
        const XrXirFunction *function = &ctx->functions[index];
        if (function->parameter_count == 1 && function->parameters[0] == parameter &&
            function->result == result && function->error_type == error_type &&
            !function->consume_parameter_count && !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            const XrXirDefaultBinding *default_value = NULL;
            XrXirTypedSignatureInput signature = {.family=XR_XIR_TYPED_CALL_FUNCTION, .function=index, .count=1};
            XrXirTypedCallDeclarationNames names = {0};
            XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
            if (status != XR_XIR_OK) {
                source_fail(ctx, member, status, (syntax || dynamic) ? "JSON reader requires a named text parameter" :
                    "JSON inspection requires a named value parameter");
                return NULL;
            }
            if (!source_default_binding_get(ctx, member, index, 0, &default_value)) return NULL;
            if (!default_value && names.count == 1 && names.parameters && names.parameters[0].length == label_length &&
                source_span_same(ctx, member, names.parameters[0].bytes, label, label_length)) return target;
        }
    }
    source_fail(ctx, member, XR_XIR_BAD_STRUCTURE, dynamic ? "JSON dynamic parsing requires its exported reader" :
        syntax ? "JSON.isValid requires its exported string validator" : "JSON inspection requires its exported declaration");
    return NULL;
}
#include "xxir_source_json_record_parse.inc.c"
#include "xxir_source_json_parse_rest.inc.c"
static bool source_json_value_call(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    if (!source_json_value_arguments(ctx, node)) return false;
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceExpectedType parameter = {0};
    if (call.type_arg_count) {
        parameter.present = true;
        if (!source_type(ctx, call.type_args[0], &parameter.type)) return false;
    }
    SourceNode *argument = call.arguments[0];
    SourceValue input;
    if ((!parameter.present && !source_json_encoding_hint(ctx, argument, &parameter)) ||
        !source_plan_expression(ctx, argument, parameter, &input)) return false;
    if (!source_json_encoding_operand(ctx, argument, &input)) return false;
    *value = input;
    return true;
}
static bool source_json_projection_argument(SourceContext *ctx, SourceNode *site, SourceValue *input) {
    const SourceExpectedType expected = {.present=true,.type=XR_XIR_JSON_VALUE};
    XrXirTypedConversion conversion;
    return source_conversion_plan(ctx, site, input->type, expected, &conversion) &&
        source_conversion_emit(ctx, &conversion, input);
}

static bool source_json_project_optional(SourceContext *ctx, SourceValue input,
    XrXirJsonArm arm, XrXirType member, SourceValue *value) {
    XrXirType optional;
    SourceValue condition, payload, present, absent;
    if (!source_nullable_type(ctx, member, &optional) ||
        !source_json_test_arm(ctx, input, arm, &condition)) return false;

    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t branch = body->count, yes = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,.args={condition.id}}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=member,.args={input.id},.immediate=arm}, &payload) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=optional,.args={payload.id}}, &present))
        return false;
    uint32_t yes_jump = body->count, no = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, &absent))
        return false;
    uint32_t no_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0] = yes;
    body->recipes[branch].instruction.targets[1] = no;
    body->recipes[yes_jump].instruction.targets[0] = join;
    body->recipes[no_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=yes}, present, {.type=XR_XIR_UNIT,.id=no}, absent};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=optional}, inputs, 4, value);
}

static bool source_json_projection_call(SourceContext *ctx, SourceNode *node,
    XrXirJsonArm arm, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count != 1 || !call.arguments || !call.arguments[0] || call.default_arg_count ||
        call.type_arg_count || (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN) ||
        (call.arg_labels && call.arg_labels[0].name &&
            !source_text_same(ctx, node, call.arg_labels[0].name, "value")) ||
        source_form(ctx, call.arguments[0]) == AST_SPREAD_EXPR)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON container projection requires one READ value");

    XrXirType member;
    bool received = arm == XR_XIR_JSON_ARRAY_ARM ?
        source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_JSON_VALUE}, &member) :
        source_json_object_type(ctx, &member);
    SourceValue input;
    return received &&
        source_plan_expression(ctx, call.arguments[0], (SourceExpectedType){.present=true,.type=XR_XIR_JSON_VALUE}, &input) &&
        source_json_projection_argument(ctx, call.arguments[0], &input) &&
        source_json_project_optional(ctx, input, arm, member, value);
}

static bool source_json_schema_decoding(const XrXirTypes *, XrXirType, bool);
static bool source_json_decode_checked(SourceContext *, SourceNode *, XrXirType, SourceValue,
    const SourceValue *, bool, bool, SourceValue *);
static bool source_json_require_checked(SourceContext *, SourceNode *, XrXirType, XrXirType,
    SourceName *, bool deferred, SourceValue *);

static bool source_json_deferred_decode(SourceContext *ctx, SourceNode *node, XrXirType target,
    const char *diagnostic, bool *deferred) {
    *deferred = xr_xir_type_is_parameter(target);
    if (!*deferred) return true;
    const XrXirGeneric *generic = &ctx->generics[ctx->function];
    uint32_t parameter = (uint32_t)target - XR_XIR_TYPE_PARAMETER_BASE;
    if (parameter >= generic->parameter_count || xr_xir_binder_kind(generic, parameter) != XR_XIR_BINDER_TYPE ||
        !generic->constraints || !(generic->constraints[parameter].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, diagnostic);
    return true;
}

static bool source_json_deferred_projection(SourceContext *ctx, SourceNode *node, XrXirType target,
    SourceValue input, const SourceValue *explicit_policy, SourceValue *output) {
    SourceValue policy;
    if (explicit_policy) policy = *explicit_policy;
    else {
        SourceName *declaration = source_json_nominal(ctx, "JSON", "UnknownFields");
        if (!declaration)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON decoding requires its UnknownFields declaration");
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_NEW,.type=declaration->type}, &policy))
            return false;
    }
    XrXirType optional;
    XrXirOp decoder = input.type == XR_XIR_JSON_VALUE ? XR_XIR_JSON_DECODE_VALUE : XR_XIR_JSON_DECODE_OBJECT;
    SourceValue operands[] = {input, policy};
    return source_nullable_type(ctx, target, &optional) &&
        source_recipe_group(ctx, (XrXirInstruction){.op=decoder,.type=optional}, operands, 2, output);
}

static bool source_json_decode_call(SourceContext *ctx, SourceNode *node,
    SourceExpectedType result_context, bool from_object, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count < 1 || call.arg_count > 2 || !call.arguments ||
        call.type_arg_count > 1 || (call.type_arg_count && (!call.type_args || !call.type_args[0])))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding requires a value and at most one policy and type argument");

    XrXirType target;
    if (call.type_arg_count) {
        if (!source_type(ctx, call.type_args[0], &target)) return false;
    } else {
        if (!result_context.present || !xr_xir_type_is_nullable(&ctx->types, result_context.type))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding requires a type argument or a nullable result context");
        target = xr_xir_nullable_element(&ctx->types, result_context.type);
    }
    XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, target);
    const bool direct_array = xir_json_direct_materialized_array(&ctx->types, target);
    const bool schema = !(from_object && direct_array) && source_json_schema_decoding(&ctx->types, target, !from_object);
    bool deferred = false;
    if (!source_json_deferred_decode(ctx, node, target, from_object ?
            "JSON.decodeObject requires a JSON.Decodable type parameter" :
            "JSON.decode requires a JSON.Decodable type parameter", &deferred)) return false;
    if (!deferred && !schema && !direct_array && target != XR_XIR_JSON_VALUE && arm == XR_XIR_JSON_ARM_COUNT)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON decoding target has no admitted decoder");

    XrXirType input_type = XR_XIR_JSON_VALUE;
    if (from_object && !source_json_object_type(ctx, &input_type)) return false;
    SourceValue input = {0}, policy_value = {0};
    bool bound[2] = {0};
    bool named = false;
    for (int i = 0; i < call.arg_count; ++i) {
        SourceNode *argument = call.arguments[i];
        if (!argument || source_form(ctx, argument) == AST_SPREAD_EXPR ||
            (call.arg_accesses && call.arg_accesses[i] != XR_CALL_ARG_PLAIN))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding takes READ arguments");
        const char *label = call.arg_labels ? call.arg_labels[i].name : NULL;
        unsigned parameter;
        if (label) {
            named = true;
            if (source_text_same(ctx, node, label, "value")) parameter = 0;
            else if (source_text_same(ctx, node, label, "unknown")) parameter = 1;
            else return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding has no parameter with this label");
        } else {
            if (named) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "positional argument follows a named argument");
            parameter = (unsigned)i;
        }
        if (bound[parameter])
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding has multiple arguments for one parameter");
        bound[parameter] = true;

        SourceValue actual;
        XrXirType expected = input_type;
        if (parameter == 1) {
            SourceName *policy = source_json_nominal(ctx, "JSON", "UnknownFields");
            if (!policy)
                return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON decoding requires its UnknownFields declaration");
            expected = policy->type;
        }
        SourceExpectedType context = {.present=true,.type=expected};
        XrXirTypedConversion conversion;
        if (!source_plan_expression(ctx, argument, context, &actual) ||
            !source_conversion_plan(ctx, argument, actual.type, context, &conversion) ||
            !source_conversion_emit(ctx, &conversion, &actual)) return false;
        if (parameter == 0) input = actual;
        else policy_value = actual;
    }
    if (!bound[0]) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON decoding requires its value argument");

    if (deferred) return source_json_deferred_projection(ctx, node, target, input, bound[1] ? &policy_value : NULL, value);
    if (schema || (direct_array && !from_object))
        return source_json_decode_checked(ctx, node, target, input, bound[1] ? &policy_value : NULL,
            direct_array, false, value);

    /* Exact decoder targets have no schema fields for the policy to filter. */
    if (!from_object && target != XR_XIR_JSON_VALUE)
        return source_json_project_optional(ctx, input, arm, target, value);
    XrXirType optional;
    if (!source_nullable_type(ctx, target, &optional)) return false;
    if (from_object && target != input_type) {
        if (target != XR_XIR_JSON_VALUE)
            return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, value);
        XrXirTypedConversion conversion;
        SourceExpectedType json = {.present=true,.type=XR_XIR_JSON_VALUE};
        const char *reason = NULL;
        XrXirStatus status = source_conversion_check_bound(ctx, node, input.type, json, false, true, &conversion, &reason);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, reason);
        if (!source_conversion_emit(ctx, &conversion, &input)) return false;
    }
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=optional,.args={input.id}}, value);
}

static bool source_json_get_call(SourceContext *ctx, SourceNode *node,
    SourceExpectedType context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count > 1 || (call.type_arg_count && (!call.type_args || !call.type_args[0])))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.get expects one explicit type argument");

    XrXirType target;
    if (call.type_arg_count) {
        if (!source_type(ctx, call.type_args[0], &target)) return false;
    } else {
        if (!context.present || !xr_xir_type_is_nullable(&ctx->types, context.type))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.get requires a type argument or a nullable result context");
        target = xr_xir_nullable_element(&ctx->types, context.type);
    }
    XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, target);
    const bool direct_array = xir_json_direct_materialized_array(&ctx->types, target);
    const bool schema = direct_array || source_json_schema_decoding(&ctx->types, target, true);
    bool deferred;
    if (!source_json_deferred_decode(ctx, node, target,
            "JSON.get requires a JSON.Decodable type parameter", &deferred)) return false;
    if (!deferred && !schema && target != XR_XIR_JSON_VALUE && arm == XR_XIR_JSON_ARM_COUNT)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON path target has no admitted decoder");
    SourceName *reader = source_json_path_reader(ctx, call.callee, true);
    SourceValue found;
    if (!reader || !source_function_call(ctx, node, reader, reader, (SourceExpectedType){0}, &found)) return false;
    if (target == XR_XIR_JSON_VALUE) {
        *value = found;
        return true;
    }
    XrXirType optional;
    SourceValue exists, payload, matching, absent;
    if (!source_nullable_type(ctx, target, &optional) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={found.id}}, &exists)) return false;

    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, present = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,.args={exists.id}}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=XR_XIR_JSON_VALUE,
            .args={found.id}}, &payload)) return false;
    bool decoded = deferred ? source_json_deferred_projection(ctx, node, target, payload, NULL, &matching) :
        schema ? source_json_decode_checked(ctx, node, target, payload, NULL, direct_array, false, &matching) :
        source_json_project_optional(ctx, payload, arm, target, &matching);
    if (!decoded) return false;
    uint32_t match_block = body->current_block.identity, match_jump = body->count, missing = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, &absent)) return false;
    uint32_t missing_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0] = present;
    body->recipes[branch].instruction.targets[1] = missing;
    body->recipes[match_jump].instruction.targets[0] = join;
    body->recipes[missing_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=match_block}, matching,
        {.type=XR_XIR_UNIT,.id=missing}, absent};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=optional}, inputs, 4, value);
}

static bool source_json_require_call(SourceContext *ctx, SourceNode *node,
    SourceExpectedType context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count > 1 || (call.type_arg_count && (!call.type_args || !call.type_args[0])))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.require expects one explicit type argument");
    XrXirType target = context.type;
    if (call.type_arg_count) {
        if (!source_type(ctx, call.type_args[0], &target)) return false;
    } else if (!context.present) {
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.require needs a type argument or a result context");
    }

    static const char *const readers[XR_XIR_JSON_ARM_COUNT] = {
        [XR_XIR_JSON_BOOL_ARM] = "jsonRequirePathBool",
        [XR_XIR_JSON_I64_ARM] = "jsonRequirePathInt",
        [XR_XIR_JSON_F64_ARM] = "jsonRequirePathFloat",
        [XR_XIR_JSON_STRING_ARM] = "jsonRequirePathString",
        [XR_XIR_JSON_ARRAY_ARM] = "jsonRequirePathArray",
        [XR_XIR_JSON_OBJECT_ARM] = "jsonRequirePathObject",
    };
    XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, target);
    XrXirType array_element = xr_xir_array_element(&ctx->types, target);
    const char *array_reader = array_element == XR_XIR_BOOL ? "jsonRequirePathBoolArray" :
        array_element == XR_XIR_I64 ? "jsonRequirePathI64Array" :
        array_element == XR_XIR_F64 ? "jsonRequirePathF64Array" :
        array_element == XR_XIR_STRING ? "jsonRequirePathStringArray" : NULL;
    bool deferred;
    if (!source_json_deferred_decode(ctx, node, target,
            "JSON.require requires a JSON.Decodable type parameter", &deferred)) return false;
    const bool project = deferred || (!array_reader &&
        (source_json_schema_decoding(&ctx->types, target, true) ||
            xir_json_direct_materialized_array(&ctx->types, target)));
    const char *name = array_reader ? array_reader :
        (target == XR_XIR_JSON_VALUE || project) ? "jsonRequirePathValue" :
        arm < XR_XIR_JSON_ARM_COUNT ? readers[arm] : NULL;
    if (!name) return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON path target has no admitted decoder");
    SourceName *error = source_json_nominal(ctx, "JSON", "PathError");
    if (!error) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.require needs its PathError declaration");
    SourceName *reader = source_json_path_declaration(ctx, call.callee, ctx->json_require_module, name,
        project ? XR_XIR_JSON_VALUE : target, error->type);
    if (!reader) return false;
    if (!project) return source_function_call(ctx, node, reader, reader, (SourceExpectedType){0}, value);
    return source_json_require_checked(ctx, node, target, error->type, reader, deferred, value);
}

#include "xxir_source_json_edit.inc.c"
#include "xxir_source_json_merge.inc.c"
static bool source_call(SourceContext *ctx, SourceNode *node, SourceExpectedType result_context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count < 0 || call.arg_count > 65536 || call.type_arg_count < 0 ||
        call.type_arg_count > 65536 || call.default_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "call arity or type arguments are not admitted");
    if (node == ctx->json_parse_call) return source_json_parse_argument(ctx, node, value);
    if (ctx->json_parse_module == ctx->module + 1 && call.callee &&
        source_form(ctx, call.callee) == AST_VARIABLE && !ctx->active_expression->binding &&
        source_text_same(ctx, node, source_variable_form(ctx, call.callee).name, "__jsonStringMapFromArrays")) {
        SourceName *builder = find_name(ctx, ctx->names[ctx->module], "jsonStringMapFromIndex");
        if (builder && builder->kind == SOURCE_FUNCTION && builder->index == ctx->function &&
            source_declaration_exported(ctx, builder))
            return source_json_string_map_construct(ctx, node, builder, value);
    }
    SourceName *target = NULL, *binding = NULL;
    bool print = false;
    SourceNode *callee = call.callee;
    SourceValue receiver = {0}, indirect = {0};
    bool indirect_ready = false;
    SourceStaticMethod selected = {0};
    if (source_form(ctx, callee) == AST_VARIABLE) {
        const char *name = source_variable_form(ctx, callee).name;
        target = ctx->active_expression->binding;
        binding = target;
        if (!target) {
            const XrCoreIntrinsicDesc *intrinsic = NULL;
            size_t name_length = source_text_size(ctx, name);
            if (ctx->diagnostic.status != XR_XIR_OK) return false;
            intrinsic = xr_core_intrinsic_by_source_name(name, name_length);
            if (intrinsic && intrinsic->category == XR_CORE_INTRINSIC_CATEGORY_ASSERTION) {
                target = binding = source_core_assertion(ctx, node, intrinsic->id);
                if (!target) return false;
            }
            if (intrinsic && intrinsic->id == XR_CORE_BUILTIN_LEN)
                return source_length(ctx, node, intrinsic, value);
            if (source_text_same(ctx, NULL, name, "rune") || source_text_same(ctx, NULL, name, "i64"))
                return source_rune_call(ctx,node,source_text_same(ctx,NULL,name,"rune"),value);
            if (source_text_same(ctx, NULL, name, "string")) {
                SourceValue input;
                if (call.arg_count != 1 || call.type_arg_count || !call.arguments ||
                    (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string conversion takes one value");
                return source_plan_expression(ctx, call.arguments[0], (SourceExpectedType){false, XR_XIR_UNIT, false, false}, &input) &&
                    source_string_conversion(ctx,node,input,XR_XIR_TYPED_CAST_TEXT,value);
            }
            if (source_text_same(ctx, NULL, name, "typeName")) {
                SourceValue input;
                if (call.arg_count != 1 || call.type_arg_count || !call.arguments ||
                    (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "typeName takes one value");
                SourceNode *argument = call.arguments[0];
                while (argument && source_form(ctx, argument) == AST_GROUPING) argument = source_grouping_form(ctx, argument);
                if (argument && source_form(ctx, argument) == AST_LITERAL_NULL)
                    return source_string_literal(ctx, node, TYPE_NAME_NULL, strlen(TYPE_NAME_NULL), value);
                return source_plan_expression(ctx, call.arguments[0], (SourceExpectedType){false, XR_XIR_UNIT, false, false}, &input) &&
                    source_type_name(ctx, node, input, value);
            }
            if (ctx->prelude_module==ctx->module+1 && source_text_same(ctx,node,name,"__contextCapture")) {
                if(call.arg_count || call.type_arg_count)
                    return source_fail(ctx,node,XR_XIR_BAD_TYPE,"context capture takes no arguments");
                return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONTEXT_CAPTURE,.type=XR_XIR_I64},value);
            }
            if (ctx->prelude_module==ctx->module+1 && source_text_same(ctx,node,name,"__taskLocalCurrent")) {
                if(call.arg_count!=1 || call.type_arg_count || source_form(ctx, call.arguments[0])!=AST_THIS_EXPR)
                    return source_fail(ctx,node,XR_XIR_BAD_TYPE,"task-local lookup requires its canonical receiver");
                SourceValue key;
                if(!expression(ctx,call.arguments[0],&key)) return false;
                return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_TASK_LOCAL_LOOKUP,.type=key.type,
                    .args={key.id,0}},value);
            }
            if (source_text_same(ctx,NULL,name,"Channel"))
                return source_channel_inferred_construct(ctx,node,result_context,value);
            if (source_text_same(ctx,NULL,name,"produce"))
                return source_channel_produce(ctx,node,value);
            if (source_text_same(ctx,NULL,name,"merge"))
                return source_channel_merge(ctx,node,value);
            if (source_text_same(ctx,NULL,name,"Atomic"))
                return source_atomic_inferred_construct(ctx,node,result_context,value);
            if (source_text_same(ctx,NULL,name,"Set"))
                return source_set_construct(ctx,node,result_context,value);
            print = source_text_same(ctx, NULL, name, "print");
        }
        if (target && target->kind == SOURCE_IMPORT) target = imported_declaration(ctx, target, target->imported);
    } else if (source_form(ctx, callee) == AST_MEMBER_ACCESS) {
        SourceMemberAccessForm member = source_member_access_form(ctx, callee);
        SourceName *json = source_json_callable(ctx, callee);
        if (json) return source_function_call(ctx, node, json, json, result_context, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (source_json_member(ctx, callee, "value"))
            return source_json_value_call(ctx, node, value);
        if (source_json_member(ctx, callee, "get"))
            return source_json_get_call(ctx, node, result_context, value);
        if (source_json_member(ctx, callee, "require"))
            return source_json_require_call(ctx, node, result_context, value);
        if (source_json_member(ctx, callee, "set"))
            return source_json_edit_call(ctx, node, false, value);
        if (source_json_member(ctx, callee, "remove"))
            return source_json_edit_call(ctx, node, true, value);
        if (source_json_member(ctx, callee, "parseWithRest"))
            return source_json_parse_rest_call(ctx, node, result_context, value);
        if (source_json_member(ctx, callee, "merge"))
            return source_json_merge_call(ctx, node, value);
        if (source_json_member(ctx, callee, "decode"))
            return source_json_decode_call(ctx, node, result_context, false, value);
        if (source_json_member(ctx, callee, "decodeObject"))
            return source_json_decode_call(ctx, node, result_context, true, value);
        if (source_json_member(ctx, callee, "asArray"))
            return source_json_projection_call(ctx, node, XR_XIR_JSON_ARRAY_ARM, value);
        if (source_json_member(ctx, callee, "asObject"))
            return source_json_projection_call(ctx, node, XR_XIR_JSON_OBJECT_ARM, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (source_pointer_namespace(ctx,member.object)) return source_pointer_null_call(ctx,node,value);
        if (source_string_static_receiver(ctx,callee)) {
            const XrNativeMemberDeclaration *made = source_native_member(ctx,
                xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING), member.name);
            switch (made ? made->operation : XR_NATIVE_OPERATION_NONE) {
            case XR_NATIVE_OPERATION_STRING_FROM_UTF8: return source_from_utf8_call(ctx,node,value);
            case XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY: return source_from_utf8_lossy_call(ctx,node,value);
            case XR_NATIVE_OPERATION_STRING_FROM_RUNE: return source_string_from_rune_call(ctx,node,value);
            case XR_NATIVE_OPERATION_STRING_JOIN: return source_string_join_call(ctx,node,value);
            default: break;
            }
        }
        if (source_task_aggregate_receiver(ctx,callee))
            return source_task_aggregate_call(ctx,node,value);
        XrXirType decimal = source_decimal_static_receiver(ctx, &member);
        if (decimal != XR_XIR_UNIT)
            return source_decimal_static_call(ctx, node, decimal, value);
        if (source_array_static_receiver(ctx, member.object) ||
            source_array_contextual_receiver(ctx, member.object, result_context))
            return source_array_static_call(ctx, node, result_context.type, value);
        SourceName *base = source_form(ctx, member.object) == AST_VARIABLE ?
            visible_name(ctx, source_variable_form(ctx, member.object).name) : NULL;
        if (!base && source_form(ctx, member.object) == AST_VARIABLE && source_text_same(ctx, NULL, source_variable_form(ctx, member.object).name, "Coro") &&
            source_text_same(ctx, NULL, member.name, "yield")) {
            if (call.arg_count || call.type_arg_count)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Coro.yield accepts no value or type arguments");
            return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_SUSPEND, XR_XIR_UNIT, {0}, {0}, 0, {0}}, value);
        }
        if (source_thread_spawn_callee(ctx, callee)) return source_thread_spawn(ctx, node, result_context, value);
        SourceName *constructor_receiver;
        if (!source_static_select(ctx, callee, base, false, &selected)) return false;
        if (selected.method) {
            binding = target = selected.method;
        } else if (base && base->kind == SOURCE_MODULE) {
            if(!source_query_module_qualifier(ctx,callee,base))return false;
            if (source_mem_module(ctx,base->module) && source_text_same(ctx,node,member.name,"withSliceMut"))
                return source_buffer_scoped_call(ctx,node,base,value);
            binding = base; target = imported_declaration(ctx, base, member.name);
        }
        else if ((constructor_receiver = source_constructor_receiver(ctx, member.object)) &&
            !source_method_find(ctx, constructor_receiver->type, member.name)) {
            if (!expression(ctx, callee, &indirect)) return false;
            indirect_ready = true;
        } else {
            if (base && (xr_xir_type_is_map(&ctx->types, base->type) || xr_xir_type_is_set(&ctx->types, base->type)))
                return source_hash_call(ctx, node, NULL, base->type, value);
            if (base && xr_xir_type_is_array(&ctx->types, base->type))
                return source_array_call(ctx, node, NULL, value);
            XrXirType path_type;
            if (!source_path_type(ctx,member.object,&path_type)) return false;
            if (xr_xir_type_is_map(&ctx->types, path_type) || xr_xir_type_is_set(&ctx->types, path_type))
                return source_hash_call(ctx, node, NULL, path_type, value);
            const XrXirTypeNode *task_path=xr_xir_type_node(&ctx->types,path_type);
            if (task_path && task_path->kind==XR_XIR_TYPE_TASK && !xr_xir_type_is_thread(&ctx->types,path_type))
                return source_task_member_call(ctx,node,value);
            if (xr_xir_type_is_array(&ctx->types,path_type)) {
                const XrNativeMemberDeclaration *native_member = source_array_member(ctx, callee, member.name);
                if (!native_member) return false;
                /* A REF member binds the logical path without evaluating its selectors twice. */
                if (native_member->receiver == XR_NATIVE_RECEIVER_REF)
                    return source_array_call(ctx,node,NULL,value);
            }
            if (xr_xir_type_is_nominal(&ctx->types, path_type)) {
                SourceName *ref_method = source_method_find(ctx, path_type, member.name);
                if (ref_method) {
                    const XrXirFunctionIdentity *identity = source_method_identity(ctx,node,ref_method);
                    if (!identity) return false;
                    if (identity->method_kind == XR_XIR_READ_METHOD &&
                        xr_xir_type_is_cell(&ctx->types,ctx->functions[ref_method->index].parameters[0]))
                        return source_ref_method_call(ctx, node, member.object, ref_method, result_context, value);
                }
            }
            if (!expression(ctx, member.object, &receiver)) return false;
            const XrXirTypedInterfaceView *view=source_interface_value(ctx,receiver.type);
            if(view)return source_interface_call(ctx,node,receiver,view,value);
            const XrXirTypeNode *slot = xr_xir_type_node(&ctx->types, receiver.type);
            if (slot && slot->kind == XR_XIR_TYPE_NOMINAL &&
                ctx->nominals.declarations[slot->nominal.declaration].native.native_id ==
                    XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE) {
                SourceName *owner = ctx->nominal_sources[slot->nominal.declaration];
                if (owner && owner->module == ctx->module && source_text_same(ctx, node, member.name, "withWrite")) {
                    uint32_t declaration = owner->declaration;
                    return source_protected_slot_call(ctx, node, receiver, value) &&
                        source_query_target_token_reference(ctx, callee, declaration, XR_XIR_SOURCE_CALL);
                }
                if (!owner || owner->module != ctx->module || !source_text_same(ctx, node, member.name, "snapshot") ||
                    call.arg_count || call.type_arg_count != 1 || !call.type_args)
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "private slot snapshot requires its payload type");
                XrXirType payload;
                if (!source_type(ctx, call.type_args[0], &payload)) return false;
                return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PROTECTED_SLOT_READ,.type=payload,
                        .args={receiver.id,0}}, value) &&
                    source_query_target_token_reference(ctx, callee, owner->declaration, XR_XIR_SOURCE_CALL);
            }
            if (xr_xir_type_is_thread(&ctx->types,receiver.type))
                return source_thread_member(ctx,node,receiver,true,value);
            const XrXirTypeNode *iterator=xr_xir_type_node(&ctx->types,receiver.type);
            if (iterator && iterator->kind==XR_XIR_TYPE_ITERATOR)
                return source_iterator_call(ctx,node,receiver,value);
            if (xr_xir_type_is_array(&ctx->types, receiver.type))
                return source_array_call(ctx, node, &receiver, value);
            if (xr_xir_type_is_channel(&ctx->types,receiver.type))
                return source_channel_member(ctx,node,receiver,true,value);
            if (xr_xir_type_is_map(&ctx->types, receiver.type) || xr_xir_type_is_set(&ctx->types, receiver.type))
                return source_hash_call(ctx, node, &receiver, receiver.type, value);
            if (xr_xir_type_is_atomic(&ctx->types,receiver.type))
                return source_atomic_call(ctx,node,receiver,value);
            if (xr_xir_type_is_integer(receiver.type)) return source_integer_call(ctx,node,receiver,value);
            if (source_scalar_identity(receiver.type)) return source_scalar_call(ctx,node,receiver,value);
            if (receiver.type == XR_XIR_STRING) return source_string_call(ctx, node, receiver, value);
            if (xr_xir_type_is_pointer(&ctx->types,receiver.type)) return source_pointer_call(ctx,node,receiver,value);
            if (xr_xir_type_is_enum(&ctx->types, receiver.type) && source_text_same(ctx, NULL, member.name, "toString")) {
                if (call.arg_count || call.type_arg_count)
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "enum toString accepts no value or type arguments");
                return source_enum_text(ctx, callee, receiver, SOURCE_ENUM_TOSTRING, value);
            }
            if ((uint32_t)receiver.type >= XR_XIR_TYPE_PARAMETER_BASE &&
                (uint32_t)receiver.type < XR_XIR_TYPE_PARAMETER_LIMIT)
                return source_requirement_call(ctx,node,receiver,result_context,value);
            if (xr_xir_type_is_nominal(&ctx->types, receiver.type)) {
                SourceName *member_method = source_method_find(ctx, receiver.type, member.name);
                if (member_method) return source_method_call(ctx, node, receiver, NULL, member_method, result_context, value);
                if (!source_struct_get_value(ctx, callee, receiver, &indirect) ||
                    !source_query_expression(ctx, callee, indirect.type) ||
                    !source_root_query_record(ctx,indirect.id,ctx->query.expression_count - 1,true,false)) return false;
                indirect_ready = true;
            }
        }
    }
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (target && target->kind == SOURCE_NOMINAL) {
        if (call.type_arg_count < 0)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "invalid constructor type arguments");
        return source_constructor_call(ctx, node, result_context, binding, target, value);
    }
    if (target && target->kind == SOURCE_FUNCTION && !selected.method)
        return source_function_call(ctx,node,binding,target,result_context,value);
    if (target && target->kind == SOURCE_FUNCTION) {
        SourceDirectRequest direct = {.function=target->index,.expected_result=result_context,
            .prefix=selected.method ? selected.substitution : (SourceSubstitution){0}};
        SourceDirectArguments prepared = {0};
        if (!source_direct_arguments(ctx,node,&direct,&prepared)) return false;
        XrXirOp kind=(ctx->identities[target->index].promises & XR_XIR_FUNCTION_GENERATOR) ?
            XR_XIR_GENERATOR_NEW : XR_XIR_CALL;
        XrXirInstruction call_op = {kind,prepared.result,{0},{0},target->index,{0}};
        uint32_t reference_before=ctx->query.reference_count;
        return source_type_arguments(ctx,node,prepared.substitution.types,prepared.substitution.count,&call_op) &&
            source_query_reference(ctx,callee,binding,target,XR_XIR_SOURCE_CALL) &&
            source_direct_call_signature(ctx,node,target->index,&prepared,reference_before) &&
            source_hir_call_group(ctx,prepared.signature,call_op,prepared.values,value);
    }
    if (!print) {
        /* Task and Thread are started by their constructs, never constructed. */
        bool named = call.type_arg_count && source_form(ctx, callee) == AST_VARIABLE;
        if (named && source_text_same(ctx, callee, source_variable_form(ctx, callee).name, "Thread"))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Thread has no constructor; start one with sys.Thread.spawn");
        if (named && source_text_same(ctx, callee, source_variable_form(ctx, callee).name, "Task"))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Task has no constructor; start one with go");
        if (call.type_arg_count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "indirect call has no generic declaration parameters");
        if (!indirect_ready && !expression(ctx, callee, &indirect)) return false;
        return source_indirect_call(ctx,node,indirect,value);
    }
    if (call.type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "primitive does not admit explicit type arguments");
    const XrXirInstruction op = {.op=XR_XIR_PRINT, .type=XR_XIR_UNIT};
    if (!call.arg_count) {
        // PRINT needs at least one piece. Empty text leaves only the line terminator.
        SourceValue empty;
        return source_string_literal(ctx, node, "", 0, &empty) && source_recipe_group(ctx, op, &empty, 1, value);
    }
    uint32_t argument_count = (uint32_t)call.arg_count;
    SourceValue *args = source_alloc(ctx, argument_count, sizeof(*args));
    if (!args) return false;
    for (uint32_t i = 0; i < argument_count; ++i) {
        if (call.arg_accesses && call.arg_accesses[i] != XR_CALL_ARG_PLAIN)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "argument mode does not match the callable parameter");
        if (!source_plan_expression(ctx, call.arguments[i], (SourceExpectedType){false, XR_XIR_UNIT, false, false}, &args[i])) return false;
    }
    for (uint32_t i = 0; i < argument_count; ++i) {
        if (args[i].type == XR_XIR_UNIT) {
            if (!source_unit_text(ctx, call.arguments[i], &args[i])) return false;
            continue;
        }
        if (args[i].type != XR_XIR_BOOL && args[i].type != XR_XIR_RUNE && !xr_xir_type_is_number(args[i].type) && args[i].type != XR_XIR_STRING)
            if (!source_scalar_text(ctx,node,args[i],XR_XIR_TYPED_CAST_TEXT,&args[i])) return false;
    }
    return source_recipe_group(ctx, op, args, argument_count, value);
}
static bool source_literal(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    if (source_form(ctx, node) == AST_LITERAL_RUNE)
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_RUNE,XR_XIR_RUNE,{0},{0},
            source_literal_form(ctx, node).raw_value.rune_val,{0}},value);
    if (source_form(ctx, node) == AST_LITERAL_STRING)
        return source_string_literal(ctx, node, source_literal_form(ctx, node).raw_value.string_val,
            source_literal_form(ctx, node).string_length, value);
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0, 0}, {0, 0},
        source_literal_form(ctx, node).raw_value.bool_val, {0}}, value);
}
#include "xxir_source_const_initializer.inc.c"
#include "xxir_source_template_constant.inc.c"
/* An interpolated template is the left-to-right concatenation of its parts; a bool or
 * number part is spelled exactly as `print` writes it. */
static bool source_template(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceTemplateStringForm template = source_template_str_form(ctx, node);
    if (template.part_count < 0 || (template.part_count && !template.parts))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "template string parts are malformed");
    SourceTemplatePart *parts = NULL;
    if (source_constant_context(ctx) && template.part_count) {
        parts = source_alloc(ctx, (size_t)template.part_count, sizeof(*parts));
        if (!parts) return false;
    }
    SourceValue result = {0};
    bool started = false;
    for (int i = 0; i < template.part_count; ++i) {
        SourceNode *part = template.parts[i];
        SourceValue piece;
        if (!part || !source_request_poll(ctx, part)) return false;
        if (source_form(ctx, part) == AST_LITERAL_STRING) {
            if (parts) {
                size_t length = source_literal_form(ctx, part).string_length;
                if (length > UINT32_MAX)
                    return source_fail(ctx, part, XR_XIR_BUDGET, "constant string exceeds the literal length limit");
                parts[i].text = (XrXirLiteral){source_literal_form(ctx, part).raw_value.string_val,(uint32_t)length};
                continue;
            }
            if (!source_literal(ctx, part, &piece)) return false;
        } else {
            if (!expression(ctx, part, &piece)) return false;
            if (parts) {
                if (piece.type == XR_XIR_UNIT) { parts[i].text = source_unit_display; continue; }
                bool known;
                if (!source_template_part(ctx, part, piece, &parts[i], &known)) return false;
                if (known) continue;
                /* A pending comptime result still needs an ordinary typed
                 * conversion in the provisional body. */
                if (i && !source_template_literal(ctx, node, parts, i, &result)) return false;
                started = i != 0;
                parts = NULL;
            }
            if (piece.type == XR_XIR_UNIT) {
                if (!source_unit_text(ctx, part, &piece)) return false;
            } else if (!source_string_conversion(ctx, part, piece, XR_XIR_TYPED_CAST_INTERPOLATION, &piece)) return false;
        }
        if (!started) { result = piece; started = true; continue; }
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONCAT_STRING, XR_XIR_STRING, {result.id, piece.id}, {0}, 0, {0}}, &result))
            return false;
    }
    if (parts) return source_template_literal(ctx, node, parts, template.part_count, value);
    if (!started) return source_string_literal(ctx, node, "", 0, value);
    *value = result;
    return true;
}
static XrXirTypedBooleanOperation source_boolean_operation(AstNodeType syntax) {
    return syntax==AST_UNARY_NOT?XR_XIR_TYPED_BOOLEAN_NOT:syntax==AST_BINARY_AND?XR_XIR_TYPED_BOOLEAN_AND:
        syntax==AST_BINARY_OR?XR_XIR_TYPED_BOOLEAN_OR:XR_XIR_TYPED_BOOLEAN_INVALID;
}
static bool source_boolean_check(SourceContext *ctx,SourceNode *node,XrXirTypedBooleanOperation operation,
    SourceValue *operand,XrXirTypedBoolean *typed) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    XrXirTypedBooleanInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
        .operation=operation,.operand=operand->type};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_boolean_check(&ctx->types,&input,ctx->request,typed,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason);
    operand->type=typed->type;return true;
}
static bool source_logic_finish_flow(SourceContext *ctx,SourceExpressionPlan *plan,SourceConditionFlow *right) {
    SourceConditionFlow *flow=NULL;
    if (!source_condition_combine(ctx,plan->syntax,plan->left->condition_flow,right,&flow)) return false;
    plan->condition_flow=flow;
    SourceFact *continuation=NULL;
    if (!source_facts_join(ctx,flow->facts[0],flow->epochs[0],flow->facts[1],flow->epochs[1],&continuation)) return false;
    ctx->facts=continuation;
    return true;
}

static bool source_logic(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceValue left, place, right;
    SourceExpressionPlan *plan=ctx->active_expression;
    if (!plan->left || !source_plan_complete(ctx,plan->left,&left)) return false;
    XrXirTypedBoolean typed;
    if (!source_boolean_check(ctx,node,source_boolean_operation(source_form(ctx, node)),&left,&typed)) return false;
    if (!plan->left->condition_flow) return false;
    if (typed.operation==XR_XIR_TYPED_BOOLEAN_NOT) {
        SourceValue zero;
        /* Negation has no conditional evaluation. Keep the same directional
         * facts and construct the result directly from the evaluated value. */
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,typed.type,{0},{0},0,{0}},&zero) &&
            source_condition_enter(ctx,plan->left,false) && source_logic_finish_flow(ctx,plan,NULL) &&
            source_recipe_record(ctx,(XrXirInstruction){XR_XIR_EQUAL,typed.type,{left.id,zero.id},{0},0,{0}},value);
    }
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LOCAL_NEW, typed.type, {left.id, 0}, {0}, 0, {0}}, &place)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, rhs = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {left.id, 0}, {0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    if (!source_condition_enter(ctx,plan->left,source_form(ctx, node)==AST_BINARY_AND) ||
        !plan->right || !source_plan_complete(ctx,plan->right,&right) ||
        !source_logic_finish_flow(ctx,plan,plan->right->condition_flow)) return false;
    if (!source_boolean_check(ctx,node,typed.operation,&right,&typed)) return false;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LOCAL_WRITE, XR_XIR_UNIT, {place.id, right.id}, {0}, 0, {0}}, NULL)) return false;
    uint32_t join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {join, 0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    bool conjunction = source_form(ctx, node) == AST_BINARY_AND;
    body->recipes[branch].instruction.targets[0] = conjunction ? rhs : join;
    body->recipes[branch].instruction.targets[1] = conjunction ? join : rhs;
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LOCAL_READ, typed.type, {place.id, 0}, {0}, 0, {0}}, value);
}
#include "xxir_source_nullable.inc.c"
#include "xxir_source_optional_chain.inc.c"
#include "xxir_source_try_optional.inc.c"
static bool source_cast_target(SourceContext *ctx,SourceNode *node,XrXirTypedCastTargetInput input,XrXirTypedCastTarget *target) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    input.origin=(XrXirTypedCastOrigin){source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column};
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_cast_target_check(&ctx->types,&input,ctx->request,target,&reason);
    return status==XR_XIR_OK || source_fail(ctx,node,status,reason);
}
static bool source_json_number_check(SourceContext *, SourceValue, XrXirType, XrXirType, SourceValue *);
static bool source_cast_emit(SourceContext *ctx,SourceNode *node,const XrXirTypedCastTarget *target,SourceValue input,SourceValue *value) {
    XrXirTypedCast typed;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_cast_check(&ctx->types,target,input.type,ctx->request,&typed,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason);
    if(typed.kind==XR_XIR_TYPED_CAST_IDENTITY){*value=input;return true;}
    if (typed.kind==XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION) {
        XrXirType member=xr_xir_nullable_element(&ctx->types,typed.target);
        XrXirJsonArm arm=xr_xir_json_inject_arm(&ctx->types,member);
        if (arm!=XR_XIR_JSON_ARM_COUNT) return source_json_project_optional(ctx,input,arm,member,value);
        return source_json_number_check(ctx,input,member,typed.target,value);
    }
    return source_recipe_record(ctx,xr_xir_typed_cast_instruction(&typed,input.id),value);
}
/* A type alone does not establish evaluation. Require the current body's
 * actual parameter or recorded producer before rendering a function. */
static bool source_evaluated_function(const SourceContext *ctx,SourceValue input) {
    if (!ctx->functions || !ctx->bodies || ctx->function>=ctx->function_count || input.id==UINT32_MAX) return false;
    const XrXirFunction *function=&ctx->functions[ctx->function];
    const SourceFunction *body=&ctx->bodies[ctx->function];
    if (body->region_sealed) return false;
    if (input.id<function->parameter_count)
        return function->parameters && function->parameters[input.id]==input.type;
    uint32_t index=input.id-function->parameter_count;
    if (!body->recipes || index>=body->count) return false;
    const SourceInstructionRecipe *producer=&body->recipes[index];
    return producer->owner==ctx->function && producer->value==input.id &&
        producer->instruction.type==input.type && producer->instruction.op>XR_XIR_INVALID &&
        producer->instruction.op<XR_XIR_OP_COUNT;
}
static bool source_scalar_text(SourceContext *ctx,SourceNode *node,SourceValue input,XrXirTypedCastRole role,SourceValue *value) {
    if (xr_xir_type_is_class(&ctx->types,input.type) && source_range_is(ctx,input.type))
        return source_range_query(ctx,node,input,"toString",NULL,XR_XIR_STRING,value);
    if (xr_xir_type_is_enum(&ctx->types, input.type))
        return source_enum_text(ctx, node, input, SOURCE_ENUM_DISPLAY, value);
    if ((role==XR_XIR_TYPED_CAST_TEXT || role==XR_XIR_TYPED_CAST_INTERPOLATION) &&
        xr_xir_type_is_callable(&ctx->types,input.type) && !xr_xir_type_is_c_callable(&ctx->types,input.type)) {
        if (!source_evaluated_function(ctx,input))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"function display requires an evaluated function value");
        XrXirLiteral text=xr_xir_function_display();
        return source_string_literal(ctx,node,text.bytes,text.length,value);
    }
    if (input.type!=XR_XIR_UNIT && input.type!=XR_XIR_STRING && input.type!=XR_XIR_BOOL && input.type!=XR_XIR_RUNE &&
        !xr_xir_type_is_number(input.type)) {
        /* Display reads an evaluated shared view. Only the owned snapshot
         * reaches the formatter. Its loan still ends at the original last use. */
        XrXirType owned;
        if (!source_copy_result_type(ctx,input.type,&owned)) return false;
        if (owned!=input.type &&
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_VIEW_COPY,owned,{input.id},{0},0,{0}},&input))
            return false;
        XrXirStatus status=xir_display_type(&ctx->compile,&ctx->types,input.type,ctx->request);
        if (status!=XR_XIR_OK) {
            /* A context key is an identity, not its value; name the read the author meant. */
            if (status==XR_XIR_BAD_TYPE && source_context_key_type(ctx,input.type))
                return source_fail(ctx,node,status,"ContextKey has no display; read its value with .get()");
            return source_fail(ctx,node,status,"value has no admitted builtin display");
        }
        XrXirType element = xr_xir_nullable_element(&ctx->types, input.type);
        if (element == XR_XIR_STRING || xr_xir_array_element(&ctx->types, element) == XR_XIR_U8)
            return source_nullable_text(ctx, node, input, element, value);
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TO_STRING,XR_XIR_STRING,{input.id,0},{0},0,{0}},value);
    }
    XrXirTypedCastTarget target;
    return source_cast_target(ctx,node,(XrXirTypedCastTargetInput){.role=role,.target=XR_XIR_STRING},&target) &&
        source_cast_emit(ctx,node,&target,input,value);
}
/* Concrete user conversions consume the canonical prelude requirement. The
 * chosen method's ordinary call still owns any class override dispatch. */
static bool source_string_conversion(SourceContext *ctx, SourceNode *node, SourceValue input,
    XrXirTypedCastRole role, SourceValue *value) {
    if (!ctx->prelude_module || (!xr_xir_type_is_class(&ctx->types, input.type) &&
        !xr_xir_type_is_struct(&ctx->types, input.type)))
        return source_scalar_text(ctx, node, input, role, value);
    const SourceName *interface = find_name(ctx, ctx->names[ctx->prelude_module-1], "Stringable");
    if (!interface || interface->kind != SOURCE_INTERFACE)
        return source_scalar_text(ctx, node, input, role, value);

    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    XrXirWitnessRequest request = {&module, input.type, {interface->index, NULL, 0}, 0};
    XirStringableRead read = xir_stringable_read(ctx->request);
    if (!xir_stringable_schema(&ctx->types, &declarations, request.application, NULL, &read))
        return source_fail(ctx, node, read.status == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : read.status,
            "canonical Stringable requirement is unavailable");
    XrXirWitness witness;
    XrXirStatus status = xir_compile_witness_resolve_controlled(&ctx->compile, &proof, &request, &witness, ctx->request);
    if (status == XR_XIR_BAD_TYPE) return source_scalar_text(ctx, node, input, role, value);
    if (status != XR_XIR_OK) return source_fail(ctx, node, status, "Stringable witness selection failed");
    const XrXirTypeNode *receiver = xr_xir_type_node(&ctx->types, input.type);
    SourceName *method = ctx->nominal_methods[receiver->nominal.declaration];
    while (method && method->index != witness.function) {
        if (!source_request_poll(ctx, node)) return false;
        method = method->next;
    }
    if (!method) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "Stringable witness lost its declaration");

    /* A zero-argument call keeps the source span but borrows the already
     * evaluated receiver. No synthetic expression is evaluated. */
    const SourceNode *token = role == XR_XIR_TYPED_CAST_TEXT ? source_call_expr_form(ctx, node).callee : node;
    SourceNode *call = source_make_call(ctx, source_span(ctx, node), source_span(ctx, token), NULL, "toString");
    if (!call) return false;
    return source_method_call(ctx, call, input, NULL, method, (SourceExpectedType){0}, value);
}

static bool source_explicit_cast(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceAsExprForm cast = source_as_expr_form(ctx, node);
    XrXirType type=XR_XIR_UNIT;SourceValue input;XrXirTypedCastTarget target;
    /* A safe scalar target needs a known dynamic source. Keep target
     * qualification ahead of evaluating its operand or reporting a read. */
    SourceExpressionPlan *operand = NULL;
    if (cast.is_safe) {
        if (!source_request_poll(ctx,cast.expr)) return false;
        operand=source_plan_collect(ctx,cast.expr,(SourceExpectedType){0});
        if (!operand) return false;
        if (operand->type_ready && operand->ground_type==XR_XIR_JSON_VALUE &&
            !source_type(ctx,cast.type,&type)) return false;
    } else if (!source_type(ctx,cast.type,&type)) return false;
    if(!source_cast_target(ctx,node,(XrXirTypedCastTargetInput){.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=type,.safe=cast.is_safe},&target))return false;
    SourceExpectedType context={0};
    if(target.kind==XR_XIR_TYPED_CAST_NUMBER) {
        SourceInteger literal;
        if(!source_direct_integer(ctx,cast.expr,&literal))return false;
        XrXirTypedCastLiteralContext hint=xr_xir_typed_cast_literal_context(&target,literal.present,literal.negative,literal.magnitude);
        context=(SourceExpectedType){hint.present,hint.type,false,false};
    }
    return (operand ? source_plan_complete(ctx,operand,&input) : source_plan_expression(ctx,cast.expr,context,&input)) &&
        source_cast_emit(ctx,node,&target,input,value);
}
#include "xxir_source_binary_plan.inc.c"
#include "xxir_source_literal_operand.inc.c"
static bool source_arithmetic(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    SourceValue left, right;
    if ((source_form(ctx, node) == AST_BINARY_EQ || source_form(ctx, node) == AST_BINARY_NE) && source_null_comparison(ctx,ctx->active_expression))
        return source_null_test(ctx, node, value);
    if (source_form(ctx, node) == AST_UNARY_NEG || source_form(ctx, node) == AST_UNARY_BNOT) {
        SourceExpressionPlan *operand=ctx->active_expression->left;
        if (operand) {
            if (!source_plan_binary_prepare(ctx,ctx->active_expression,expected,true)) return false;
            if (!source_plan_complete(ctx,operand,&right)) return false;
        } else if (!source_plan_expression(ctx,source_unary_form(ctx, node).operand,(SourceExpectedType){0},&right)) {
            return false;
        }
        XrXirSourceRange range=source_query_range(ctx,node,NULL);
        XrXirTypedUnaryInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
            .operation=source_form(ctx, node)==AST_UNARY_NEG?XR_XIR_TYPED_UNARY_NEGATE:XR_XIR_TYPED_UNARY_COMPLEMENT,.operand=right.type};
        XrXirTypedUnary typed;const char *reason=NULL;
        XrXirStatus status=xr_xir_typed_unary_check(&ctx->types,&input,ctx->request,&typed,&reason);
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason);
        if (source_constant_context(ctx) && xr_xir_type_is_number(right.type)) {
            XrXirConstantKey key;
            if (!source_collection_key(ctx, source_unary_form(ctx, node).operand, right, &key)) return false;
            if (key.kind == XR_XIR_KEY_SCALAR && xr_xir_float_bits(right.type)) {
                int64_t result;
                if (xr_xir_float_negative(right.type, xr_integer_signed_from_bits(key.bits), &result) != XR_XIR_RUN_OK)
                    return source_fail(ctx, node, XR_XIR_BAD_VALUE, "invalid constant floating-point negation");
                return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_FLOAT,.type=right.type,.immediate=result}, value);
            }
            XrXirInstruction written = {.op=XR_XIR_SUB_INT, .type=right.type, .immediate=XR_XIR_WRITTEN_NEGATION};
            if (key.kind == XR_XIR_KEY_SCALAR && source_form(ctx, node) == AST_UNARY_NEG &&
                source_constant_overflows(&written, right.type, right.type, 0, key.bits)) {
                SourceValue zero, unused;
                if (!source_recipe_record(ctx,xr_xir_typed_unary_seed_instruction(&typed),&zero) ||
                    !source_recipe_record(ctx,xr_xir_typed_unary_instruction(&typed,right.id,zero.id),&unused) ||
                    !source_constant_evaluated(ctx)) return false;
            }
            if (key.kind == XR_XIR_KEY_SCALAR)
                return source_constant_int(ctx, right.type, source_form(ctx, node) == AST_UNARY_NEG ?
                    UINT64_C(0) - key.bits : ~key.bits, value);
        }
        left=(SourceValue){0};
        if(typed.has_seed && !source_recipe_record(ctx,xr_xir_typed_unary_seed_instruction(&typed),&left))return false;
        return source_recipe_record(ctx,xr_xir_typed_unary_instruction(&typed,right.id,left.id),value);
    } else {
        SourceExpressionPlan *plan=ctx->active_expression;
        if (!plan->left || !plan->right)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"binary expression has no collected operands");
        if (!source_plan_binary_prepare(ctx,plan,expected,true)) return false;
        SourceExpressionPlan *first=plan->left,*second=plan->right;
        bool shift=source_form(ctx, node)==AST_BINARY_LSHIFT || source_form(ctx, node)==AST_BINARY_RSHIFT;
        bool first_literal=first->integer.present || first->decimal.node || source_form(ctx, first->syntax)==AST_LITERAL_NULL;
        bool second_literal=second->integer.present || second->decimal.node || source_form(ctx, second->syntax)==AST_LITERAL_NULL;
        if (!shift && first_literal && !second_literal && !first->numeric.kind) {
            if (!source_plan_complete(ctx,second,&right)) return false;
            first->expected=(SourceExpectedType){true,right.type, false, false};
            if (!source_plan_complete(ctx,first,&left)) return false;
        } else if (!shift && !first->type_ready && source_literal_operand(ctx, first->syntax,0) && source_plan_awaits_check(ctx, second)) {
            if (!source_literal_operand_first(ctx,first,second,&left,&right)) return false;
        } else {
            if (!source_plan_complete(ctx,first,&left)) return false;
            if (!shift && (second_literal ? !second->numeric.kind : !second->type_ready &&
                source_literal_operand(ctx, second->syntax,0) && xr_xir_type_is_number(left.type)))
                second->expected=(SourceExpectedType){true,left.type, false, false};
            if (!source_plan_complete(ctx,second,&right)) return false;
        }
        XrXirTypedBinary checked;
        const XrXirTypedBinary *binary = plan->binary;
        if (!binary) {
            if (!source_binary_check(ctx, node, source_form(ctx, node), left.type, right.type, &checked)) return false;
            binary = &checked;
        }
        bool folded = false;
        if (source_constant_context(ctx) &&
            !source_constant_binary(ctx, node, binary, left, right, value, &folded)) return false;
        return folded || source_binary_emit(ctx, binary, left, right, value);
    }
}
#include "xxir_source_update.inc.c"
static bool source_conditional_check(SourceContext *ctx,SourceNode *node,XrXirType yes,XrXirType no,
    SourceExpectedType hint,XrXirTypedConditional *output) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    XrXirTypedConditionalInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
        .yes=yes,.no=no,.expected=hint.type,.has_expected=hint.present,.inferred=hint.inferred,
        .argument_bound=ctx->effect_argument && ctx->effect_argument->owner==ctx->function && ctx->effect_argument->syntax==node,
        .interface_view=ctx->interface_values && hint.present && (yes!=hint.type || no!=hint.type)?
            source_interface_value(ctx,hint.type):NULL};
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirTypedConversionContext context={&ctx->compile,&ctx->types,&proof,ctx->request,ctx,source_conversion_intern};
    const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_conditional_check(&context,&input,output,&reason);
    return status==XR_XIR_OK || source_fail(ctx,node,status,reason);
}
/* A bare null has no type. A known value in the other arm supplies its
 * Nullable context without running or rewriting either arm. */
static bool source_conditional_nullable_hint(SourceContext *ctx, SourceExpressionPlan *plan,
    SourceExpectedType *expected) {
    if (expected->present) return true;
    bool yes_null = source_null_literal(ctx, plan->left);
    bool no_null = source_null_literal(ctx, plan->right);
    if (yes_null == no_null) return ctx->diagnostic.status == XR_XIR_OK;
    const SourceExpressionPlan *present = yes_null ? plan->right : plan->left;
    if (!present->type_ready) return true;
    XrXirTypedNullableContext context={&ctx->types,ctx->request,ctx,source_conversion_intern};
    XrXirType type;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_nullable_null_hint(&context,present->ground_type,&type,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,reason);
    *expected = (SourceExpectedType){.present=true,.type=type,.inferred=true};
    return true;
}
static bool source_conditional(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    SourceValue condition, yes, no;
    SourceExpressionPlan *plan=ctx->active_expression;
    if (!plan->condition || !plan->left || !plan->right)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"conditional has no collected operands");
    if (!source_plan_binary_prepare(ctx,plan,expected,true)) return false;
    if (!plan->conditional) {
        if (!source_conditional_nullable_hint(ctx, plan, &expected)) return false;
        if (!plan->left->type_ready) plan->left->expected=expected;
        if (!plan->right->type_ready) plan->right->expected=expected;
    }
    if (!source_plan_complete(ctx,plan->condition,&condition)) return false;
    XrXirTypedBoolean typed;
    if (!source_boolean_check(ctx,node,XR_XIR_TYPED_BOOLEAN_CONDITIONAL,&condition,&typed)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t branch = body->count, yes_block = body->block_count;
    SourceFact *entry_facts = ctx->facts;SourceEpoch *entry_epochs=ctx->epochs;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id}, {0}, 0, {0}}, NULL) ||
        !begin_block(ctx) || !source_condition_enter(ctx,plan->condition,true) || !source_plan_complete(ctx,plan->left,&yes)) return false;
    SourceFact *yes_facts=ctx->facts;SourceEpoch *yes_epochs=ctx->epochs;
    ctx->facts = entry_facts;ctx->epochs=entry_epochs;
    uint32_t yes_end = body->current_block.identity, yes_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    uint32_t no_block = body->block_count;
    if (!begin_block(ctx) || !source_condition_enter(ctx,plan->condition,false) || !source_plan_complete(ctx,plan->right,&no)) return false;
    SourceFact *no_facts=ctx->facts;SourceEpoch *no_epochs=ctx->epochs;
    SourceFact *joined=NULL;
    if (!source_facts_join(ctx,yes_facts,yes_epochs,no_facts,no_epochs,&joined)) return false;
    ctx->facts=joined;
    XrXirTypedConditional local;
    const XrXirTypedConditional *recipe=plan->conditional;
    if (!recipe) {
        if (!source_conditional_check(ctx,node,yes.type,no.type,expected,&local)) return false;
        recipe=&local;
    }
    if (!source_conversion_emit(ctx,&recipe->no,&no)) return false;
    uint32_t no_end = body->current_block.identity, no_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    if (recipe->yes.kind!=XR_XIR_TYPED_CONVERSION_IDENTITY) {
        body->recipes[yes_jump].instruction.targets[0] = body->block_count;
        if (!begin_block(ctx) || !source_conversion_emit(ctx,&recipe->yes,&yes)) return false;
        yes_end = body->current_block.identity; yes_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0] = yes_block; body->recipes[branch].instruction.targets[1] = no_block;
    body->recipes[yes_jump].instruction.targets[0] = join; body->recipes[no_jump].instruction.targets[0] = join;
    if (yes.type == XR_XIR_UNIT) { *value = (SourceValue) {.id=0, .type=XR_XIR_UNIT,.place={0}}; return true; }
    SourceValue inputs[] = {{.id=yes_end, .type=XR_XIR_UNIT,.place={0}}, yes, {.id=no_end, .type=XR_XIR_UNIT,.place={0}}, no};
    if (yes_end > no_end) {
        inputs[0].id = no_end; inputs[1] = no; inputs[2].id = yes_end; inputs[3] = yes;
    }
    return source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_PHI, yes.type, {0}, {0}, 0, {0}}, inputs, 4, value);
}
#include "xxir_source_match.inc.c"
#include "xxir_source_interface_value.inc.c"
static bool source_function_value(SourceContext *ctx, SourceNode *node, SourceName *binding, SourceName *symbol, SourceExpectedType expected, SourceValue *value) {
    if (symbol && symbol->kind == SOURCE_IMPORT) symbol = imported_declaration(ctx, symbol, symbol->imported);
    if (!symbol || symbol->kind != SOURCE_FUNCTION)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "function value requires a declared function");
    if (ctx->identities[symbol->index].promises & XR_XIR_FUNCTION_PACKAGE_C)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires a direct call");
    if (!source_unsafe_value(ctx, node, symbol->index)) return false;
    const XrNativeEntry *native = xr_native_entry(ctx->identities[symbol->index].native_callable);
    if (native && !xr_native_entry_external(native))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this native operation requires a direct call");
    if (!source_query_reference(ctx, node, binding, symbol, XR_XIR_SOURCE_FUNCTION_VALUE)) return false;
    if (!source_initialization_require(ctx,symbol->index)) return false;
    const XrXirFunction *function = &ctx->functions[symbol->index];
    for (uint32_t p = 0; p < function->parameter_count; ++p)
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    SourceTypeArguments arguments = {0};
    if (source_form(ctx, node) == AST_FUNCTION_REF) {
        arguments.refs = source_function_ref_form(ctx, node).type_args;
        arguments.count = (uint32_t) source_function_ref_form(ctx, node).type_arg_count;
    }
    XrXirInstruction op = {XR_XIR_FUNCTION_REF,XR_XIR_UNIT,{0},{0},symbol->index, {0}};
    if (!source_instantiation(ctx,node,(XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,symbol->index,0},&arguments)) return false;
    uint32_t count = function->parameter_count;
    XrXirCallableParameter *parameters = count ? source_alloc(ctx,count,sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!source_substitute(ctx,&arguments.substitution,function->parameters[p],0,&parameters[p].type)) return false;
        parameters[p].mode=xr_xir_declared_parameter_mode(&ctx->types,function->parameters[p],
            function->consume_parameters,function->consume_parameter_count,p);
        parameters[p].escaping=xr_xir_function_parameter_escaping(function,p) ||
            (!xr_xir_callable_signature(&ctx->types,function->parameters[p]) &&
             xr_xir_callable_signature(&ctx->types,parameters[p].type) &&
             !xr_xir_type_is_c_callable(&ctx->types,parameters[p].type));
    }
    XrXirType result, error_type;
    if (!source_substitute(ctx,&arguments.substitution,function->result,0,&result) ||
        !source_substitute(ctx,&arguments.substitution,function->error_type,0,&error_type) ||
        !source_signature(ctx,parameters,count,result,error_type,&op.type)) return false;
    if ((ctx->identities[symbol->index].promises & XR_XIR_FUNCTION_REST) &&
        !source_signature_rest(ctx,&op.type)) return false;
    if (!source_reference_promise(ctx, node, symbol->index, expected, &op.type)) return false;
    return source_type_arguments(ctx, node, arguments.substitution.types, arguments.count, &op) && source_recipe_record(ctx,op,value);
}
static bool source_explicit_reference(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    SourceNode *callee = source_function_ref_form(ctx, node).callee;
    SourceName *symbol = NULL, *binding = NULL;
    if (callee && source_form(ctx, callee) == AST_VARIABLE) {
        binding = symbol = visible_name(ctx,source_variable_form(ctx, callee).name);
        if (!symbol) binding = symbol = source_builtin_value(ctx, node, source_variable_form(ctx, callee).name);
    }
    else if (callee && source_form(ctx, callee) == AST_MEMBER_ACCESS) {
        SourceName *json = source_json_callable(ctx, callee);
        if (json) return source_function_value(ctx, node, json, json, expected, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        SourceMemberAccessForm member = source_member_access_form(ctx, callee);
        SourceName *base = source_form(ctx, member.object) == AST_VARIABLE ? visible_name(ctx,source_variable_form(ctx, member.object).name) : NULL;
        if (base && base->kind == SOURCE_MODULE) {
            if(!source_query_module_qualifier(ctx,callee,base))return false;
            binding = base; symbol = imported_declaration(ctx,base,member.name);
        }
        else {
            SourceTypeArguments arguments = {source_function_ref_form(ctx, node).type_args, (uint32_t)source_function_ref_form(ctx, node).type_arg_count, {0}};
            return source_member_value(ctx, callee, base, &arguments, expected, value);
        }
    }
    return source_function_value(ctx,node,binding,symbol,expected,value);
}
static bool source_comptime_expression(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,SourceValue *value);
static bool source_closure(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value);
static bool source_defer(SourceContext *ctx, SourceNode *node);
static bool source_provide_cleanup(SourceContext *,SourceNode *);
static bool source_task_scope(SourceContext *ctx,SourceNode *node);
static bool source_task_scope_transfer(SourceContext *ctx,SourceNode *node,uint32_t frontier);
static bool source_select(SourceContext *ctx,SourceNode *node);
static bool source_block_functions(SourceContext *ctx,SourceNode *block);
#include "xxir_source_view.inc.c"
#include "xxir_source_copy.inc.c"
#include "xxir_source_unsafe.inc.c"
/* A JSON number retains its family but not its width. Only read the active
 * payload, then check exactness with a same-family round trip. A negative
 * i64 would also round-trip through u64 modulo 2^64, so test its sign. */
static bool source_json_number_check(SourceContext *ctx, SourceValue input, XrXirType target,
    XrXirType optional, SourceValue *value) {
    XrXirType family = target == XR_XIR_F32 ? XR_XIR_F64 : XR_XIR_I64;
    XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, family);
    SourceGuard guard;
    SourceValue matches, payload, exact, narrowed = {0};
    if (!source_json_test_arm(ctx, input, arm, &matches)) return false;
    SourceValue absent = matches;
    if (optional && !source_recipe_record(ctx,
        (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, &absent)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t other = body->current_block.identity;
    if (!source_guard_open(ctx, matches, false, &guard) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=family,
            .args={input.id},.immediate=arm}, &payload)) return false;
    if (target == XR_XIR_U64) {
        SourceValue zero;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_GE_INT,.type=XR_XIR_BOOL,
                .args={payload.id,zero.id}}, &exact)) return false;
    } else {
        SourceValue restored;
        XrXirOp equal = family == XR_XIR_F64 ? XR_XIR_EQ_FLOAT : XR_XIR_EQ_INT;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONVERT_NUMBER,.type=target,
                .args={payload.id}}, &narrowed) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONVERT_NUMBER,.type=family,
                .args={narrowed.id}}, &restored) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=equal,.type=XR_XIR_BOOL,
                .args={payload.id,restored.id}}, &exact)) return false;
    }
    uint32_t found = body->current_block.identity;
    if (!optional)
        return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, other, matches, found, exact, value);

    /* Both mismatches use the same None. Reuse the round trip's candidate
     * for Some, and only convert i64 to u64 after checking the sign. */
    SourceGuard fits;
    SourceValue present;
    if (!source_guard_open(ctx, exact, false, &fits)) return false;
    if (target == XR_XIR_U64 && !source_recipe_record(ctx, (XrXirInstruction){
            .op=XR_XIR_CONVERT_NUMBER,.type=target,.args={payload.id}}, &narrowed)) return false;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=optional,
            .args={narrowed.id}}, &present)) return false;
    uint32_t success = body->current_block.identity;
    if (!source_guard_close(ctx, &fits)) return false;
    body->recipes[guard.branch].instruction.targets[1] = body->current_block.identity;
    SourceValue inputs[] = {{.id=other}, absent, {.id=found}, absent, {.id=success}, present};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=optional}, inputs, 6, value);
}
/* `is T` over a closed data union is a variant test of the synthesized enum:
 * one tag comparison for a scalar/string member set, one nominal identity read
 * when every member is a Class handle (no stored tag there). The target must be
 * one of the canonical members. Narrowing the scrutinee is NOT performed; only
 * the Boolean test is produced. JSON category tests use the canonical arm. */
static bool source_is_expression(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceIsExprForm check = source_is_expr_form(ctx, node);
    bool null_target=check.type && source_type_ref_form(ctx, check.type).kind==XR_TREF_NULL;
    XrXirType target=XR_XIR_UNIT;
    if (!null_target && !source_type(ctx,check.type,&target)) return false;
    SourceValue input;
    SourceExpressionPlan *plan=ctx->active_expression;
    if (!plan || !plan->left)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"is expression has no collected operand");
    if (!source_plan_complete(ctx,plan->left,&input)) return false;
    if (input.type==XR_XIR_JSON_VALUE) {
        XrXirJsonArm arm=null_target ? XR_XIR_JSON_NULL_ARM : xr_xir_json_inject_arm(&ctx->types,target);
        if (arm==XR_XIR_JSON_ARM_COUNT && xr_xir_type_is_number(target))
            return source_json_number_check(ctx,input,target,XR_XIR_UNIT,value);
        if (arm==XR_XIR_JSON_ARM_COUNT)
            return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"this JSON.Value type test is not implemented");
        return source_json_test_arm(ctx,input,arm,value);
    }
    if (null_target && !source_type(ctx,check.type,&target)) return false;
    const XrXirTypeNode *shape=xr_xir_type_node(&ctx->types,input.type);
    if (!shape || shape->kind!=XR_XIR_TYPE_DATA_UNION || !xr_xir_data_union_shape(&ctx->types,input.type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"is requires a closed data-union operand");
    if (!xr_xir_data_union_contains(&ctx->types,input.type,target))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"is target is not a member of the union");
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_IS,XR_XIR_BOOL,
        {input.id,0},{0},(int64_t)target,{0}},value);
}
/* A binding narrowed to one member reads that member out of its union storage.
 * The narrowing fact is the proof DATA_UNION_GET requires. */
static bool source_union_member_value(SourceContext *ctx,SourceValue whole,XrXirType member,SourceValue *value) {
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_GET,member,{whole.id,0},{0},0,{0}},value);
}
/* Module storage is physically the union's first (lowest Checked type id)
 * member Class row, and the module-state validator checks that exact backing.
 * Fail closed here: a module-level Class-union binding may only be initialized
 * or assigned from an initializer whose static type is exactly that first
 * member. The decision uses the checked static type of the initializer, not its
 * syntax, so a first-member Class identity reaches the slot through any
 * expression (a variable, a constructor, or a function result). A sibling
 * member, a union-typed value or any other static type is rejected at compile
 * time instead of failing at startup. Function-local bindings keep every
 * member. */
static bool source_class_union_first_member(SourceContext *ctx, XrXirType type, XrXirType *first) {
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
    if(!node || node->kind!=XR_XIR_TYPE_DATA_UNION || node->parameter_count<2) return false;
    for(uint32_t p=0;p<node->parameter_count;++p)
        if(!xr_xir_type_is_class(&ctx->types,node->parameters[p].type)) return false;
    *first=node->parameters[0].type;
    return true;
}
/* The static Class identity the initializer is known to have. The caller asks
 * only after the initializer expression has been checked, so this is the
 * expression's own Checked type (SourceValue.static_type), not the union type a
 * contextual data-union conversion later writes into SourceValue.type. A call
 * keeps its declared result and a variable keeps its binding type. */
static bool source_module_union_storage(SourceContext *ctx, SourceNode *node, XrXirType slot_type,
    XrXirType value_type) {
    XrXirType first=XR_XIR_UNIT;
    if(!source_class_union_first_member(ctx,slot_type,&first)) return true;
    if(value_type==first) return true;
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "E0352: module-level union storage requires its first Class member; bind other members inside a function");
}
/* The test assertions that earlier releases spelled differently name their
 * replacement when nothing in scope declares the old spelling. */
static const char *source_undeclared_name(SourceContext *ctx, SourceNode *node) {
    static const struct { const char *name, *message; } retired[] = {
        {"assertEqual", "assertEqual does not exist; use expectEqual"},
        {"assertThrows", "assertThrows does not exist; use expectThrows"},
        {"assertPanics", "assertPanics does not exist; a test expects a panic with @test(panics: \"E0430\")"},
    };
    for (size_t i = 0; source_form(ctx, node) == AST_VARIABLE && i < sizeof(retired) / sizeof(*retired); ++i)
        if (source_text_same(ctx, node, source_variable_form(ctx, node).name, retired[i].name)) return retired[i].message;
    return "name is not an initialized value";
}
static bool expression_structural_body(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    switch (source_form(ctx, node)) {
    case AST_IS_EXPR: return source_is_expression(ctx,node,value);
    case AST_UNSAFE_EXPR: return source_unsafe_expression(ctx,node,context,value);
    case AST_LITERAL_NULL:
        if(context.present && context.type==XR_XIR_JSON_VALUE)return source_json_null(ctx,node,value);
        return source_nullable_value(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_NULL,
            .has_expected=context.present,.expected=context.type},0,value);
    case AST_MAP_LITERAL:
        if (context.present && xr_xir_type_is_nullable(&ctx->types, context.type))
            context.type = xr_xir_nullable_element(&ctx->types, context.type);
        return source_map_literal(ctx, node, context, value);
    case AST_FIXED_BYTES_LITERAL: return source_fixed_literal(ctx,node,value);
    case AST_ARRAY_LITERAL:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type = xr_xir_nullable_element(&ctx->types,context.type);
        return source_array_literal(ctx, node, context, value);
    case AST_TUPLE_LITERAL:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type=xr_xir_nullable_element(&ctx->types,context.type);
        return source_tuple_literal(ctx,node,context,value);
    case AST_INDEX_GET: return source_index_get(ctx, node, value);
    case AST_SLICE_EXPR: return source_slice(ctx,node,context,value);
    case AST_RANGE: return source_range_value(ctx,node,value);
    case AST_INDEX_SET: return source_index_set(ctx, node, value);
    case AST_LITERAL_TRUE: case AST_LITERAL_FALSE: case AST_LITERAL_STRING: case AST_LITERAL_RUNE:
        return source_literal(ctx, node, value);
    case AST_TEMPLATE_STRING: return source_template(ctx, node, value);
    case AST_CHANNEL_NEW: return source_channel_context_construct(ctx,node,context,value);
    case AST_NEW_EXPR:
        if (ctx->active_expression->binding)
            return source_constructor_new(ctx, node, context, value);
        if (source_new_expr_form(ctx, node).class_name && source_text_same(ctx,NULL,source_new_expr_form(ctx, node).class_name,"Atomic"))
            return source_atomic_explicit_construct(ctx,node,value);
        if (source_new_expr_form(ctx, node).class_name && source_text_same(ctx,NULL,source_new_expr_form(ctx, node).class_name,"Channel"))
            return source_channel_explicit_construct(ctx,node,value);
        if (source_new_expr_form(ctx, node).class_name &&
            source_text_same(ctx, NULL, source_new_expr_form(ctx, node).class_name, "Set"))
            return source_set_construct(ctx, node, context, value);
        if (source_new_expr_form(ctx, node).class_name &&
            source_text_same(ctx, NULL, source_new_expr_form(ctx, node).class_name, "Map"))
            return source_hash_construct(ctx, node, value);
        return source_array_construct(ctx, node, value);
    case AST_AS_EXPR: return source_explicit_cast(ctx,node,value);
    case AST_TRY_EXPR:
        if (!ctx->active_expression->left)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "try expression has no operand");
        if (source_try_expr_form(ctx, node).mode == XR_TRY_ASSERT)
            return source_try_assert(ctx, node, ctx->active_expression->left, value);
        if (source_try_expr_form(ctx, node).mode == XR_TRY_OPTIONAL)
            return source_try_optional(ctx, ctx->active_expression, value);
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid try expression mode");
    case AST_TERNARY: return source_conditional(ctx, node, context, value);
    case AST_MATCH_EXPR: {
        ++ctx->flow_alternatives;
        bool matched = source_facts_kill(ctx, node) &&
            source_match(ctx, node, context, !ctx->active_expression->statement_match, value);
        --ctx->flow_alternatives;
        return matched && source_facts_kill(ctx, node);
    }
    case AST_COMPTIME_EXPR: return source_comptime_expression(ctx,node,context,value);
    case AST_COPY_EXPR: return source_copy(ctx,node,context,value);
    case AST_MOVE_EXPR: return source_move(ctx,node,value);
    case AST_CALL_EXPR: return source_call(ctx, node, context, value);
    case AST_SUPER_CALL: return source_class_super(ctx,node,value);
    case AST_GO_EXPR: return source_go_call(ctx, node, context, value);
    case AST_AWAIT_EXPR: return source_task_await(ctx, node, context, value);
    case AST_FUNCTION_REF: return source_explicit_reference(ctx, node, context, value);
    case AST_FUNCTION_EXPR:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type=xr_xir_nullable_element(&ctx->types,context.type);
        return source_closure(ctx, node, context, value);
    case AST_STRUCT_LITERAL: return source_struct_literal(ctx, node, value);
    case AST_ENUM_CONSTRUCT: return source_enum_literal(ctx, node, value);
    case AST_MEMBER_SET: return source_struct_set(ctx, node, value);
    case AST_UNARY_NOT: case AST_BINARY_AND: case AST_BINARY_OR: return source_logic(ctx, node, value);
    case AST_NULLISH_COALESCE: return source_coalesce(ctx, node, context, value);
    case AST_FORCE_UNWRAP: return source_force_unwrap(ctx, node, value);
    case AST_OPTIONAL_CHAIN: return source_optional_chain(ctx, node, value);
    case AST_MEMBER_ACCESS: {
        SourceName *json = source_json_callable(ctx, node);
        if (json) return source_function_value(ctx, node, json, json, context, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        SourceMemberAccessForm member = source_member_access_form(ctx, node);
        SourceName *base = source_form(ctx, member.object) == AST_VARIABLE ? visible_name(ctx, source_variable_form(ctx, member.object).name) : NULL;
        SourceTypeArguments arguments = {0};
        if (!base || base->kind != SOURCE_MODULE) return source_member_value(ctx, node, base, &arguments, context, value);
        if(!source_query_module_qualifier(ctx,node,base))return false;
        return source_imported_value(ctx, node, base, imported_declaration(ctx, base, member.name), context, value);
    }
    case AST_THIS_EXPR: case AST_VARIABLE: {
        SourceName *symbol = ctx->active_expression->binding;
        if (source_local_name(symbol) && symbol->declaration) {
            SourceName *live_binding=ctx->locals;
            for (;live_binding;live_binding=live_binding->next) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (live_binding->declaration==symbol->declaration) break;
            }
            if (!source_name_ready(live_binding) || live_binding->kind!=symbol->kind || live_binding->type!=symbol->type)
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"declaration value is not ready in its lexical owner");
            symbol=live_binding;
        }
        if (symbol && (symbol->kind == SOURCE_FUNCTION || symbol->kind == SOURCE_IMPORT))
            return source_imported_value(ctx, node, symbol, symbol, context, value);
        if (!source_name_ready(symbol))
            return source_fail(ctx, node, XR_XIR_BAD_VALUE, symbol ? "name is not an initialized value" :
                source_undeclared_name(ctx, node));
        if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_READ)) return false;
        if (symbol->kind == SOURCE_UNIT_LOCAL)return source_binding_read(ctx,symbol,value);
        if (symbol->kind == SOURCE_LOCAL && symbol->construction) {
            if (xr_xir_type_is_class(&ctx->types,symbol->type)) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"class this cannot escape before constructor completion");
            return source_constructor_value(ctx,value);
        }
        if (source_fact_subject(ctx,symbol)) {
            SourceValue read;
            if (!source_binding_read(ctx, symbol, &read)) return false;
            SourceExpressionPlan *plan=ctx->active_expression;
            for (uint32_t layer=0;layer<plan->read_prefix;++layer)
                if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_unwrap_value(ctx,node,read,&read)) return false;
            if (plan->read_member && !source_union_member_value(ctx,read,plan->read_member,&read)) return false;
            *value=read; return true;
        }
        return source_binding_read(ctx, symbol, value);
    }
    case AST_COMPOUND_ASSIGNMENT: return source_compound(ctx, node, value);
    case AST_ASSIGNMENT: {
        SourceName *symbol = visible_name(ctx, source_assignment_form(ctx, node).name);
        SourceValue assigned;
        if(!symbol)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"assignment requires a mutable binding");
        XrXirTypedBindingAction preparation;
        if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_ASSIGN,(SourceValue){0},&preparation)||
            !source_hir_binding_emitted(ctx,&preparation,NULL,ctx->bodies[ctx->function].count))return false;
        if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_WRITE)) return false;
        SourceExpressionPlan *incoming=ctx->active_expression->left;
        if (!incoming || !source_plan_complete(ctx,incoming,&assigned)) return false;
        if(symbol->kind==SOURCE_SLOT &&
            !source_module_union_storage(ctx,node,symbol->type,assigned.static_type)) return false;

        ctx->active_expression->present_prefix=incoming->present_prefix;
        if (symbol->kind == SOURCE_LOCAL && !source_facts_assign(ctx, symbol, incoming->present_prefix)) return false;
        if (symbol->kind == SOURCE_UNIT_LOCAL) {
            *value = (SourceValue){.id=UINT32_MAX, .type=XR_XIR_UNIT,.place={0}}; return true;
        }
        if (!source_binding_assign(ctx,node,symbol,assigned)) return false;
        *value = assigned; return true;
    }
    default: return source_fail_syntax(ctx, node, "expression");
    }
}
/* Arithmetic chains retain only this dispatch frame, not every structural case. */
static bool expression_body(SourceContext *ctx,SourceNode *node,SourceExpectedType context,SourceValue *value) {
    if ((source_form(ctx, node)>=AST_BINARY_ADD && source_form(ctx, node)<=AST_BINARY_GE) ||
        source_form(ctx, node)==AST_UNARY_NEG || source_form(ctx, node)==AST_UNARY_BNOT)
        return source_arithmetic(ctx,node,context,value);
    if (source_form(ctx, node)==AST_GROUPING) {
        SourceExpressionPlan *child=ctx->active_expression->left;
        if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"group has no collected expression");
        if (!child->type_ready) child->expected=context;
        if (!source_plan_complete(ctx,child,value)) return false;
        source_read_forward(ctx->active_expression,child);
        return true;
    }
    return expression_structural_body(ctx,node,context,value);
}
static bool expression(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    return source_plan_expression(ctx, node, (SourceExpectedType){false,XR_XIR_UNIT, false, false}, value);
}
#include "xxir_source_expression_plan.inc.c"
#include "xxir_source_destructure.inc.c"
/* Assignment holds the whole RHS and every projected value before the first
 * existing binding is replaced. Discards never become writable names. */
static bool source_tuple_assignment_targets(SourceContext *ctx,SourceNode *node,SourceDestructurePlan *plan) {
    const SourceDestructure *pattern=source_destructure_assign_form(ctx, node).pattern;
    if (!pattern || source_destructure_form(ctx, pattern).type!=PATTERN_TUPLE || source_destructure_form(ctx, pattern).as.array.element_count<=0 ||
        (source_destructure_form(ctx, pattern).as.array.element_count && !source_destructure_form(ctx, pattern).as.array.elements))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"assignment requires a flat Tuple pattern");
    plan->count=(uint32_t)source_destructure_form(ctx, pattern).as.array.element_count;
    plan->fields=plan->count?source_alloc(ctx,plan->count,sizeof(*plan->fields)):NULL;
    if (plan->count && !plan->fields) return false;
    for (uint32_t i=0;i<plan->count;++i) {
        if (!source_request_poll(ctx,node)) return false;
        const SourceDestructure *field=source_destructure_form(ctx, pattern).as.array.elements[i];
        if (!field || (source_destructure_form(ctx, field).type!=PATTERN_IDENTIFIER && source_destructure_form(ctx, field).type!=PATTERN_SKIP) ||
            (source_destructure_form(ctx, field).type==PATTERN_IDENTIFIER && (!source_destructure_form(ctx, field).as.identifier.name || source_destructure_form(ctx, field).as.identifier.type)))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple assignment requires names or discards");
        plan->fields[i].pattern=field;
        if (source_destructure_form(ctx, field).type==PATTERN_SKIP || source_text_same(ctx,node,source_destructure_form(ctx, field).as.identifier.name,"_")) continue;
        for (uint32_t j=0;j<i;++j) {
            if (!(j%64u) && !source_request_poll(ctx,node)) return false;
            const SourceName *prior=plan->fields[j].symbol;
            if (!prior) continue;
            if (source_text_same(ctx,node,prior->name,source_destructure_form(ctx, field).as.identifier.name))
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"duplicate Tuple assignment target");
        }
        SourceName *symbol=visible_name(ctx,source_destructure_form(ctx, field).as.identifier.name);
        if (!symbol || !symbol->mutable || symbol->construction ||
            (symbol->kind!=SOURCE_LOCAL && symbol->kind!=SOURCE_SLOT))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Tuple assignment requires existing mutable bindings");
        plan->fields[i].symbol=symbol;
        XrXirTypedBindingAction preparation;
        if (!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_ASSIGN,(SourceValue){0},&preparation) ||
            !source_hir_binding_emitted(ctx,&preparation,NULL,ctx->bodies[ctx->function].count) ||
            !source_query_reference(ctx,node,symbol,symbol,XR_XIR_SOURCE_WRITE)) return false;
    }
    return true;
}
static bool source_tuple_assignment_types(SourceContext *ctx,SourceNode *node,
    XrXirType tuple,const SourceDestructurePlan *plan) {
    XrXirStatus status=xr_xir_typed_tuple_arity(&ctx->types,tuple,plan->count,ctx->request,NULL);
    if (status!=XR_XIR_OK) return source_fail(ctx,node,status,"Tuple assignment requires exact ordered arity");
    for (uint32_t i=0;i<plan->count;++i) {
        if (!source_request_poll(ctx,node)) return false;
        XrXirType field;const char *reason=NULL;
        status=xr_xir_typed_tuple_field_type(&ctx->types,tuple,i,ctx->request,&field,&reason);
        if (status!=XR_XIR_OK) return source_fail(ctx,node,status,reason?reason:"Tuple assignment field type failed");
        if (plan->fields[i].symbol && field!=plan->fields[i].symbol->type)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Tuple assignment field differs from its binding type");
    }
    return true;
}
static bool source_tuple_assignment(SourceContext *ctx,SourceNode *node) {
    SourceDestructurePlan plan={0};SourceValue initial;
    if (!source_tuple_assignment_targets(ctx,node,&plan) ||
        !expression(ctx,source_destructure_assign_form(ctx, node).value,&initial) ||
        !source_tuple_assignment_types(ctx,node,initial.type,&plan)) return false;
    for (uint32_t i=0;i<plan.count;++i)
        if (!source_tuple_projection(ctx,node,initial,i,&plan.fields[i].value)) return false;
    for (uint32_t i=0;i<plan.count;++i) {
        if (!(i%64u) && !source_request_poll(ctx,node)) return false;
        SourceDestructureField *field=&plan.fields[i];
        if (!field->symbol) continue;
        if ((field->symbol->kind==SOURCE_LOCAL && !source_facts_assign(ctx,field->symbol,0)) ||
            !source_binding_assign(ctx,node,field->symbol,field->value)) return false;
    }
    return true;
}

#include "xxir_source_bindings.inc.c"
static bool scoped_statement(SourceContext *ctx, SourceNode *node) {
    if (ctx->depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "source control depth exhausted");
    SourceName *saved = ctx->locals, *scope = ctx->scope;
    XrXirTypedBodyScope typed_scope={0};if(!source_hir_scope_enter(ctx,node,&typed_scope))return false;
    ctx->scope = saved; ++ctx->depth;
    bool result = statement(ctx, node, false);
    --ctx->depth; ctx->locals = saved; ctx->scope = scope;source_hir_scope_leave(ctx,typed_scope);return result;
}
static bool source_if(SourceContext *ctx, SourceNode *node) {
    SourceValue condition;
    SourceExpressionPlan *condition_plan=source_plan_collect(ctx,source_if_stmt_form(ctx, node).condition,(SourceExpectedType){0});
    if (!condition_plan) return false;
    SourceFullExpression enclosing=ctx->bodies[ctx->function].expression;
    if (!source_full_expression(ctx,source_if_stmt_form(ctx, node).condition,enclosing,true) ||
        !source_plan_complete(ctx,condition_plan,&condition)) return false;
    XrXirTypedBoolean typed;
    if (!source_boolean_check(ctx,node,XR_XIR_TYPED_BOOLEAN_IF,&condition,&typed) ||
        !source_full_expression(ctx,source_if_stmt_form(ctx, node).condition,enclosing,false)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t branch = body->count, yes = body->block_count;
    SourceFact *entry_facts = ctx->facts;SourceEpoch *entry_epochs=ctx->epochs;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id, 0}, {0}, 0, {0}}, NULL) ||
        !begin_block(ctx) || !source_condition_enter(ctx,condition_plan,true) ||
        !scoped_statement(ctx, source_if_stmt_form(ctx, node).then_branch)) return false;
    SourceFact *yes_end = ctx->facts;SourceEpoch *yes_epochs=ctx->epochs; bool yes_returned = ctx->returned;
    uint32_t yes_jump = UINT32_MAX, no_jump = UINT32_MAX;
    if (!ctx->returned) {
        yes_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t no = body->block_count;
    if (!begin_block(ctx)) return false;
    ctx->facts = entry_facts;ctx->epochs=entry_epochs;
    if (!source_condition_enter(ctx,condition_plan,false)) return false;
    if (source_if_stmt_form(ctx, node).else_branch && !scoped_statement(ctx, source_if_stmt_form(ctx, node).else_branch)) return false;
    SourceFact *no_end = ctx->facts;SourceEpoch *no_epochs=ctx->epochs; bool no_returned = ctx->returned;
    if (!ctx->returned) {
        no_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    body->recipes[branch].instruction.targets[0] = yes; body->recipes[branch].instruction.targets[1] = no;
    ctx->returned = yes_jump == UINT32_MAX && no_jump == UINT32_MAX;
    /* A path that exits leaves its opposite's facts behind (N-8); otherwise both paths must agree (N-9). */
    if (yes_returned && no_returned) {ctx->facts=entry_facts;ctx->epochs=entry_epochs;}
    else if (yes_returned) {ctx->facts=no_end;ctx->epochs=no_epochs;}
    else if (no_returned) {ctx->facts=yes_end;ctx->epochs=yes_epochs;}
    else if (!source_facts_join(ctx,yes_end,yes_epochs,no_end,no_epochs,&ctx->facts)) return false;
    if (!ctx->returned) {
        uint32_t join = body->block_count;
        if (!begin_block(ctx)) return false;
        if (yes_jump != UINT32_MAX) body->recipes[yes_jump].instruction.targets[0] = join;
        if (no_jump != UINT32_MAX) body->recipes[no_jump].instruction.targets[0] = join;
    }
    return true;
}
static bool source_increment(SourceContext *ctx, SourceNode *node) {
    const char *name = source_form(ctx, node) == AST_INC ? source_inc_form(ctx, node).name : source_inc_form(ctx, node).name;
    SourceName *symbol = visible_name(ctx, name);
    if(!symbol)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"increment requires a mutable integer binding");
    XrXirTypedBindingAction qualification;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_INCREMENT,(SourceValue){0},&qualification)||
        !source_hir_binding_emitted(ctx,&qualification,NULL,ctx->bodies[ctx->function].count))return false;
    if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_READ_WRITE)) return false;
    SourceValue old, one, result;
    if (!source_binding_read(ctx, symbol, &old) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, qualification.logical, {0}, {0}, 1, {0}}, &one) ||
        !source_recipe_record(ctx, (XrXirInstruction) {source_form(ctx, node) == AST_INC ? XR_XIR_ADD_INT : XR_XIR_SUB_INT, qualification.logical, {old.id, one.id}, {0}, XR_XIR_WRITTEN_OPERATOR, {0}}, &result)) return false;
    return source_binding_write(ctx, symbol, result);
}
static bool source_step(SourceContext *ctx, SourceNode *node) {
    if (!node) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    SourceFullExpression enclosing=ctx->bodies[ctx->function].expression;
    if (!source_full_expression(ctx,node,enclosing,true)) return false;
    SourceValue ignored;
    bool ok=source_form(ctx, node) == AST_INC || source_form(ctx, node) == AST_DEC ?
        source_increment(ctx,node) : expression(ctx,node,&ignored);
    return ok && source_full_expression(ctx,node,enclosing,false);
}
static bool check_dead_step(SourceContext *ctx, SourceNode *node) {
    if (!node) return true;
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceFunction saved = *body;
    XrXirGeneric generic = ctx->generics[ctx->function];
    bool returned = ctx->returned;
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    bool result = begin_block(ctx) && source_step(ctx, node);
    if (result) result=source_plan_discard(ctx,saved.expression_count);
    saved.recipe_storage=body->recipe_storage;
    saved.expressions=body->expressions;saved.expression_count=body->expression_count;
    if(result)result=source_hir_discard_to(ctx,saved.typed_projections);
    *body = saved; ctx->generics[ctx->function] = generic; ctx->returned = returned;
    ctx->facts=facts;ctx->epochs=epochs;
    return result;
}
static bool patch_exits(SourceContext *ctx, SourcePatch *patch, uint32_t target) {
    for (; patch; patch = patch->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        ctx->bodies[ctx->function].recipes[patch->instruction].instruction.targets[0] = target;
    }
    return true;
}
static const char *source_loop_label(const SourceContext *ctx, const SourceNode *node) {
    switch (source_form(ctx, node)) {
    case AST_WHILE_STMT: return source_while_stmt_form(ctx, node).label;
    case AST_FOR_STMT: return source_for_stmt_form(ctx, node).label;
    case AST_FOR_IN_STMT: return source_for_in_stmt_form(ctx, node).label;
    default: return NULL;
    }
}
static const char *source_loop_exit_label(const SourceContext *ctx, const SourceNode *node) {
    switch (source_form(ctx, node)) {
    case AST_BREAK_STMT: return source_break_stmt_form(ctx, node).label;
    case AST_CONTINUE_STMT: return source_continue_stmt_form(ctx, node).label;
    default: return NULL;
    }
}
static SourceLoop *source_loop_target(SourceContext *ctx, SourceNode *node, SourceLoop *loop, const char *label) {
    if (!label) return loop;
    for (; loop && ctx->diagnostic.status == XR_XIR_OK; loop = loop->parent) {
        if (loop->label && source_text_same(ctx, node, loop->label, label)) return loop;
    }
    return NULL;
}
static bool source_loop_label_allowed(SourceContext *ctx, SourceNode *node,SourceLoop *active,const char *label) {
    if (label && source_loop_target(ctx,node,active,label))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"duplicate active loop label");
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_loop_exit_failure(SourceContext *ctx, SourceNode *node, bool cleanup, const char *label) {
    if (cleanup)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0395: defer cannot exit an enclosing loop outside its body");
    if (label)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "loop exit label must name an active loop");
    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "loop exit requires an unlabelled enclosing loop");
}
static bool source_loop(SourceContext *ctx, SourceNode *node, SourceNode *condition_node, SourceNode *loop_body, SourceNode *step) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    /* The header joins the entry edge and the back edge, so facts about bindings the loop writes are gone. */
    bool has_break;
    if ((condition_node && !source_facts_kill(ctx, condition_node)) || (loop_body && !source_facts_kill(ctx, loop_body)) ||
        (step && !source_facts_kill(ctx, step)) || !source_has_break(ctx, loop_body, &has_break)) return false;
    SourceFact *header_facts = ctx->facts;SourceEpoch *header_epochs=ctx->epochs;
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t condition_block = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {condition_block, 0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    SourceValue condition;SourceExpressionPlan *condition_plan=NULL;
    SourceFullExpression enclosing={0};
    if (condition_node) {
        condition_plan=source_plan_collect(ctx,condition_node,(SourceExpectedType){0});
        if (!condition_plan) return false;
        enclosing=body->expression;
        if (!source_full_expression(ctx,condition_node,enclosing,true) ||
            !source_plan_complete(ctx,condition_plan,&condition)) return false;
    }
    else if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}}, &condition)) return false;
    XrXirTypedBoolean typed;
    if (!source_boolean_check(ctx,node,XR_XIR_TYPED_BOOLEAN_LOOP,&condition,&typed)) return false;
    if (condition_node && !source_full_expression(ctx,condition_node,enclosing,false)) return false;
    uint32_t branch = body->count, entry = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id, 0}, {entry, 0}, 0, {0}}, NULL) || !begin_block(ctx) ||
        (condition_plan && !source_condition_enter(ctx,condition_plan,true))) return false;
    SourceLoop loop = {.parent=ctx->loop,.frontier=body->frontier,.lexical_scope=body->typed_scope,
        .label=source_loop_label(ctx, node)};
    ctx->loop = &loop;
    bool ok = scoped_statement(ctx, loop_body); ctx->loop = loop.parent;
    if (!ok) return false;
    ctx->facts = header_facts;ctx->epochs=header_epochs;
    if (!ctx->returned || loop.continues) {
        uint32_t next = step ? body->block_count : condition_block;
        if (!ctx->returned && !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {next, 0}, 0, {0}}, NULL)) return false;
        if (!patch_exits(ctx, loop.continues, next)) return false;
        if (step && (!begin_block(ctx) || !source_step(ctx, step) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {condition_block, 0}, 0, {0}}, NULL))) return false;
    } else if (!check_dead_step(ctx, step)) return false;
    uint32_t exit = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[1] = exit;
    ctx->facts = header_facts;ctx->epochs=header_epochs;
    if (!has_break && condition_plan && !source_condition_enter(ctx,condition_plan,false)) return false;
    return patch_exits(ctx, loop.breaks, exit);
}
static bool source_for(SourceContext *ctx, SourceNode *node) {
    SourceForStmtForm loop = source_for_stmt_form(ctx, node);
    if (!source_loop_label_allowed(ctx,node,ctx->loop,loop.label)) return false;
    SourceName *saved = ctx->locals, *scope = ctx->scope;ctx->scope=saved;
    XrXirTypedBodyScope typed_scope={0};if(!source_hir_scope_enter(ctx,node,&typed_scope))return false;
    bool ok = !loop.initializer || statement(ctx, loop.initializer, false);
    if (ok) ok = source_loop(ctx, node, loop.condition, loop.body, loop.increment);
    ctx->locals=saved;ctx->scope=scope;source_hir_scope_leave(ctx,typed_scope);return ok;
}
static bool source_loop_exit(SourceContext *ctx, SourceNode *node) {
    bool stop = source_form(ctx, node) == AST_BREAK_STMT;
    const char *label = source_loop_exit_label(ctx, node);
    SourceLoop *loop = source_loop_target(ctx, node, ctx->loop, label);
    if (!loop) return source_loop_exit_failure(ctx, node, ctx->bodies[ctx->function].cleanup_depth != 0, label);
    uint32_t target = loop->frontier;
    if(!source_task_scope_transfer(ctx,node,target))return false;
    SourcePatch **head = stop ? &loop->breaks : &loop->continues;
    SourcePatch *patch = source_alloc(ctx, 1, sizeof(*patch)); if (!patch) return false;
    *patch = (SourcePatch) {*head, ctx->bodies[ctx->function].count}; *head = patch;
    ctx->returned = true;
    if (ctx->bodies[ctx->function].frontier != target) return source_leave(ctx, 0, target);
    return source_recipe_record(ctx, (XrXirInstruction) {.op=XR_XIR_JUMP, .type=XR_XIR_UNIT}, NULL);
}
#include "xxir_source_cleanup.inc.c"
#include "xxir_source_iteration.inc.c"
#include "xxir_source_json_record_array.inc.c"
#include "xxir_source_json_record_decode.inc.c"
#include "xxir_source_json_encoding.inc.c"
#include "xxir_source_catch.inc.c"
static bool source_unreachable_statement(SourceContext *ctx, SourceNode *node);
#include "xxir_source_statements.inc.c"
static bool source_core_result_scope(SourceContext *ctx, SourceNode *node, uint32_t index) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    const uint32_t count = 2;
    const XrXirGeneric declared = ctx->generics[index];
    if (declared.parameter_count != count - 1 || decl.param_count != 4 ||
        !decl.params || !decl.params[0] || !source_parameter_form(ctx, decl.params[0]).type ||
        (!declared.constraints || declared.constraints[0].markers != XR_XIR_CONSTRAINT_ERROR ||
            declared.constraints[0].interfaces || declared.constraints[0].interface_count))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core action result scope is invalid");
    SourceTypeRef *action = source_parameter_form(ctx, decl.params[0]).type;
    SourceTypeRef *result = source_type_ref_form(ctx, action).kind == XR_TREF_FUNCTION && source_type_ref_form(ctx, action).nchildren == 1 && source_type_ref_form(ctx, action).children ? source_type_ref_form(ctx, action).children[0] : NULL;
    if (!result || source_type_ref_form(ctx, result).kind != XR_TREF_NAMED || !source_type_ref_form(ctx, result).name || !source_text_same(ctx, NULL, source_type_ref_form(ctx, result).name, "R") || source_type_ref_form(ctx, result).nchildren)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core callback result annotation is invalid");
    SourceGenericParameter **parameters = source_alloc(ctx,count,sizeof(*parameters));
    SourceGenericParameter *parameter = source_make_type_parameter(ctx, source_type_ref_form(ctx, result).name);
    XrXirConstraint *constraints = source_alloc(ctx,count,sizeof(*constraints));
    uint32_t *kinds = source_alloc(ctx,count,sizeof(*kinds));
    if (!parameters || !parameter || !constraints || !kinds) return false;
    parameters[0] = parameter;
    kinds[0] = XR_XIR_BINDER_RESULT_VARIABLE;
    parameters[1] = decl.type_params[0];
    constraints[1] = declared.constraints[0];
    kinds[1] = XR_XIR_BINDER_TYPE;
    SourceFunction *body = &ctx->bodies[index];
    body->type_parameters = parameters;
    body->type_parameter_count = count;
    body->generic_owner = body->declaration;
    ctx->generics[index] = (XrXirGeneric){constraints,count,NULL,0,kinds};
    ctx->has_generics = true;
    return true;
}
static bool source_test_role(SourceContext *ctx, SourceNode *node, XrXirFunctionIdentity *identity) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (decl.attr_count < 0 || (decl.attr_count && !decl.attributes))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "function attributes are malformed");
    for (int a = 0; a < decl.attr_count; ++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrAttribute *attribute = decl.attributes[a];
        if (!attribute || identity->test_role)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "conflicting test attributes");
        switch (attribute->kind) {
        case ATTR_TEST: case ATTR_TEST_TIMEOUT: case ATTR_TEST_PANICS:
            identity->test_role = XR_XIR_TEST_ROLE_TEST; break;
        case ATTR_TEST_SKIP: identity->test_role = XR_XIR_TEST_ROLE_SKIP; break;
        case ATTR_BEFORE_ALL: identity->test_role = XR_XIR_TEST_ROLE_BEFORE_ALL; break;
        case ATTR_AFTER_ALL: identity->test_role = XR_XIR_TEST_ROLE_AFTER_ALL; break;
        case ATTR_BEFORE_EACH: identity->test_role = XR_XIR_TEST_ROLE_BEFORE_EACH; break;
        case ATTR_AFTER_EACH: identity->test_role = XR_XIR_TEST_ROLE_AFTER_EACH; break;
        case ATTR_NATIVE: continue;
        default: return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, "this function attribute");
        }
        if (attribute->timeout < 0 || (attribute->kind != ATTR_TEST_TIMEOUT && attribute->timeout))
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid test timeout");
        identity->test_timeout_milliseconds = (uint32_t)attribute->timeout;
        if ((attribute->kind == ATTR_TEST_PANICS) != (attribute->panic_code != 0) ||
            attribute->panic_code > 9999)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid expected panic code");
        if (attribute->panic_code && !xr_xir_target_supports_test_process(&ctx->target))
            return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "expected panic tests require child processes");
        identity->test_panic_code = attribute->panic_code;
    }
    if (identity->test_role && (decl.param_count || decl.type_param_count))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "test functions and hooks require no parameters or type parameters");
    return true;
}
#include "xxir_source_generator.inc.c"
static bool source_package_c_declaration(SourceContext *ctx, SourceNode *node, XrXirFunctionIdentity *identity) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (!(decl.extern_flags & XR_EXTERN_UNSAFE_BLOCK))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declarations require unsafe extern \"C\"");
    const XrModuleIdentityAuthority *authority = &ctx->graph->specs[ctx->module].authority;
    const XrNativePackagePlan *package = ctx->native_package;
    if (!package || !package->valid || !package->root || !authority->physical_root ||
        authority->kind != XR_MODULE_IDENTITY_PROJECT || ctx->module != (uint32_t)ctx->graph->entry_index ||
        ctx->linkage_kind != XR_XIR_PROGRAM || !source_text_same(ctx, node, authority->physical_root, package->root))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires its owning project's native package");
    const XrNativeUnit *image = NULL;
    const XrNativeUnit *source = xr_native_package_scalar_source(package, &image);
    if (!source)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "foreign declarations currently require a single C source with same-name symbols");
    if (image && (!decl.name || !xr_native_package_scalar_contract(package, source, decl.name, strlen(decl.name))))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires its shipping scalar contract");
    if (decl.extern_flags & XR_EXTERN_REENTERS)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "foreign reentry requires a verified callback bridge");
    if (!source_text_same(ctx, node, decl.extern_abi, "C") || decl.body || decl.type_param_count ||
        xr_function_is_unsafe(decl.modifiers) || xr_function_is_nosuspend(decl.modifiers) || decl.attr_count ||
        decl.param_count != 1 || !decl.params || !decl.params[0] ||
        source_parameter_form(ctx, decl.params[0]).passing_mode != XR_PARAM_READ || source_parameter_form(ctx, decl.params[0]).is_rest || source_parameter_form(ctx, decl.params[0]).default_value)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires the C signature fn(value: i64) -> i64");
    identity->promises |= XR_XIR_FUNCTION_PACKAGE_C;
    if (!(decl.extern_flags & XR_EXTERN_SAFE)) identity->promises |= XR_XIR_FUNCTION_UNSAFE;
    if (decl.extern_flags & XR_EXTERN_MAIN) identity->promises |= XR_XIR_FUNCTION_PACKAGE_C_MAIN;
    if (decl.extern_flags & XR_EXTERN_PINNED) identity->promises |= XR_XIR_FUNCTION_PACKAGE_C_PINNED;
    if (decl.extern_flags & XR_EXTERN_BLOCKS) identity->promises |= XR_XIR_FUNCTION_PACKAGE_C_BLOCKS;
    return true;
}

/* Whether the result of a declaration borrows from the parameter that its registry entry names. */
static bool source_native_lender(SourceContext *ctx, const SourceFunctionDeclForm *decl, const XrNativeEntry *entry) {
    if (!entry->lender) return !decl->borrow_origin_count;
    return decl->borrow_origin_count == 1 && decl->borrow_origins &&
        decl->borrow_origins[0].kind == AST_BORROW_ORIGIN_PARAM_NAME && entry->lender <= (uint32_t)decl->param_count &&
        source_text_same(ctx, NULL, decl->borrow_origins[0].name, source_parameter_form(ctx, decl->params[entry->lender - 1]).name);
}

/* The generated registry already holds every declaration of the library. */
static bool source_native_declaration(SourceContext *ctx, SourceNode *node, XrXirFunctionIdentity *identity) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (ctx->graph->specs[ctx->module].authority.kind != XR_MODULE_IDENTITY_STDLIB)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@native declares only functions of the standard library");
    if (source_is_exported(ctx, node) || decl.attr_count != 1 || decl.type_param_count ||
        decl.required_count != decl.param_count || decl.throws_clause.syntax != XR_THROWS_OMITTED ||
        xr_function_is_unsafe(decl.modifiers) || xr_function_is_nosuspend(decl.modifiers))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "a @native function is private and has no other attribute, modifier or default value");
    const XrXirSourceModule *module = &ctx->modules[ctx->module];
    identity->native_callable = xr_native_entry_declaration(module->name, module->name_length, decl.name);
    if (!xir_native_suspends(identity->native_callable)) identity->promises |= XR_XIR_FUNCTION_NO_SUSPEND;
    const XrNativeEntry *entry = xr_native_entry(identity->native_callable);
    return (entry && entry->flags == decl.native->native_flags && source_native_lender(ctx, &decl, entry) &&
        source_text_same(ctx, node, decl.native->str_arg, entry->symbol)) || source_fail(ctx, node, XR_XIR_BAD_TYPE,
        "@native declaration differs from the generated native registry");
}

static bool declare_function(SourceContext *ctx, SourceNode *node, uint32_t index) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (decl.type_param_count < 0 || decl.type_param_count > 65536 || (decl.borrow_origin_count && !decl.native) ||
        (!decl.is_extern && !decl.body) || decl.param_count > 65536 || decl.param_count < 0)
        return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, "this function declaration syntax");
    XrXirFunctionIdentity identity = {.module = ctx->module, .exported = source_is_exported(ctx, node)};
    if (xr_function_is_nosuspend(decl.modifiers))
        identity.promises |= XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_DECLARED_NO_SUSPEND;
    if (xr_function_is_unsafe(decl.modifiers)) identity.promises |= XR_XIR_FUNCTION_UNSAFE;
    if (decl.is_extern && !(decl.native ? source_native_declaration(ctx, node, &identity) :
        source_package_c_declaration(ctx, node, &identity))) return false;
    if (!source_test_role(ctx, node, &identity)) return false;
    if (identity.test_role && (identity.promises & XR_XIR_FUNCTION_UNSAFE))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "test functions and hooks cannot be unsafe");
    SourceName *symbol = add_module_name(ctx, ctx->module, decl.name, node);
    if (!symbol) return false;
    symbol->kind = SOURCE_FUNCTION; symbol->index = index;
    SourceFunction *body = &ctx->bodies[index]; body->node = body->type_owner = node; body->module = ctx->module;
    body->parameter_scope = symbol->hir_item;
    ctx->function = index;
    ctx->identities[index] = identity;
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_FUNCTION, 0, source_query_range(ctx, node, decl.name))) return false;
    body->declaration = symbol->declaration;
    if ((identity.promises & XR_XIR_FUNCTION_UNSAFE) &&
        !source_query_syntax_role(ctx, symbol->declaration,
            ctx->syntax.declarations[symbol->declaration - 1].role, XR_XIR_SOURCE_SYNTAX_UNSAFE)) return false;
    body->generic_owner = decl.type_param_count ? symbol->declaration : 0;
    body->type_parameters = decl.type_params; body->type_parameter_count = (uint32_t)decl.type_param_count;
    XrXirConstraint *constraints = decl.type_param_count ? source_alloc(ctx, (size_t) decl.type_param_count, sizeof(*constraints)) : NULL;
    if (decl.type_param_count && !constraints) return false;
    ctx->generics[index].constraints = constraints;
    ctx->generics[index].parameter_count = (uint32_t) decl.type_param_count;
    ctx->has_generics |= decl.type_param_count != 0;
    if (decl.type_param_count && !decl.type_params)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"function type parameters are missing");
    for (int i = 0; i < decl.type_param_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!decl.type_params[i] || !source_generic_parameter_form(ctx, decl.type_params[i]).name || !*source_generic_parameter_form(ctx, decl.type_params[i]).name)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"function type parameter is malformed");
    }
    for (int i = 0; i < decl.type_param_count; ++i) {
        SourceGenericParameter *parameter = decl.type_params[i];
        if (!source_parameter_constraints(ctx, node, parameter, &constraints[i])) return false;
        for (int j = 0; j < i; ++j) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameter).name, source_generic_parameter_form(ctx, decl.type_params[j]).name))
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "duplicate type parameter");
        }
    }
    if (ctx->core_factory && index == 3 && !source_core_result_scope(ctx,node,index)) return false;
    body->parameters = decl.param_count ? source_alloc(ctx, (size_t) decl.param_count, sizeof(*body->parameters)) : NULL;
    if (decl.param_count && !body->parameters) return false;
    XrXirFunction *function = &ctx->functions[index];
    *function = (XrXirFunction) {decl.name, (uint32_t) source_text_size(ctx, decl.name), body->parameters,
        (uint32_t) decl.param_count, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0, XR_XIR_NEVER,0,NULL,0,NULL};
    if (!source_type(ctx, decl.return_type, &function->result) ||
        !source_error_clause_type(ctx, node, &decl.throws_clause, &function->error_type)) return false;
    if (identity.test_role) {
        const SourceName *failure=source_prelude_name(ctx,XIR_TEST_FAILURE_NAME);
        if (!failure || failure->kind!=SOURCE_NOMINAL || !xr_xir_type_is_enum(&ctx->types,failure->type))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"test role requires the prelude TestFailure enum");
        XrXirCallableParameter members[]={{.type=function->error_type},{.type=failure->type}};
        if (!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,.parameters=members,
            .parameter_count=2},&function->error_type)) return false;
    }
    if (identity.test_role && function->result != XR_XIR_UNIT)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "test functions and hooks cannot return a value");
    for (int i = 0; i < decl.param_count; ++i) {
        SourceParameter *param = decl.params[i];
        bool by_reference = source_parameter_form(ctx, param).passing_mode == XR_PARAM_REF;
        if (!source_parameter_form(ctx, param).type || (source_parameter_form(ctx, param).passing_mode != XR_PARAM_READ && source_parameter_form(ctx, param).passing_mode!=XR_PARAM_MOVE && !by_reference) || source_parameter_form(ctx, param).pattern ||
            (by_reference && source_parameter_form(ctx, param).default_value) ||
            !source_type(ctx, source_parameter_form(ctx, param).type, &body->parameters[i]) || (body->parameters[i] == XR_XIR_UNIT && !by_reference))
            return source_fail_feature(ctx, node, XR_XIR_BAD_TYPE,
                source_parameter_form(ctx, param).is_rest ? "variadic parameter syntax" :
                source_parameter_form(ctx, param).passing_mode == XR_PARAM_MOVE ? "move parameter syntax" :
                source_parameter_form(ctx, param).pattern ? "destructured parameter syntax" :
                by_reference && source_parameter_form(ctx, param).default_value ? "default-value syntax for ref parameters" :
                !source_parameter_form(ctx, param).type ? "untyped parameter syntax" : "this parameter declaration syntax");
        if (source_parameter_form(ctx, param).is_rest) {
            if (i + 1 != decl.param_count || source_parameter_form(ctx, param).passing_mode!=XR_PARAM_READ || source_parameter_form(ctx, param).default_value || identity.test_role)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"rest requires one final READ parameter without a default");
            if (!source_array_element_type(ctx,body->parameters[i],&body->parameters[i])) return false;
            identity.promises|=XR_XIR_FUNCTION_REST;
        }
        /* A ref parameter is the caller's mutable cell: reads and writes in the body reach the
         * caller's binding through it, exactly as a captured mutable variable does. */
        if (by_reference && !source_ref_parameter_type(ctx, param, body->parameters[i], &body->parameters[i])) return false;
    }
    if (decl.native && !xir_native_callable_types(identity.native_callable, &ctx->types, body->parameters,
        function->parameter_count, function->result, function->error_type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@native declaration differs from the generated native registry");
    if (decl.is_extern && !decl.native && (function->result != XR_XIR_I64 || function->error_type != XR_XIR_NEVER ||
        function->parameters[0] != XR_XIR_I64))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires the C signature fn(value: i64) -> i64");
    if (!source_move_parameters(ctx,index,decl.params,(uint32_t)decl.param_count,0,NULL) ||
        !source_generator_declaration(ctx,node,index,&identity,0)) return false;
    ctx->identities[index] = identity;
    return source_query_parameters(ctx, symbol->declaration);
}
static bool source_resolved_identity(SourceContext *ctx, const XrModuleSpec *spec, const XrModuleId *id) {
    return spec->kind == id->kind && spec->authority.kind == id->authority.kind &&
        source_text_same(ctx, NULL, spec->logical_path, id->logical_path) &&
        source_text_same(ctx, NULL, spec->authority.namespace_id, id->authority.namespace_id) &&
        source_text_same(ctx, NULL, spec->authority.physical_root, id->authority.physical_root) &&
        (spec->embedded_source ? !id->source_path : source_text_same(ctx, NULL, spec->source_path, id->source_path));
}
#include "xxir_source_imports.inc.c"
#include "xxir_source_error_syntax.inc.c"
#include "xxir_source_function_inventory.inc.c"
#include "xxir_source_library.inc.c"
#include "xxir_source_exported_const.inc.c"
#include "xxir_source_history_receive.inc.c"
#include "xxir_source_declaration_storage.inc.c"
#include "xxir_source_entry.inc.c"

#include "xxir_source_internal_storage.inc.c"
static bool collect_declarations(SourceContext *ctx) {
    uint32_t count = (uint32_t) ctx->graph->spec_count, functions = count + (ctx->linkage_kind == XR_XIR_PROGRAM), slots = 0, nominals = 0, interfaces = 0;
    uint32_t readers = ctx->repl_tail ? 1u : 0u, function_values=0;
    SourceClosureCount closures = {.ctx=ctx};
    for (uint32_t m = 0; m < count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = m;
        SourceNode *ast = source_module_root(ctx, m);
        if(ctx->graph->specs[m].representation==XR_MODULE_CHECKED_LIBRARY) {
            bool first=source_library_group_first(ctx,m);
            if(ctx->diagnostic.status!=XR_XIR_OK ||
                (first && !source_library_group_inventory(ctx,&functions,&slots,&nominals,&interfaces))) return false;
            continue;
        }
        if (source_owned_checked(&ctx->graph->specs[m])) {
            const XrXirModule *library=source_owned_module_view(ctx,m);
            if(!library)return false;
            uint32_t imported = 0;
            if(!source_library_inventory(ctx,m,library,&imported,&slots))return false;
            if(imported > ctx->compile.limits.functions ||
                functions > ctx->compile.limits.functions-imported)
                return source_fail(ctx,NULL,XR_XIR_BUDGET,"library function inventory exhausted");
            functions+=imported;
            if (!source_library_declaration_inventory(ctx,m,library,&nominals,&interfaces)) return false;
            continue;
        }
        if (!ast || source_form(ctx, ast) != AST_PROGRAM) return source_fail(ctx, ast, XR_XIR_BAD_STRUCTURE, "parsed module required");
        if (!source_module_entry_check(ctx,ast) || !count_closures(ast,&closures)) return false;
        for (int i = 0; i < source_program_form(ctx, ast).count; ++i) {
            SourceNode *node = source_program_form(ctx, ast).statements[i];
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_form(ctx, node) == AST_FUNCTION_DECL) {
                ++functions;
                if(ctx->interactive && ctx->binding_readers && m==(uint32_t)ctx->graph->entry_index && !source_function_decl_form(ctx, node).type_param_count) {
                    if(readers==UINT32_MAX)return source_fail(ctx,node,XR_XIR_BUDGET,"function reader inventory exhausted");
                    ++readers;++function_values;
                }
            }
            if (source_form(ctx, node) == AST_INTERFACE_DECL) ++interfaces;
            if (source_form(ctx, node) == AST_STRUCT_DECL || source_form(ctx, node) == AST_CLASS_DECL || source_form(ctx, node) == AST_ENUM_DECL) ++nominals;
            if (source_form(ctx, node) == AST_STRUCT_DECL || source_form(ctx, node) == AST_CLASS_DECL || source_form(ctx, node) == AST_ENUM_DECL) {
                SourceNominalDeclaration declaration;
                if (!source_nominal_declaration(ctx,node,&declaration)) return false;
                if (functions > ctx->compile.limits.functions || declaration.method_count < 0 ||
                    (uint32_t)declaration.method_count > ctx->compile.limits.functions - functions)
                    return source_fail(ctx,node,XR_XIR_BUDGET,"method function budget exhausted");
                functions += (uint32_t)declaration.method_count;
                if(source_form(ctx, node)==AST_CLASS_DECL && source_class_stage_eligible(ctx,node)) {
                    if(functions>=ctx->compile.limits.functions)return source_fail(ctx,node,XR_XIR_BUDGET,"class field helper capacity exhausted");
                    ++functions;
                }
            }
            if (source_form(ctx, node) == AST_STRUCT_DECL || source_form(ctx, node) == AST_CLASS_DECL) {
                SourceClassDeclForm decl = source_class_decl_form(ctx, node);
                for (int f = 0; f < decl.field_count; ++f) {
                    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                    if (source_form(ctx, decl.fields[f]) == AST_FIELD_DECL && source_field_decl_form(ctx, decl.fields[f]).initializer) {
                        if (functions >= ctx->compile.limits.functions)
                            return source_fail(ctx, node, XR_XIR_BUDGET, "field initializer function budget exhausted");
                        ++functions;
                    }
                }
            }
            if (source_form(ctx, node) == AST_VAR_DECL || source_form(ctx, node) == AST_CONST_DECL) {
                if (slots==UINT32_MAX) return source_fail(ctx,node,XR_XIR_BUDGET,"module binding inventory exhausted");
                ++slots;
                if (ctx->diagnostic.status!=XR_XIR_OK) return false;
                if (ctx->binding_readers && m==(uint32_t)ctx->graph->entry_index) {
                    uint32_t added=source_form(ctx, node)==AST_VAR_DECL ? 3u : 1u;
                    if (readers>UINT32_MAX-added) return source_fail(ctx,node,XR_XIR_BUDGET,"binding accessor inventory exhausted");
                    readers+=added;
                }
            }
            if(source_form(ctx, node)==AST_DESTRUCTURE_DECL) {
                SourceDestructurePlan plan={0};
                if (!source_destructure_pattern(ctx,node,&plan)) return false;
                if (plan.count>UINT32_MAX-slots)
                    return source_fail(ctx,node,XR_XIR_BUDGET,"module binding inventory exhausted");
                slots+=plan.count;
                if (ctx->binding_readers && m==(uint32_t)ctx->graph->entry_index) {
                    uint32_t added=source_destructure_decl_form(ctx, node).is_const ? 1u : 3u;
                    for (uint32_t f=0;f<plan.count;++f) {
                        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                        if (readers>UINT32_MAX-added)
                            return source_fail(ctx,node,XR_XIR_BUDGET,"binding accessor inventory exhausted");
                        readers+=added;
                    }
                }
            }
        }
    }
    if (functions > ctx->compile.limits.functions || closures.defaults > ctx->compile.limits.functions - functions)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "default argument function budget exhausted");
    functions += closures.defaults;
    ctx->nested_default_count=closures.nested_defaults;
    if (functions > ctx->compile.limits.functions || closures.count > ctx->compile.limits.functions - functions)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"function budget exhausted");
    ctx->first_closure = ctx->next_closure = functions - (ctx->linkage_kind == XR_XIR_PROGRAM);
    functions += closures.count;
    ctx->function_count = functions; ctx->slot_count = slots; ctx->module_count = count;
    if (nominals > UINT32_MAX - functions)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "default constructor capacity exhausted");
    uint32_t capacity = functions + nominals;
    if (!source_comptime_inventory(ctx,closures.comptime,&capacity)) return false;
    if (closures.helpers > UINT32_MAX - capacity)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"synthetic helper capacity exhausted");
    capacity += closures.helpers;
    /* Each source module can own one canonical decoder body. */
    if (count>UINT32_MAX-capacity) return source_fail(ctx,NULL,XR_XIR_OVERFLOW,"native callable capacity overflow");
    capacity+=count;
    if (count>UINT32_MAX-capacity) return source_fail(ctx,NULL,XR_XIR_OVERFLOW,"split producer capacity overflow");
    capacity+=count;
    if (count>UINT32_MAX-capacity) return source_fail(ctx,NULL,XR_XIR_OVERFLOW,"string producer capacity overflow");
    capacity+=count;
    if (!ctx->core_factory && capacity <= UINT32_MAX - 15) capacity += 15;
    if (readers>UINT32_MAX-capacity) return source_fail(ctx,NULL,XR_XIR_BUDGET,"binding reader capacity exhausted");
    capacity+=readers;
    if (capacity > ctx->compile.limits.functions) capacity = ctx->compile.limits.functions;
    ctx->function_capacity = capacity;
    ctx->function_value_capacity=function_values;
    if (!source_declaration_storage(ctx,nominals,interfaces) || !source_declaration_modules(ctx)) return false;
    for (uint32_t m = 0; m < count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = m;
        SourceNode *ast = source_module_root(ctx, m);
        if(source_owned_checked(&ctx->graph->specs[m])) {
            if (source_library_first(ctx,m) && !source_library_reserve(ctx,m)) return false;
            if (ctx->diagnostic.status != XR_XIR_OK) return false;
            continue;
        }
        for (int i = 0; i < source_program_form(ctx, ast).count; ++i) {
            SourceNode *node = source_program_form(ctx, ast).statements[i];
            if (source_form(ctx, node) == AST_INTERFACE_DECL && !source_interface_declare(ctx,node)) return false;
            if (source_form(ctx, node) == AST_STRUCT_DECL && !source_struct_declare(ctx, node)) return false;
            if (source_form(ctx, node) == AST_CLASS_DECL && !source_class_declare(ctx,node)) return false;
            if (source_form(ctx, node) == AST_ENUM_DECL && !source_enum_declare(ctx, node)) return false;
            if (source_form(ctx, node) == AST_IMPORT_STMT && !declare_import(ctx, node)) return false;
        }
    }
    if (!source_library_metadata(ctx) || !source_history_bindings(ctx,true) || !source_bind_reexports(ctx)) return false;
    if (!source_internal_storage_declare(ctx) || !source_nominal_constraints(ctx) || !source_interface_constraints(ctx) ||
        !source_interface_signatures(ctx) || !source_struct_fields(ctx) || !source_enum_fields(ctx) ||
        !source_class_field_capabilities(ctx)) return false;
    if (!source_struct_defaultability(ctx)) return false;
    if (!source_history_dependencies(ctx)) return false;
    uint32_t function = count, slot = 0;
    for (uint32_t m = 0; m < count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = m;
        XrModuleSpec *spec = &ctx->graph->specs[m];
        if(source_owned_checked(spec)){
            bool first = source_library_first(ctx,m);
            if(ctx->diagnostic.status!=XR_XIR_OK)return false;
            if (first && !(spec->representation==XR_MODULE_CHECKED_HISTORY ?
                source_history_install(ctx,m,&function,&slot) : source_library_install(ctx,m,&function,&slot))) return false;
            continue;
        }
        const SourceProgramForm program = source_program_form(ctx, source_module_root(ctx, m));
        for (int i = 0; i < program.count; ++i) {
            SourceNode *node = program.statements[i];
            if (source_form(ctx, node) == AST_FUNCTION_DECL) { if (!declare_function(ctx, node, function++)) return false; }
            else if (source_form(ctx, node) == AST_VAR_DECL || source_form(ctx, node) == AST_CONST_DECL) {
                if (source_is_exported(ctx, node) && !source_exported_const_syntax(ctx,node))
                    return ctx->diagnostic.status==XR_XIR_OK ? source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"exported state is not admitted") : false;
                SourceName *symbol = add_module_name(ctx, m, source_var_decl_form(ctx, node).name, node);
                if (!symbol) return false;
                symbol->kind = SOURCE_SLOT; symbol->index = slot; symbol->module=m; symbol->mutable = !source_var_decl_form(ctx, node).is_const;
                if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_BINDING, 0, source_query_range(ctx, node, symbol->name))) return false;
                ctx->slots[slot++] = (XrXirSlot) {m, XR_XIR_UNIT, symbol->mutable};
            } else if(source_form(ctx, node)==AST_DESTRUCTURE_DECL) {
                SourceDestructurePlan plan={0};
                if (!source_destructure_pattern(ctx,node,&plan)) return false;
                for(uint32_t f=0;f<plan.count;++f) {
                    if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
                    const SourceDestructure *field=plan.fields[f].pattern;
                    if(source_is_exported(ctx, node)) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"exported state is not admitted");
                    SourceName *symbol=add_module_name(ctx,m,source_destructure_form(ctx, field).as.identifier.name,node);
                    if(!symbol)return false;
                    symbol->kind=SOURCE_SLOT;symbol->index=slot;symbol->module=m;symbol->mutable=!source_destructure_decl_form(ctx, node).is_const;
                    if(!source_query_declare(ctx,symbol,XR_XIR_SOURCE_BINDING,0,source_destructure_range(ctx,field)))return false;
                    ctx->slots[slot++]=(XrXirSlot){m,XR_XIR_UNIT,symbol->mutable};
                }
            }
        }
    }
    if (slot!=ctx->slot_count) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"module slot inventory mismatch");
    if (!source_nominal_methods(ctx, &function) || !source_class_stage_declarations(ctx,&function) || !source_struct_default_functions(ctx, &function) || !source_struct_constructors(ctx, &function) || !source_argument_functions(ctx, &function) || function>ctx->first_closure ||
        ctx->first_closure-function!=ctx->nested_default_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "field initializer function inventory mismatch");
    ctx->next_nested_default=function;
    ctx->closure_limit = ctx->function_count - (ctx->linkage_kind == XR_XIR_PROGRAM);
    ctx->entry_function = ctx->linkage_kind == XR_XIR_PROGRAM ? ctx->function_count - 1 : UINT32_MAX;
    for (uint32_t m = 0; m < count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = m;
        for (SourceName *p = ctx->names[m]; p; p = p->next)
            if (p->kind == SOURCE_IMPORT && !source_import_selectors(ctx,p)) return false;
    }
    return true;
}
static bool source_parameter_promise(SourceContext *ctx, uint32_t function, uint32_t parameter) {
    SourceFunction *body = &ctx->bodies[function];
    SourceNode *node = body->node;
    if (parameter >= ctx->functions[function].parameter_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "callable promise parameter is missing");
    const XrXirTypeNode *found = xr_xir_callable_signature(&ctx->types, body->parameters[parameter]);
    if (!found || (found->flags & XR_XIR_CALLABLE_NO_SUSPEND))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "callable promise target is invalid or duplicated");
    XrXirTypeNode qualified = *found;
    qualified.flags |= XR_XIR_CALLABLE_NO_SUSPEND;
    if (!source_intern_type(ctx, qualified, &body->parameters[parameter])) return false;
    const XrXirDefaultBinding *binding = NULL;
    if (!source_default_binding_get(ctx, NULL, function, parameter, &binding)) return false;
    if (binding) ctx->functions[binding->function].result = body->parameters[parameter];
    ctx->function = function; ctx->module = body->module;
    return source_query_parameters(ctx, body->declaration);
}
#include "xxir_source_hashable.inc.c"
#include "xxir_source_implements.inc.c"
static bool finish_body(SourceContext *ctx) {
    XrXirFunction *function = &ctx->functions[ctx->function];
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!ctx->returned) {
        if (!(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR) &&
            function->result != XR_XIR_UNIT) return source_fail(ctx, body->node, XR_XIR_BAD_TYPE, "value function requires a return");
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_RETURN, XR_XIR_UNIT, {0, 0}, {0, 0}, 0, {0}}, NULL)) return false;
    }
    return source_region_emit(ctx,function,NULL);
}
typedef struct SourceCapture {
    struct SourceCapture *next;
    SourceName *source;
    uint32_t index;
} SourceCapture;
typedef struct SourceCaptureScan {
    SourceContext *ctx;
    SourceName *bound;
    SourceCapture *captures;
    uint32_t count, depth;
    /* A nested function declaration is its own root: its name is bound inside the
     * body, and `self_used` records whether the body refers to it. */
    SourceNode *root;
    SourceName *self;
    bool self_used;
    bool (*free_name)(void *, const char *);
    void *free_name_owner;
} SourceCaptureScan;
static bool capture_bind(SourceCaptureScan *scan, const char *name, SourceNode *node) {
    SourceName *binding = source_alloc(scan->ctx, 1, sizeof(*binding));
    if (!binding) return false;
    binding->name = name; binding->node = node; binding->next = scan->bound; scan->bound = binding;
    return true;
}
static bool capture_name(SourceCaptureScan *scan, const char *name, SourceNode *node) {
    SourceContext *ctx = scan->ctx;
    SourceName *bound = find_name(ctx, scan->bound, name);
    if (bound) {
        if (bound == scan->self) scan->self_used = true;
        return true;
    }
    if (scan->free_name) return scan->free_name(scan->free_name_owner, name);
    SourceName *source = visible_name(ctx, name);
    if (source && source->kind == SOURCE_PENDING)
        return source_fail(ctx, node, XR_XIR_BAD_VALUE, "nested function is used before its declaration completes");
    if (!source_local_name(source)) return ctx->diagnostic.status == XR_XIR_OK;
    for (SourceCapture *p = scan->captures; p; p = p->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (p->source == source) return true;
    }
    SourceCapture *capture = source_alloc(ctx, 1, sizeof(*capture));
    if (!capture) return false;
    *capture = (SourceCapture) {scan->captures, source,
        source->kind == SOURCE_UNIT_LOCAL ? UINT32_MAX : scan->count++}; scan->captures = capture;
    return true;
}
static bool capture_scan(SourceNode *node, void *pointer);
static bool capture_scope(SourceCaptureScan *scan, SourceNode *node) {
    SourceName *saved = scan->bound;
    bool ok = capture_scan(node, scan); scan->bound = saved; return ok;
}
static bool capture_pattern(SourceCaptureScan *scan, SourceNode *node, uint32_t depth) {
    if (depth>=128) return source_fail(scan->ctx,node,XR_XIR_BUDGET,"pattern capture depth exhausted");
    if (!node || !((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (source_form(scan->ctx, node)==AST_PATTERN_MULTI) {
        if (source_pattern_multi_form(scan->ctx, node).count<=0) return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"empty multi-pattern");
        return capture_pattern(scan,source_pattern_multi_form(scan->ctx, node).patterns[0],depth+1);
    }
    if (source_pattern_binding(scan->ctx, node)) return capture_bind(scan,source_variable_form(scan->ctx, source_pattern_literal_form(scan->ctx, node).value).name,node);
    if (source_form(scan->ctx, node)==AST_PATTERN_TUPLE) {
        int count=source_pattern_tuple_form(scan->ctx, node).count;
        SourceNode **patterns=source_pattern_tuple_form(scan->ctx, node).patterns;
        if (count<0 || (count && !patterns))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"product capture patterns are missing");
        for (int i=0;i<count;++i)
            if (!capture_pattern(scan,patterns[i],depth+1)) return false;
    }
    if (source_form(scan->ctx, node)==AST_PATTERN_ARRAY) {
        SourcePatternArrayForm array = source_pattern_array_form(scan->ctx, node);
        if (array.count<0 || (array.count && !array.patterns))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"Array capture patterns are missing");
        for (int i=0;i<array.count;++i)
            if (!capture_pattern(scan,array.patterns[i],depth+1)) return false;
        if (array.rest_binding && !capture_bind(scan,array.rest_name,array.rest_binding)) return false;
    }
    if (source_form(scan->ctx, node)==AST_PATTERN_ADT) {
        for (int i=0;i<source_pattern_adt_form(scan->ctx, node).count;++i)
            if (!capture_pattern(scan,source_pattern_adt_form(scan->ctx, node).patterns[i],depth+1)) return false;
    }
    return true;
}
static bool capture_children(SourceCaptureScan *scan, SourceNode *node) {
    switch (source_form(scan->ctx, node)) {
    case AST_COPY_EXPR: return capture_scan(source_unary_form(scan->ctx, node).operand,scan);
    case AST_MOVE_EXPR: return capture_scan(source_move_expr_form(scan->ctx, node).expr,scan);
    case AST_MATCH_EXPR: {
        if (!capture_scan(source_match_expr_form(scan->ctx, node).expr,scan)) return false;
        SourceName *saved=scan->bound;
        for (int i=0;i<source_match_expr_form(scan->ctx, node).arm_count;++i) {
            SourceMatchArmForm arm = source_match_arm_form(scan->ctx, source_match_expr_form(scan->ctx, node).arms[i]);
            scan->bound=saved;
            if (!capture_pattern(scan,arm.pattern,0) || !capture_scan(arm.guard,scan) || !capture_scan(arm.body,scan)) return false;
        }
        scan->bound=saved; return true;
    }
    case AST_TRY_CATCH: {
        SourceTryCatchForm attempt = source_try_catch_form(scan->ctx, node);
        if (!capture_scope(scan,attempt.try_body)) return false;
        for (int i = 0; i < attempt.catch_count; ++i) {
            SourceCatchClause *clause = attempt.catch_clauses[i]; SourceName *saved = scan->bound;
            if (source_catch_clause_form(scan->ctx, clause).var_name && !capture_bind(scan,source_catch_clause_form(scan->ctx, clause).var_name,node)) return false;
            if (!capture_scope(scan,source_catch_clause_form(scan->ctx, clause).body)) return false;
            scan->bound = saved;
        }
        return true;
    }
    case AST_THIS_EXPR: return capture_name(scan, "this", node);
    case AST_VARIABLE: return capture_name(scan, source_variable_form(scan->ctx, node).name, node);
    case AST_INC: return capture_name(scan, source_inc_form(scan->ctx, node).name, node);
    case AST_DEC: return capture_name(scan, source_inc_form(scan->ctx, node).name, node);
    case AST_ASSIGNMENT:
        if (!capture_name(scan, source_assignment_form(scan->ctx, node).name, node)) return false;
        break;
    case AST_DESTRUCTURE_ASSIGN: {
        const SourceDestructure *pattern=source_destructure_assign_form(scan->ctx, node).pattern;
        if (!pattern || source_destructure_form(scan->ctx, pattern).type!=PATTERN_TUPLE || source_destructure_form(scan->ctx, pattern).as.array.element_count<0 ||
            (source_destructure_form(scan->ctx, pattern).as.array.element_count && !source_destructure_form(scan->ctx, pattern).as.array.elements))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"capture needs a flat Tuple assignment");
        for (int i=0;i<source_destructure_form(scan->ctx, pattern).as.array.element_count;++i) {
            const SourceDestructure *field=source_destructure_form(scan->ctx, pattern).as.array.elements[i];
            if (!source_request_poll(scan->ctx,node)) return false;
            if (!field || (source_destructure_form(scan->ctx, field).type!=PATTERN_IDENTIFIER && source_destructure_form(scan->ctx, field).type!=PATTERN_SKIP) ||
                (source_destructure_form(scan->ctx, field).type==PATTERN_IDENTIFIER && (!source_destructure_form(scan->ctx, field).as.identifier.name || source_destructure_form(scan->ctx, field).as.identifier.type)))
                return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"capture needs assignment names or discards");
            if (source_destructure_form(scan->ctx, field).type==PATTERN_IDENTIFIER && !source_text_same(scan->ctx,node,source_destructure_form(scan->ctx, field).as.identifier.name,"_") &&
                !capture_name(scan,source_destructure_form(scan->ctx, field).as.identifier.name,node)) return false;
        }
        break;
    }
    case AST_COMPOUND_ASSIGNMENT:
        if (!source_compound_assignment_form(scan->ctx, node).object && source_compound_assignment_form(scan->ctx, node).name &&
            !capture_name(scan, source_compound_assignment_form(scan->ctx, node).name, node)) return false;
        break;
    case AST_VAR_DECL: case AST_CONST_DECL:
        return capture_scan(source_var_decl_form(scan->ctx, node).initializer, scan) && capture_bind(scan, source_var_decl_form(scan->ctx, node).name, node);
    case AST_DESTRUCTURE_DECL: {
        SourceDestructurePlan plan={0};
        if (!source_destructure_pattern(scan->ctx,node,&plan) ||
            !capture_scan(source_destructure_decl_form(scan->ctx, node).initializer,scan)) return false;
        for (uint32_t i=0;i<plan.count;++i)
            if (!capture_bind(scan,source_destructure_form(scan->ctx, plan.fields[i].pattern).as.identifier.name,node)) return false;
        return true;
    }
    case AST_BLOCK: {
        SourceName *saved = scan->bound;
        for (int i = 0; i < source_block_form(scan->ctx, node).count; ++i)
            if (!capture_scan(source_block_form(scan->ctx, node).statements[i], scan)) return false;
        scan->bound = saved; return true;
    }
    case AST_FUNCTION_EXPR: case AST_FUNCTION_DECL: {
        SourceName *saved = scan->bound;
        bool declaration = source_form(scan->ctx, node) == AST_FUNCTION_DECL;
        if (declaration) {
            if (!capture_bind(scan, source_function_decl_form(scan->ctx, node).name, node)) return false;
            if (node == scan->root) scan->self = scan->bound;
        }
        for (int i = 0; i < source_function_decl_form(scan->ctx, node).param_count; ++i)
            if (!capture_bind(scan, source_parameter_form(scan->ctx, source_function_decl_form(scan->ctx, node).params[i]).name, node)) return false;
        bool ok = capture_scan(source_function_decl_form(scan->ctx, node).body, scan); scan->bound = saved;
        /* A nested declaration stays visible to the rest of its enclosing block. */
        if (ok && declaration && node != scan->root) ok = capture_bind(scan, source_function_decl_form(scan->ctx, node).name, node);
        return ok;
    }
    case AST_IF_STMT:
        return capture_scan(source_if_stmt_form(scan->ctx, node).condition, scan) && capture_scope(scan, source_if_stmt_form(scan->ctx, node).then_branch) &&
            capture_scope(scan, source_if_stmt_form(scan->ctx, node).else_branch);
    case AST_WHILE_STMT:
        return capture_scan(source_while_stmt_form(scan->ctx, node).condition, scan) && capture_scope(scan, source_while_stmt_form(scan->ctx, node).body);
    case AST_FOR_IN_STMT: {
        SourceForInStmtForm loop = source_for_in_stmt_form(scan->ctx, node);
        if (!capture_scan(loop.collection, scan)) return false;
        SourceName *saved = scan->bound;
        bool ok = (source_text_same(scan->ctx, node, loop.item_name, "_") || capture_bind(scan,loop.item_name,node)) &&
            (!loop.is_keyvalue || source_text_same(scan->ctx, node, loop.value_name, "_") || capture_bind(scan,loop.value_name,node)) &&
            capture_scope(scan,loop.body);
        scan->bound = saved; return ok;
    }
    case AST_FOR_STMT: {
        SourceName *saved = scan->bound;
        SourceForStmtForm loop = source_for_stmt_form(scan->ctx, node);
        bool ok = capture_scan(loop.initializer, scan) && capture_scan(loop.condition, scan) &&
            capture_scope(scan, loop.body) && capture_scope(scan, loop.increment);
        scan->bound = saved; return ok;
    }
    default: break;
    }
    return source_each_child(scan->ctx, node, capture_scan, scan) ||
        source_fail(scan->ctx, node, XR_XIR_BAD_STRUCTURE, "unknown closure syntax");
}
static bool capture_scan(SourceNode *node, void *pointer) {
    SourceCaptureScan *scan = pointer;
    if (!node) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (scan->depth == 128) return source_fail(scan->ctx, node, XR_XIR_BUDGET, "capture scan depth exhausted");
    ++scan->depth;
    bool ok = capture_children(scan, node); --scan->depth; return ok;
}
static bool source_capture_parameters(SourceContext *ctx, SourceNode *node, const SourceCaptureScan *scan) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    body->root_capture_count = scan->count;
    ctx->identities[ctx->function].capture_count = scan->count;
    body->root_captures = scan->count ? source_alloc(ctx,scan->count,sizeof(*body->root_captures)) : NULL;
    body->root_capture_names = scan->count ? source_alloc(ctx,scan->count,sizeof(*body->root_capture_names)) : NULL;
    if (scan->count && (!body->root_captures || !body->root_capture_names)) return false;
    for (SourceCapture *p = scan->captures; p; p = p->next) {
        SourceName *symbol = add_name(ctx, &ctx->locals, p->source->name, node);
        if (!symbol) return false;
        symbol->kind = p->source->kind; symbol->index = p->index; symbol->type = p->source->type;
        symbol->mutable = p->source->mutable; symbol->inferred = p->source->inferred;
        symbol->direct_borrowed = p->source->direct_borrowed;
        symbol->declared_const = p->source->declared_const;
        if (symbol->declared_const)
            symbol->const_origin = p->source->const_origin ? p->source->const_origin : p->source;
        symbol->declaration = p->source->declaration;
        if (symbol->kind == SOURCE_UNIT_LOCAL) {
            if(!source_hir_value_declared(ctx,node,symbol,(SourceValue){.id=UINT32_MAX,.type=XR_XIR_UNIT,.place={0}}))return false;
            continue;
        }
        body->root_capture_names[p->index] = p->source->name;
        body->root_captures[p->index] = p->source->inferred && !p->source->construction;
        XrXirType type = symbol->type;
        if (symbol->mutable && !symbol->direct_borrowed && !source_cell_type(ctx, type, &type)) return false;
        body->parameters[p->index] = type;
        XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
        XrXirTypedBindingAction action;
        if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_CAPTURE,(SourceValue){.id=p->index,.type=type,.place={0}},&action))return false;
        SourceValue parameter={.id=p->index,.type=action.physical,.place={0}};
        if(!source_hir_binding_emitted(ctx,&action,&parameter,body->count))return false;
        XrXirStatus inherited=xr_xir_typed_body_binding_capture_function(ctx->typed_body,binding,
            p->source->typed_binding,action.use,ctx->request);
        if(inherited!=XR_XIR_OK)return source_fail(ctx,node,inherited,"captured declaration binding receive failed");
    }
    return true;
}
#include "xxir_source_closure_parameters.inc.c"
/* Inside its own body a nested declaration is the closure value rebuilt from the
 * body's captures, so recursion needs no extra capture and no cell. */
static bool source_closure_self(SourceContext *ctx, SourceNode *node, const SourceCaptureScan *scan,
    uint32_t index, uint32_t target, XrXirType type) {
    SourceFunction *body = &ctx->bodies[index];
    for (const SourceCapture *p = scan->captures; p; p = p->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (p->source->construction)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "recursive nested function cannot capture a constructor value");
    }
    SourceValue *captures = scan->count ? source_alloc(ctx, scan->count, sizeof(*captures)) : NULL;
    uint32_t count = ctx->generics[index].parameter_count;
    XrXirType *types = count ? source_alloc(ctx, count, sizeof(*types)) : NULL;
    SourceName *symbol = source_alloc(ctx, 1, sizeof(*symbol));
    if ((scan->count && !captures) || (count && !types) || !symbol) return false;
    for (uint32_t i = 0; i < scan->count; ++i) captures[i] = (SourceValue) {.id=i, .type=body->parameters[i],.place={0}};
    for (uint32_t i = 0; i < count; ++i) types[i] = (XrXirType) (XR_XIR_TYPE_PARAMETER_BASE + i);
    XrXirInstruction op = {XR_XIR_FUNCTION_REF, type, {0}, {0}, target, {0}};
    SourceValue self;
    if (!source_type_arguments(ctx, node, types, count, &op) || !source_recipe_group(ctx, op, captures, scan->count, &self)||
        !source_hir_function_reference(ctx,node,target,self))return false;
    *symbol = (SourceName){.next=ctx->locals,.name=scan->self->name,.imported=NULL,.node=node,.kind=SOURCE_LOCAL,
            .index=self.id,.module=ctx->module,.type=type,.mutable=false,
            .construction=false,.declaration=body->declaration,.inferred=false,.checked_library=false};
    ctx->locals = symbol;
    return source_hir_value_declared(ctx,node,symbol,self)&&source_hir_declared_function(ctx,node,symbol,self);
}
#include "xxir_source_generator_closure.inc.c"
static bool source_closure(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    const XrXirTypeNode *context = expected.present ? xr_xir_callable_signature(&ctx->types, expected.type) : NULL;
    if (expected.present && !context)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"expression cannot satisfy its declared type");
    if (context && (context->flags & XR_XIR_CALLABLE_C_ABI))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "CFn requires a module-level noncapturing function declaration");
    /* The node pool can grow while parameter annotations and the body are built.
     * Callable parameter storage is source-arena owned and does not relocate. */
    XrXirTypeNode context_copy = {0};
    if (context) { context_copy = *context; context = &context_copy; }
    bool no_suspend = context && (context->flags & XR_XIR_CALLABLE_NO_SUSPEND);
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (decl.is_extern || decl.attr_count || decl.type_param_count ||
        decl.borrow_origin_count || !decl.body || decl.param_count < 0 || decl.param_count > 65536)
        return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE,
            decl.type_param_count ? "generic anonymous function syntax" : "this anonymous function syntax");
    if (context) {
        if (source_form(ctx, node)!=AST_FUNCTION_DECL && (context->flags & XR_XIR_CALLABLE_REST))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"an ordinary closure cannot satisfy a rest function type");
        if (context->parameter_count != (uint32_t) decl.param_count)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "closure arity differs from its callable context");
        for (uint32_t p = 0; p < context->parameter_count; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (context->parameters[p].mode != XR_PARAM_READ && context->parameters[p].mode != XR_PARAM_REF &&
                context->parameters[p].mode!=XR_PARAM_MOVE)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "closure context requires an unsupported parameter mode");
        }
    }
    SourceCaptureScan scan = {.ctx=ctx,.root=node};
    if(node==ctx->recursive_initializer) {
        if(!capture_bind(&scan,ctx->recursive_name,node))return false;
        scan.self=scan.bound;
    }
    if (!capture_scan(node, &scan)) return false;
    if (scan.count > 65536 - (uint32_t) decl.param_count || ctx->next_closure >= ctx->closure_limit)
        return source_fail(ctx, node, XR_XIR_BUDGET, "closure parameter or declaration budget exhausted");
    uint32_t outer = ctx->function, index = ctx->next_closure++;
    SourceFunction *body = &ctx->bodies[index];
    body->node = node; body->type_owner = ctx->bodies[outer].type_owner; body->module = ctx->module;
    body->generic_owner = ctx->bodies[outer].generic_owner;
    body->type_parameters = ctx->bodies[outer].type_parameters;
    body->type_parameter_count = ctx->bodies[outer].type_parameter_count;
    body->infer_result = source_form(ctx, node) == AST_FUNCTION_EXPR && !decl.return_type && (!context || expected.infer_result);
    ctx->generics[index].parameter_count = ctx->generics[outer].parameter_count;
    ctx->generics[index].constraints = ctx->generics[outer].constraints;
    ctx->generics[index].parameter_kinds = ctx->generics[outer].parameter_kinds;
    char *name = source_alloc(ctx, 32, sizeof(*name));
    uint32_t parameter_count = scan.count + (uint32_t)decl.param_count;
    body->parameters = parameter_count ? source_alloc(ctx,parameter_count,sizeof(*body->parameters)) : NULL;
    XrXirCallableParameter *parameters = decl.param_count ? source_alloc(ctx, (uint32_t) decl.param_count, sizeof(*parameters)) : NULL;
    SourceValue *captures = source_alloc(ctx, scan.count, sizeof(*captures));
    if (!name || (parameter_count && !body->parameters) || (decl.param_count && !parameters) || !captures) return false;
    if (source_format(ctx, name, 32, "$closure%u", index) != XR_DIAG_OK)
        return source_fail(ctx, node, XR_XIR_BUDGET, "closure name formatting exhausted");
    SourceName declaration = {0};
    declaration.name = source_form(ctx, node)==AST_FUNCTION_DECL?source_owned_text(ctx,decl.name):name;
    declaration.node = node;
    if(!declaration.name)return false;
    if (!source_query_declare(ctx, &declaration, XR_XIR_SOURCE_FUNCTION, ctx->bodies[outer].declaration,
        source_query_range(ctx, node, source_form(ctx, node)==AST_FUNCTION_DECL?decl.name:NULL))) return false;
    body->declaration = declaration.declaration;
    if (!source_query_syntax_role(ctx, body->declaration,
        source_form(ctx, node)==AST_FUNCTION_DECL?XR_XIR_SOURCE_SYNTAX_NAME:XR_XIR_SOURCE_SYNTAX_CLOSURE,0)) return false;
    /* An unnamed body carries an explicit internal upper bound, not a proof
     * of its source-level callable error contract. */
    ctx->functions[index] = (XrXirFunction) {name, (uint32_t) source_text_size(ctx, name), body->parameters,
        scan.count + (uint32_t) decl.param_count, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0,
        source_form(ctx, node) == AST_FUNCTION_DECL ? XR_XIR_NEVER : XR_XIR_ERROR,0,NULL,0,NULL};
    ctx->identities[index].module = ctx->module;
    ctx->identities[index].capture_owner = outer + 1;
    ctx->identities[index].nominal_owner = ctx->identities[outer].nominal_owner;
    ctx->identities[index].method_kind = ctx->identities[index].nominal_owner ? XR_XIR_MEMBER_HELPER : XR_XIR_NON_MEMBER;
    ctx->identities[index].promises = no_suspend ? XR_XIR_FUNCTION_NO_SUSPEND : 0;
    SourceName *locals = ctx->locals, *scope = ctx->scope;
    SourceLoop *loop = ctx->loop; bool returned = ctx->returned;
    SourceFact *facts = ctx->facts;SourceEpoch *epochs=ctx->epochs; uint32_t alternatives = ctx->flow_alternatives;
    ctx->function = index; ctx->locals = ctx->scope = NULL; ctx->loop = NULL; ctx->returned = false;
    ctx->facts = NULL;ctx->epochs=NULL; ctx->flow_alternatives = 0;
    XrXirType type = XR_XIR_UNIT;
    bool ok = closure_parameters(ctx, node, &scan, parameters, context);
    if (ok && decl.throws_clause.syntax != XR_THROWS_OMITTED)
        ok = source_error_clause_type(ctx, node, &decl.throws_clause, &ctx->functions[index].error_type);
    else if (ok && source_form(ctx, node) == AST_FUNCTION_EXPR) {
        body->infer_errors = context == NULL;
        ctx->functions[index].error_type = context ? context->element : XR_XIR_NEVER;
    }
    if (ok) {
        if (decl.return_type) ok = source_type(ctx, decl.return_type, &ctx->functions[index].result);
        else if (context && !expected.infer_result) ctx->functions[index].result = context->result;
    }
    /* A declaration states its result, so its signature is known before the body
     * and the body can name the function it belongs to. */
    uint32_t factory=index;
    if(ok) ok=source_generator_declaration(ctx,node,index,&ctx->identities[index],scan.count);
    if(ok && (ctx->identities[index].promises & XR_XIR_FUNCTION_GENERATOR)) {
        ctx->identities[index].promises&=~XR_XIR_FUNCTION_NO_SUSPEND;
        ok=source_generator_closure_factory(ctx,node,index,no_suspend,&factory);
    }
    if(ok&&source_form(ctx, node)==AST_FUNCTION_DECL)ok=source_nested_argument_functions(ctx,factory);
    bool nested_function = source_form(ctx, node) == AST_FUNCTION_DECL;
    if (ok && (nested_function || scan.self_used)) {
        ok = source_signature(ctx, parameters, (uint32_t) decl.param_count, ctx->functions[factory].result,
            ctx->functions[factory].error_type, &type);
        if(ok&&(ctx->identities[factory].promises&XR_XIR_FUNCTION_REST))ok=source_signature_rest(ctx,&type);
        if (ok && scan.self_used) ok = source_closure_self(ctx, node, &scan, index, factory, type);
    }
    ok = ok &&
        statement(ctx, decl.body, false) && finish_body(ctx) &&
        (nested_function || source_signature(ctx, parameters, (uint32_t) decl.param_count, ctx->functions[factory].result,
            ctx->functions[factory].error_type, &type));
    if(ok&&(ctx->identities[factory].promises&XR_XIR_FUNCTION_REST))ok=source_signature_rest(ctx,&type);
    if (ok) ok = source_authentic_reference_context(ctx, context, no_suspend, &type);
    body=&ctx->bodies[index];
    if (ok) {
        XrXirSourceType *query_parameters = decl.param_count ? source_alloc(ctx, (size_t) decl.param_count, sizeof(*query_parameters)) : NULL;
        ok = !decl.param_count || query_parameters;
        for (int i = 0; ok && i < decl.param_count; ++i) {
            ok = ((ctx)->diagnostic.status == XR_XIR_OK);
            XrXirType shown = parameters[i].type;
            if (parameters[i].mode == XR_PARAM_REF) shown = xr_xir_cell_element(&ctx->types, shown);
            query_parameters[i] = source_query_type(ctx, shown);
        }
        XrXirSourceDeclaration *query_declaration = (XrXirSourceDeclaration *) &ctx->query.declarations[body->declaration - 1];
        query_declaration->type = source_query_type(ctx, ctx->functions[factory].result);
        query_declaration->parameters = query_parameters; query_declaration->parameter_count = (uint32_t) decl.param_count;
        query_declaration->flags=ctx->identities[index].promises&XR_XIR_FUNCTION_REST?XR_XIR_SOURCE_DECL_REST:0;
        query_declaration->generic_parent = body->generic_owner;
        query_declaration->generic_parent_count = body->type_parameter_count;
        query_declaration->generic_parameter_count = body->type_parameter_count;
        query_declaration->generic_constraints = ctx->generics[index].constraints;
        query_declaration->type_parameter_kinds = ctx->generics[index].parameter_kinds;
    }
    ctx->function = outer; ctx->locals = locals; ctx->scope = scope; ctx->loop = loop; ctx->returned = returned;
    ctx->facts = facts;ctx->epochs=epochs; ctx->flow_alternatives = alternatives;
    if (!ok) return false;
    for (SourceCapture *p = scan.captures; p; p = p->next) {
        if (p->source->kind == SOURCE_UNIT_LOCAL) continue;
        XrXirType capture_type = p->source->type;
        if (p->source->mutable && !p->source->direct_borrowed && !source_cell_type(ctx, capture_type, &capture_type)) return false;
        if (p->source->construction) {
            if (xr_xir_type_is_class(&ctx->types,p->source->type)) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"class this cannot be captured during construction");
            if (!source_constructor_value(ctx, &captures[p->index])) return false;
        } else captures[p->index] = (SourceValue) {.id=p->source->index, .type=capture_type,.place={0}};
    }
    XrXirInstruction op = {XR_XIR_FUNCTION_REF, type, {0}, {0}, factory, {0}};
    uint32_t count = ctx->generics[index].parameter_count;
    XrXirType *types = count ? source_alloc(ctx, count, sizeof(*types)) : NULL;
    if (count && !types) return false;
    for (uint32_t i = 0; i < count; ++i) types[i] = (XrXirType) (XR_XIR_TYPE_PARAMETER_BASE + i);
    return source_type_arguments(ctx, node, types, count, &op) && source_recipe_group(ctx, op, captures, scan.count, value)&&
        source_hir_function_reference(ctx,node,factory,*value);
}
#include "xxir_source_array_recipes.inc.c"
#include "xxir_source_pattern_array_tail.inc.c"
#include "xxir_source_string_owned.inc.c"
#include "xxir_source_string_runes.inc.c"
#include "xxir_source_text_helper.inc.c"
#include "xxir_source_string_pattern.inc.c"
#include "xxir_source_decimal.inc.c"
#include "xxir_source_hash_foreach.inc.c"
#include "xxir_source_set_construct.inc.c"
#include "xxir_source_core_throws.inc.c"
#include "xxir_source_comptime_expression.inc.c"
#include "xxir_source_json_record_reader.inc.c"
#include "xxir_source_task_scope.inc.c"
#include "xxir_source_task_timeout.inc.c"
#include "xxir_source_select.inc.c"
#include "xxir_source_materialization_finish.inc.c"
#include "xxir_source_instance_writer.inc.c"
/* Preparing another generated body is a synchronous scope switch. Shared tables
 * may grow, so only function identities survive this call in its consumers. */
static bool source_initialization_prepare(SourceContext *ctx,uint32_t function) {
    if (function>=ctx->function_count || !ctx->bodies[function].infer_initializer)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"generated initialization declaration is missing");
    if (ctx->bodies[function].initializer_state>=SOURCE_INITIALIZER_PREPARED) return true;
    if (ctx->bodies[function].initializer_state==SOURCE_INITIALIZER_PREPARING)
        return source_fail(ctx,ctx->bodies[function].node,XR_XIR_BAD_TYPE,
            "initialization error contract is not ready for this callable");
    SourceEmissionScope saved=source_emission_scope(ctx);
    XrXirSourceDebugPoint debug_point=ctx->debug_point;
    uint32_t debug_function=ctx->debug_function;
    bool debug_entry=ctx->debug_entry,debug_jump_entry=ctx->debug_jump_entry,ok=false;
    ctx->function=function;ctx->module=ctx->bodies[function].module;ctx->depth=0;
    ctx->locals=ctx->scope=NULL;ctx->facts=NULL;ctx->epochs=NULL;ctx->flow_alternatives=0;
    ctx->loop=NULL;ctx->returned=false;ctx->active_expression=NULL;ctx->effect_argument=NULL;
    ctx->type_scope=(SourceTypeScope){0};ctx->debug_function=UINT32_MAX;
    ctx->debug_entry=ctx->debug_jump_entry=false;
    ctx->bodies[function].initializer_state=SOURCE_INITIALIZER_PREPARING;
    ctx->bodies[function].initializer_seed=XR_XIR_NEVER;
    if (!source_request_poll(ctx,ctx->bodies[function].node)) goto done;
    SourceNode *node=ctx->bodies[function].node;
    if (node && (source_form(ctx, node)==AST_STRUCT_DECL || source_form(ctx, node)==AST_CLASS_DECL)) {
        if (!source_struct_constructor_body(ctx)) goto done;
    } else if (node && (ctx->bodies[function].default_expression || source_form(ctx, node)==AST_FIELD_DECL)) {
        SourceValue value;XrXirType result=ctx->functions[function].result;
        SourceNode *expression=ctx->bodies[function].default_expression ? ctx->bodies[function].default_expression :
            source_field_decl_form(ctx, node).initializer;
        if (!source_plan_expression(ctx,expression,(SourceExpectedType){result!=XR_XIR_UNIT,result,false,false},&value) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{value.id,0},{0},0,{0}},NULL)) goto done;
        ctx->returned=true;
    } else {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"generated initialization body is missing");goto done;
    }
    if (!finish_body(ctx)) goto done;
    ctx->bodies[function].initializer_state=SOURCE_INITIALIZER_PREPARED;ok=true;
done:
    source_emission_restore(ctx,&saved);ctx->debug_point=debug_point;ctx->debug_function=debug_function;
    ctx->debug_entry=debug_entry;ctx->debug_jump_entry=debug_jump_entry;return ok;
}
static bool source_json_parse_readers(SourceContext *ctx) {
    if (!ctx->json_parse_module) return true;
    uint32_t owner = ctx->json_parse_module - 1;
    SourceName *wrapper = find_name(ctx, ctx->names[owner], "jsonParseScalarDocument");
    SourceName *integer = find_name(ctx, ctx->names[owner], "jsonParseIntegerDocument");
    SourceName *floating = find_name(ctx, ctx->names[owner], "jsonParseFloatDocument");
    SourceName *boolean = find_name(ctx, ctx->names[owner], "jsonParseBoolDocument");
    SourceName *string_reader = find_name(ctx, ctx->names[owner], "jsonParseStringDocument");
    static const char *const special_readers[] = {
#define XR_XIR_JSON_SPECIAL_READER(name, container, element, declaration) [XR_XIR_JSON_SPECIAL_READER_##name] = declaration,
        XR_XIR_JSON_SPECIAL_READERS(XR_XIR_JSON_SPECIAL_READER)
#undef XR_XIR_JSON_SPECIAL_READER
    };
    if (!wrapper || wrapper->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, wrapper) ||
        !integer || integer->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, integer) ||
        !floating || floating->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, floating) ||
        !boolean || boolean->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, boolean) ||
        !string_reader || string_reader->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, string_reader) ||
        !ctx->json_types_module)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its declared readers");
    SourceName *policy = find_name(ctx, ctx->names[ctx->json_types_module - 1], "UnknownFields");
    SourceName *error = find_name(ctx, ctx->names[ctx->json_types_module - 1], "ParseError");
    const XrXirFunction *function = &ctx->functions[wrapper->index];
    const XrXirGeneric *generic = &ctx->generics[wrapper->index];
    if (!policy || !error || function->parameter_count != 2 || !function->parameters ||
        function->parameters[0] != XR_XIR_STRING || function->parameters[1] != policy->type ||
        function->error_type != error->type || function->result != (XrXirType)XR_XIR_TYPE_PARAMETER_BASE ||
        function->consume_parameter_count || generic->parameter_count != 1 || !generic->constraints ||
        xr_xir_binder_kind(generic, 0) != XR_XIR_BINDER_TYPE ||
        generic->constraints[0].markers != XR_XIR_CONSTRAINT_JSON_DECODABLE ||
        generic->constraints[0].interface_count)
        return source_fail(ctx, wrapper->node, XR_XIR_BAD_TYPE, "JSON.parse requires its declared generic signature");
    ctx->json_parse = (XrXirJsonCodecSite){.caller=wrapper->index,.instruction=UINT32_MAX,
        .integer_reader=integer->index,.float_reader=floating->index,.bool_reader=boolean->index,
        .string_reader=string_reader->index};
    for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i) {
        SourceName *reader = find_name(ctx, ctx->names[owner], special_readers[i]);
        if (!reader) continue;
        if (reader->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, reader))
            return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its declared specialized readers");
        ctx->json_parse.special_readers[i] = reader->index + 1;
    }
    if (source_owned_checked(&ctx->graph->specs[owner])) {
        for (const SourceLibraryUnit *unit = ctx->library_units; unit; unit = unit->next) {
            if (!source_request_poll(ctx, NULL)) return false;
            if (unit->has_json_parse && unit->json_parse.caller == wrapper->index &&
                unit->json_parse.integer_reader == integer->index &&
                unit->json_parse.float_reader == floating->index &&
                unit->json_parse.bool_reader == boolean->index &&
                unit->json_parse.string_reader == string_reader->index &&
                !memcmp(unit->json_parse.special_readers, ctx->json_parse.special_readers,
                    sizeof(ctx->json_parse.special_readers))) return true;
        }
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "checked JSON scalar reader has no verified selection");
    }
    SourceNode *declaration = ctx->bodies[wrapper->index].node;
    if (!declaration || declaration != wrapper->node || source_form(ctx, declaration) != AST_FUNCTION_DECL)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON scalar reader declaration is missing");
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, declaration);
    if (decl.param_count != 2 || !decl.params || !decl.params[0] || !decl.params[1] ||
        source_parameter_form(ctx, decl.params[0]).passing_mode != XR_PARAM_READ || source_parameter_form(ctx, decl.params[1]).passing_mode != XR_PARAM_READ ||
        !source_text_same(ctx, declaration, source_parameter_form(ctx, decl.params[0]).name, "text") ||
        !source_text_same(ctx, declaration, source_parameter_form(ctx, decl.params[1]).name, "unknown") ||
        source_parameter_form(ctx, decl.params[0]).default_value || !decl.body || source_form(ctx, decl.body) != AST_BLOCK ||
        source_block_form(ctx, decl.body).count != 1 || !source_block_form(ctx, decl.body).statements)
        return source_fail(ctx, declaration, XR_XIR_BAD_TYPE, "invalid JSON scalar reader declaration");
    SourceNode *choice = source_parameter_form(ctx, decl.params[1]).default_value;
    SourceNode *kind = choice && source_form(ctx, choice) == AST_MEMBER_ACCESS ? source_member_access_form(ctx, choice).object : NULL;
    SourceNode *space = kind && source_form(ctx, kind) == AST_MEMBER_ACCESS ? source_member_access_form(ctx, kind).object : NULL;
    if (!space || source_form(ctx, space) != AST_VARIABLE || !source_text_same(ctx, choice, source_member_access_form(ctx, choice).name, "Reject") ||
        !source_text_same(ctx, kind, source_member_access_form(ctx, kind).name, "UnknownFields") ||
        !source_text_same(ctx, space, source_variable_form(ctx, space).name, "JSON"))
        return source_fail(ctx, declaration, XR_XIR_BAD_TYPE, "JSON.parse requires the Reject policy default");
    SourceNode *ret = source_block_form(ctx, decl.body).statements[0];
    SourceNode *site = ret && source_form(ctx, ret) == AST_RETURN_STMT && source_return_stmt_form(ctx, ret).value_count == 1 &&
        source_return_stmt_form(ctx, ret).values ? source_return_stmt_form(ctx, ret).values[0] : NULL;
    SourceCallExprForm read = {0}, *call = NULL;
    if (site && source_form(ctx, site) == AST_CALL_EXPR) { read = source_call_expr_form(ctx, site); call = &read; }
    if (!call || !call->callee || source_form(ctx, call->callee) != AST_VARIABLE || call->type_arg_count != 1 ||
        !call->type_args || !call->type_args[0] || (call->arg_count != 1 && call->arg_count != 2) || !call->arguments ||
        !call->arguments[0] || source_form(ctx, call->arguments[0]) != AST_VARIABLE ||
        (call->arg_labels && call->arg_labels[0].name) ||
        (call->arg_accesses && call->arg_accesses[0] != XR_CALL_ARG_PLAIN) ||
        !source_text_same(ctx, site, source_variable_form(ctx, call->callee).name, "__jsonReadScalar") ||
        !source_text_same(ctx, site, source_variable_form(ctx, call->arguments[0]).name, "text"))
        return source_fail(ctx, declaration, XR_XIR_BAD_TYPE, "JSON scalar reader requires its typed selection");
    if (call->arg_count == 2 && (!call->arguments[1] || source_form(ctx, call->arguments[1]) != AST_VARIABLE ||
            (call->arg_labels && call->arg_labels[1].name) ||
            (call->arg_accesses && call->arg_accesses[1] != XR_CALL_ARG_PLAIN) ||
            !source_text_same(ctx, site, source_variable_form(ctx, call->arguments[1]).name, "unknown")))
        return source_fail(ctx, declaration, XR_XIR_BAD_TYPE, "JSON reader requires its typed policy operand");
    ctx->json_parse_call = site;
    return true;
}
static bool build_bodies(SourceContext *ctx) {
    if (!source_json_parse_readers(ctx)) return false;
    uint32_t count = (uint32_t) ctx->graph->spec_count;
    for (int t = 0; t < ctx->graph->topo_count; ++t) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = (uint32_t) ctx->graph->topo_order[t]; ctx->function = ctx->module;
        ctx->locals = ctx->scope = NULL; ctx->returned = false; ctx->facts = NULL;ctx->epochs=NULL; ctx->flow_alternatives = 0;
        SourceNode *ast = source_module_root(ctx, ctx->module);
        if(source_owned_checked(&ctx->graph->specs[ctx->module]))continue;
        for (int i = 0; i < source_program_form(ctx, ast).count; ++i) if (!statement(ctx, source_program_form(ctx, ast).statements[i], true)) return false;
        if (!finish_body(ctx)) return false;
    }
    for (uint32_t f = count; f < ctx->first_closure; ++f) {
        if (!source_request_poll(ctx, ctx->bodies[f].node)) return false;
        if(ctx->bodies[f].checked_library)continue;
        if (ctx->bodies[f].infer_initializer) {
            if (!source_initialization_prepare(ctx,f)) return false;
            continue;
        }
        ctx->function = f; ctx->module = ctx->bodies[f].module; ctx->returned = false;
        ctx->locals = ctx->scope = NULL; ctx->facts = NULL;ctx->epochs=NULL; ctx->flow_alternatives = 0;
        if (source_form(ctx, ctx->bodies[f].node) == AST_METHOD_DECL) {
            if (!(source_method_decl_form(ctx, ctx->bodies[f].node).is_constructor ? source_constructor_body(ctx) : source_method_body(ctx)) || !finish_body(ctx)) return false;
            continue;
        }
        SourceFunctionDeclForm decl = source_function_decl_form(ctx, ctx->bodies[f].node);
        if (decl.is_extern) continue;
        for (int i = 0; i < decl.param_count; ++i) {
            SourceName *symbol = source_parameter_name(ctx,ctx->bodies[f].node,decl.params[i],ctx->bodies[f].parameter_scope);
            if (!symbol) return false;
            symbol->kind = SOURCE_LOCAL; symbol->index = (uint32_t) i; symbol->type = ctx->bodies[f].parameters[i];
            SourceParameter *param = decl.params[i];symbol->declared_mode=source_parameter_form(ctx, param).passing_mode;
            if(source_parameter_form(ctx, param).passing_mode==XR_PARAM_MOVE)symbol->mutable=true;
            if (source_parameter_form(ctx, param).passing_mode == XR_PARAM_REF) {
                symbol->type = xr_xir_cell_element(&ctx->types, symbol->type);
                symbol->mutable = true;
            }
            XrXirSourceRange range = {ctx->module, source_parameter_form(ctx, param).line, source_parameter_form(ctx, param).column, source_parameter_form(ctx, param).line, 0};
            if (source_parameter_form(ctx, param).column > 0 && source_text_size(ctx, source_parameter_form(ctx, param).name) <= (size_t) (INT_MAX - source_parameter_form(ctx, param).column))
                range.end_column = source_parameter_form(ctx, param).column + (int) source_text_size(ctx, source_parameter_form(ctx, param).name);
            if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_PARAMETER, ctx->bodies[f].declaration, range) ||
                !source_query_mode(ctx, symbol->declaration, source_parameter_form(ctx, param).passing_mode, source_parameter_form(ctx, param).mode_span)) return false;
            if(!source_hir_parameter_declared(ctx,symbol))return false;
            source_query_binding_type(ctx, symbol);
        }
        if (ctx->core_factory && f == 1) {
            if (!source_recipe_record(ctx, (XrXirInstruction){XR_XIR_ASSERT_CONDITION,
                    XR_XIR_UNIT,{0,1},{0},0,{0}}, NULL) || !finish_body(ctx)) return false;
        } else if (ctx->core_factory && f >= 2 && f <= 4) {
            if (!source_core_expect_body(ctx,f) || !finish_body(ctx)) return false;
        } else if (!statement(ctx, decl.body, false) || !finish_body(ctx)) return false;
    }
    if(ctx->next_nested_default!=ctx->first_closure)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"nested default declaration was not checked");
    if (ctx->next_closure != ctx->closure_limit)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"closure declaration was not checked");
    if (ctx->linkage_kind == XR_XIR_LIBRARY) return true;
    ctx->function = ctx->entry_function; ctx->module = (uint32_t) ctx->graph->entry_index;
    ctx->locals=ctx->scope=NULL;ctx->loop=NULL;ctx->facts=NULL;ctx->epochs=NULL;
    ctx->flow_alternatives=0;ctx->returned=false;
    ctx->bodies[ctx->function].module = ctx->module;
    ctx->identities[ctx->function].module = ctx->module;
    ctx->functions[ctx->function] = (XrXirFunction) {"$entry", 6, NULL, 0, XR_XIR_I64,
        NULL, 0, NULL, 0, NULL, 0, XR_XIR_NEVER,0,NULL,0,NULL};
    SourceValue value={0};
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&value))return false;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{value.id,0},{0},0,{0}},NULL))return false;
    ctx->returned = true;
    return finish_body(ctx);
}
static bool source_query_modules(SourceContext *ctx) {
    uint32_t count = (uint32_t) ctx->graph->spec_count;
    XrXirSourceQueryModule *modules = source_alloc(ctx, count, sizeof(*modules));
    if (count && !modules) return false;
    ctx->query.modules = modules; ctx->query.module_count = count;
    ctx->query_module_capacity = count;
    for (uint32_t i = 0; i < count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrModuleSpec *module = &ctx->graph->specs[i];
        modules[i] = (XrXirSourceQueryModule) {module->canonical, module->source_path, module->source_content_fingerprint};
    }
    return true;
}
static XrXirStatus source_dependencies_publish(SourceContext *ctx, XrXirSourceSnapshot *snapshot) {
    return xr_xir_compile_source_snapshot_dependencies_copy(snapshot, ctx->graph);
}
#include "xxir_source_calls_publish.inc.c"
#include "xxir_source_type_facts_publish.inc.c"
#include "xxir_source_native_query.inc.c"
#include "xxir_source_display_names.inc.c"
#include "xxir_source_debug_collect.inc.c"
#include "xxir_source_publish.inc.c"
#include "xxir_source_comptime_table.inc.c"
#include "xxir_core_source.inc.c"
#include "xxir_source_comptime_pipeline.inc.c"
#include "xxir_source_semantic.inc.c"
#include "xxir_source_history_input.inc.c"
#include "xxir_source_instance_pipeline.inc.c"
#include "xxir_source_comptime_instances.inc.c"
#include "xxir_literal_pipeline.inc.c"
#include "xxir_comptime_resolve.inc.c"
#include "xxir_source_program_comptime.inc.c"
#include "xxir_source_early_integer.inc.c"
#include "xxir_source_input.inc.c"
#include "xxir_source_generation.inc.c"
