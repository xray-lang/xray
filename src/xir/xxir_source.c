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
#include "../types/xty_inline_bytes.h"
#include "../types/xty_comparison.h"
#include "../types/xty_move_only.h"
#include "../types/xty_container.h"
#include "xxir_type_layout.h"
#include "xxir_nominal_access.h"
#include "xxir_overflow.h"
#include "xxir_source.h"
#include "xxir_task_failures.h"
#include "xxir_test_failure.h"
#include "xxir_display.h"
#include "xxir_format.h"
#include "xxir_stringable_internal.h"
#include "../hir/xhir_comparison.h"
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
#include "xxir_effect_callback_paths_internal.h"
#include "xxir_operand_roles.h"
#include "xxir_library_catalog.h"
#include "xxir_constraint_proof.h"
#include "xxir_constraint_proof_internal.h"
#include "xxir_hashable_internal.h"
#include "xxir_type_selection.h"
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
typedef enum SourceKind { SOURCE_SLOT, SOURCE_UNIT_SLOT, SOURCE_FUNCTION, SOURCE_MODULE, SOURCE_IMPORT, SOURCE_LOCAL, SOURCE_UNIT_LOCAL, SOURCE_NOMINAL, SOURCE_INTERFACE, SOURCE_PENDING, SOURCE_CONSTANT } SourceKind;
/* Borrowed from this Source replay's checked comptime site. */
typedef struct SourceConstantObject {
    const XrXirValue *value;
    bool is_null;
    bool pending; /* A closed initializer depends on a checked comptime result. */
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
    bool captured; /* A closure reaches the binding of the function around it. */
    bool borrowed; /* Given `ref place`: the name owns nothing. */
    bool lent;     /* The index is the loan through which `lent_place` is reached. */
    bool owned;    /* Or it is used only while the value or loan `owner` is there. */
    uint32_t lent_place, owner;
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
 * declaration runs, so an earlier use fails instead of resolving to an outer name.
 * SOURCE_CONSTANT names a private script constant in a function. Only the
 * statements that evaluate the initializer have a local for its value. */
static bool source_local_name(const SourceName *name) {
    return name && (name->kind == SOURCE_LOCAL || name->kind == SOURCE_UNIT_LOCAL);
}
/* A name that a read turns into a value: a variable, or a constant whose value
 * stands in the code. Only a variable has storage of its own. */
static bool source_name_holds_value(const SourceName *name) {
    return name && (name->kind == SOURCE_LOCAL || name->kind == SOURCE_SLOT || name->kind == SOURCE_CONSTANT);
}
static bool source_name_ready(const SourceName *name) {
    return name && (name->kind == SOURCE_UNIT_LOCAL || name->kind == SOURCE_UNIT_SLOT ||
        (source_name_holds_value(name) && name->type != XR_XIR_UNIT) ||
        (name->kind == SOURCE_LOCAL && name->mutable && name->type == XR_XIR_UNIT));
}
typedef struct SourceErrorContext SourceErrorContext;
typedef struct SourceErrorEdge SourceErrorEdge;
typedef struct SourceExpectedType { bool present; XrXirType type; bool inferred; } SourceExpectedType;
typedef struct SourceInteger { bool present, negative; uint64_t magnitude; } SourceInteger;

typedef struct SourceDecimal { SourceNode *node; bool negative; } SourceDecimal;



/* `static_type` is the expression's own checked type before any contextual
 * conversion. A data-union conversion rewrites `type` to the union, which would
 * otherwise erase the first-member fact module storage must decide on. */
typedef struct SourceValue { uint32_t id; XrXirType type, static_type; XrXirTypedBodyPlace place; } SourceValue;
typedef struct SourceBlockReference { uint32_t owner, identity; } SourceBlockReference;

/* One expression that is being built, and the one that it stands in. */
typedef struct SourceExpression {
    const struct SourceExpression *parent;
    SourceNode *syntax;
    uint32_t owner;
    XrXirTypedArgument argument; /* How the call of the owner takes this value. */
    bool statement; /* Nothing takes the value. The arms of a match then give none. */
    const struct SourceTuplePrefix *tuple_prefix; /* What a spread Tuple literal is to supply. */
    const struct SourceCallProjection *projection; /* The field that a spread supplies. */
} SourceExpression;
/* How much of a value belongs to somebody else. */
typedef enum SourceLent {
    SOURCE_LENT_NOT, SOURCE_LENT_ELEMENTS, SOURCE_LENT_WHOLE,
    SOURCE_LENT_TURN /* A capture only: the variable of a `for` head, which each turn changes. */
} SourceLent;
/* The object that a method value takes along. The method does not know it, so
 * the instruction that makes the value tells what it is. */
typedef struct SourceMethodObject {
    const char *name; /* what it is reached through, or NULL */
    XrXirType type;
    SourceLent lent;
} SourceMethodObject;
/* What the source knows about the value of one instruction. */
typedef struct SourceValueNote {
    XrXirType argument;               /* Declared type of the parameter that this copy of a function is for, or UNIT. */
    const SourceMethodObject *object; /* of a method value, or NULL */
    uint32_t turns;                   /* How many loops stand around what makes the value. */
} SourceValueNote;
typedef struct SourceInstructionRecipe {
    XrXirInstruction instruction;
    uint32_t owner, value;
    SourceValueNote note;
    XrXirSourceDebugPoint debug;
    uint32_t lexical_scope, lexical_statement, lexical_parent_statement;
    /* One plus the frontier that this exit returns to, or zero. The cleanups
     * registered above it are copied in front of the target at emission. */
    uint32_t leave;
    /* One plus the error value that this exit carries to a handler, or zero. */
    uint32_t error;
    bool held; /* A loop runs over the value, or a match looks at it. */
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

/* The branches that leave an optional chain because a receiver is null. */
typedef struct SourceOptionalExit {
    struct SourceOptionalExit *next;
    uint32_t branch;
} SourceOptionalExit;
typedef struct SourceOptionalScope {
    struct SourceOptionalScope *outer;
    SourceOptionalExit *exits;
} SourceOptionalScope;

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
    bool checked_library;
    const XrXirFunctionEffectContract *library_effect;
    SourceGenericParameter **type_parameters;
    uint32_t type_parameter_count;
    /* `infers_result`: no written type says what this closure returns.
     * `open_result`: nothing tells the result, and the program is refused.
     * `open_returned`: such a function has returned a value of this type before. */
    bool infers_result, open_result, open_returned;
    uint32_t module, count, capacity;
    XrXirType *parameters;
    uint32_t *operands, operand_count, operand_capacity;
    uint32_t type_capacity;
    SourceBlockRecipe *blocks;
    uint32_t block_count, block_capacity, frontier, lexical_depth;
    SourceCleanup *cleanups;
    uint32_t cleanup_depth; /* Nonzero while a cleanup body is being built. */
    uint32_t turns;         /* How many loops stand around the statement being built. */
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
    SourceValueNote *value_notes;
    uint32_t capture_count;
    const char **capture_names;
    SourceLent *capture_lent; /* what it is to the function around it */
    XrXirEffectParameter *effect_parameters;
    XrXirEffectValue *effect_values;
    XrXirEffectCallBinding *effect_bindings;
    uint32_t effect_value_capacity, effect_binding_capacity;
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
    SourceOptionalScope *optional_scope;
    SourceTryRegion *active_try,*try_regions;
    bool infer_errors, infer_initializer;
    bool initializer_open; /* It runs a generated body whose errors were still open. */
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
typedef struct SourceLibraryUnit SourceLibraryUnit;
typedef struct SourceSemanticEnvironment SourceSemanticEnvironment;
typedef struct SourceComptimeSite SourceComptimeSite;
typedef struct SourceInstanceBatch {
    const XirCtfeInstanceView *views;
    uint32_t *providers;
    uint32_t count;
} SourceInstanceBatch;
typedef struct SourceMaterialization SourceMaterialization;
typedef struct SourceMistakes SourceMistakes;
#include "xxir_source_context.inc.c"
#include "xxir_source_form.inc.c"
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
        {ctx->type_bindings[XR_XIR_BIND_NOMINAL],ctx->type_bindings[XR_XIR_BIND_INTERFACE]},
        ctx->type_selections,ctx->type_selection_count};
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
/* A generated body has no statement; what fails in it is about its declaration. */
static uint32_t source_statement_here(const SourceContext *ctx) {
    if (ctx->statement || ctx->declarations_building || !ctx->bodies || ctx->function >= ctx->function_count)
        return ctx->statement;
    const SourceNode *node = ctx->bodies[ctx->function].node;
    return node && !(node->row.flags & SOURCE_MADE) ? source_row_ordinal(ctx, node) + 1 : 0;
}
/* A limit or an interrupted request says nothing about the program. */
static bool source_mistake_status(XrXirStatus status) {
    return status == XR_XIR_BAD_TYPE || status == XR_XIR_BAD_STRUCTURE || status == XR_XIR_BAD_VALUE ||
        status == XR_XIR_UNSUPPORTED || status == XR_XIR_UNRESOLVED || status == XR_XIR_BAD_DOMINANCE;
}
/* Where the construction stands. A refusal that knows no better place, for
 * example one of a type that inference made, belongs there. */
static SourceNode *source_place_here(const SourceContext *ctx) {
    const SourceExpression *active = ctx->active_expression;
    if (active && active->owner == ctx->function && active->syntax) return active->syntax;
    return ctx->statement && ctx->tree ? (SourceNode *)&ctx->tree->view.nodes[ctx->statement - 1] : NULL;
}
/* The name in a place where nothing with that name is known. */
static const char *source_unknown_name(const SourceContext *ctx, const SourceNode *node,
    const XrHirTypeSyntax *written, bool member) {
    if (written) return member ? NULL : source_tree_text(ctx, written->name);
    while (node && (source_is(node, XR_HIR_NODE_CALL) || source_is(node, XR_HIR_NODE_ASSIGN) ||
            source_is(node, XR_HIR_NODE_UPDATE) ||
            source_is(node, XR_HIR_NODE_AGGREGATE))) node = source_child(ctx, node, 0);
    if (!node) return NULL;
    if (source_is_member(ctx, node)) return source_written_member(ctx, node);
    if (member) return NULL;
    if (source_is(node, XR_HIR_NODE_TYPE_NAME)) return source_tree_text(ctx, source_written_type(ctx, node->row.data)->row.name);
    return source_is_name(node) ? source_written_name(ctx, node) : NULL;
}
/* What nobody declares is named, so a reader need not count columns. */
static void source_fail_text(SourceContext *ctx, const SourceNode *node, const XrHirTypeSyntax *written, const char *message) {
    char *text = ctx->diagnostic.message;
    const bool member = !strncmp(message, "E0380: ", 7);
    const char *name = member || !strncmp(message, "E0351: ", 7) ? source_unknown_name(ctx, node, written, member) : NULL;
    snprintf(text, sizeof(ctx->diagnostic.message), "%s%s%.80s%s", message, name ? ": `" : "", name ? name : "", name ? "`" : "");
}
/* The report names the module that NODE is written in. A check of the whole
 * program meets nodes of every module and need not enter one to refuse it. */
static bool source_fail(SourceContext *ctx, SourceNode *node, XrXirStatus status, const char *message) {
    if (ctx->diagnostic.status == XR_XIR_OK) {
        if (ctx->mistakes) ctx->failed_statement = source_statement_here(ctx);
        ctx->failed_name = 0;
        const SourceTypeRef *type = node ? NULL : ctx->type_reference;
        const XrHirTypeSyntax *written = type ? &type->row : NULL;
        if (!node && ctx->type_scope.active) node = ctx->type_scope.node;
        if (!node && !written && source_mistake_status(status)) node = source_place_here(ctx);
        ctx->diagnostic.status = status;
        ctx->diagnostic.module = type ? source_type_module(ctx, type) : node ? source_node_module(ctx, node) : ctx->module;
        ctx->diagnostic.line = written ? (int) written->line : node ? source_span(ctx, node).line : 0;
        ctx->diagnostic.column = written ? (int) written->column : node ? source_span(ctx, node).column : 0;
        if (message) source_fail_text(ctx, node, written, message);
    }
    return false;
}
/* Fails at a position in the module that is being built. */
static bool source_fail_at(SourceContext *ctx, int line, int column, XrXirStatus status, const char *message) {
    if (ctx->diagnostic.status == XR_XIR_OK) {
        source_fail(ctx, NULL, status, message);
        ctx->diagnostic.module = ctx->module;
        ctx->diagnostic.line = line;
        ctx->diagnostic.column = column;
    }
    return false;
}
/* Fails at a node, moved to line and column of its text when they are known. */
static bool source_fail_position(SourceContext *ctx, SourceNode *node, int line, int column, XrXirStatus status,
    const char *message) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    source_fail(ctx, node, status, message);
    if (line > 0) { ctx->diagnostic.line = line; ctx->diagnostic.column = column; }
    return false;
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
static bool source_fail_named(SourceContext *ctx, SourceNode *node, XrXirStatus status, const char *words,
    const char *name) {
    char message[256];
    return source_fail(ctx, node, status,
        source_format(ctx, message, sizeof(message), words, name) == XR_DIAG_OK ? message : words);
}
static bool source_fail_syntax(SourceContext *ctx, SourceNode *node, const char *family) {
    const char *feature = !strcmp(family,"statement") ? "this statement syntax" : "this expression syntax";
    if (node) switch (source_kind(node)) {
    case XR_HIR_NODE_BYTES: feature = "fixed byte literal syntax"; break;
    case XR_HIR_NODE_TASK_SCOPE: feature = "scope statement syntax"; break;
    case XR_HIR_NODE_SELECT: feature = "select statement syntax"; break;
    case XR_HIR_NODE_DESTRUCTURE:
        if (!source_is_destructure_binding(node)) feature = "destructuring assignment syntax";
        break;
    case XR_HIR_NODE_UNSAFE: feature = "unsafe expression syntax"; break;
    default: break;
    }
    return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, feature);
}
static XrXirSourceRange source_query_range(SourceContext *,SourceNode *,const char *);
static XrXirType source_read_type(SourceContext *,const SourceNode *,const SourceName *);
static bool source_union_member_value(SourceContext *,SourceValue,XrXirType,SourceValue *);
static bool source_path_prelude_type(SourceContext *,XrXirType *);
static SourceName *source_regex_name(SourceContext *ctx, const char *name);
static bool source_hir_binding_receive(SourceContext *,SourceNode *,const SourceName *,XrXirTypedBodyBinding *);
static bool source_hir_binding_register(SourceContext *,SourceName *,XrXirTypedBodyBinding *);
static XrXirPlaceKind source_recipe_place_kind(const SourceContext *,uint32_t);
static bool source_recipe_is_binding(const SourceContext *,uint32_t);
static uint32_t source_recipe_borrowed(const SourceContext *,uint32_t);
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
#include "xxir_source_mistakes.inc.c"
#include "xxir_source_tree.inc.c"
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
    ctx->call_member = xr_native_declaration_member(declaration, name);
    return ctx->call_member;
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
    if(kind==XR_XIR_SOURCE_BINDING&&symbol->node&&(source_is(symbol->node, XR_HIR_NODE_BIND))&&
        source_var_decl_form(ctx, symbol->node).initializer&&!source_var_decl_form(ctx, symbol->node).type_annotation)
        ((XrXirSourceDeclarationSyntax *)ctx->syntax.declarations)[symbol->declaration-1].flags|=XR_XIR_SOURCE_SYNTAX_INFERRED_BINDING;
    return true;
}
static void source_query_binding_type(SourceContext *ctx, SourceName *symbol) {
    XrXirSourceDeclaration *records = (XrXirSourceDeclaration *) ctx->query.declarations;
    if (symbol->declaration) records[symbol->declaration - 1].type = source_query_type(ctx, symbol->type);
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
    *record = (XrXirSourceReference) {node && source_is_name(node) ? selection : source_query_range(ctx,node,NULL),
        binding->declaration,target->declaration,access,NULL};
    return source_query_syntax_reference(ctx,selection);
}
static bool source_query_module_qualifier(SourceContext *ctx,SourceNode *node,SourceName *binding) {
    if(!binding||binding->kind!=SOURCE_MODULE||!node||!source_is_member(ctx, node))return true;
    SourceNode *qualifier=source_member_access_form(ctx, node).object;
    return !qualifier||!source_is_name(qualifier)||
        source_query_reference(ctx,qualifier,binding,binding,XR_XIR_SOURCE_READ);
}
/* A type in front of a value, a variant or a static method, and its module. */
static bool source_query_type_path(SourceContext *ctx,SourceNode *path,SourceName *binding,SourceName *owner) {
    return source_query_module_qualifier(ctx,path,binding)&&
        source_query_reference(ctx,path,binding,owner,XR_XIR_SOURCE_TYPE_USE);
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
    record->failure = source_query_type(ctx, function->error_type);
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
static bool source_applied_fields(SourceContext *ctx);
static bool source_applied_fields_all(SourceContext *ctx);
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
        if (!source_substitute(ctx, sub, node.parameters[p].type, depth + 1, &parameters[p].type)) return false;
        parameters[p].escaping = node.kind == XR_XIR_TYPE_CALLABLE &&
            xr_xir_substituted_parameter_escaping(&ctx->types,&node.parameters[p],&ctx->types,parameters[p].type);
    }
    node.parameters = parameters;
    if(node.kind==XR_XIR_TYPE_TUPLE)return source_hir_tuple_type(ctx,parameters,node.parameter_count,output);
    if (node.kind == XR_XIR_TYPE_CALLABLE && !source_substitute(ctx, sub, node.result, depth + 1, &node.result)) return false;
    if (node.kind == XR_XIR_TYPE_CALLABLE && !source_substitute(ctx, sub, node.element, depth + 1, &node.element)) return false;
    return source_intern_type(ctx, node, output);
}
static bool source_error_clause_type(SourceContext *ctx,
    const SourceThrowsClause *clause, uint32_t guarantees, XrXirType *output);
static bool source_callable_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (!source_type_ref_form(ctx, ref).nchildren || !source_type_ref_form(ctx, ref).children || source_type_ref_form(ctx, ref).lends)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "this promise is not supported on this function");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth;
    uint32_t count = source_type_ref_form(ctx, ref).nchildren - 1;
    XrXirCallableParameter *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        uint32_t mode = source_type_ref_form(ctx, ref).function_params[p].access;
        if (mode != XR_PARAM_READ && mode != XR_PARAM_REF && mode != XR_PARAM_MOVE)
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "this function modifier is not supported");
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
        !source_error_clause_type(ctx, &throws, 0, &error)) return false;
    --ctx->depth;
    if (!source_signature(ctx, parameters, count, result, error, type)) return false;
    XrXirTypeNode qualified = *xr_xir_callable_signature(&ctx->types, *type);
    qualified.flags |= source_type_ref_form(ctx, ref).may_suspend ? XR_XIR_CALLABLE_SUSPENDS : XR_XIR_CALLABLE_NO_SUSPEND;
    if (source_type_ref_form(ctx, ref).function_rest) qualified.flags |= XR_XIR_CALLABLE_REST;
    if (source_type_ref_form(ctx, ref).callable_thread == XR_CALLABLE_THREAD_MAIN) qualified.flags |= XR_XIR_CALLABLE_MAIN;
    if (source_type_ref_form(ctx, ref).callable_thread == XR_CALLABLE_THREAD_SENDABLE) qualified.flags |= XR_XIR_CALLABLE_SENDABLE;
    if (source_type_ref_form(ctx, ref).callable_thread == XR_CALLABLE_THREAD_PINNED) qualified.flags |= XR_XIR_CALLABLE_PINNED;
    return source_intern_type(ctx, qualified, type);
}
/* The type of a callback parameter as the body sees it. When the function
 * neither keeps the callback nor passes it to other tasks, its body shows how
 * the callback is called, so the type leaves open whether a call waits. */
static bool source_callback_type(SourceContext *ctx, const SourceParameter *parameter, XrXirType *type) {
    const SourceParameterForm form = source_parameter_form(ctx, parameter);
    const XrXirTypeNode *node = xr_xir_held_signature(&ctx->types, *type);
    if (!node || !form.type || form.is_rest || form.passing_mode == XR_PARAM_REF ||
        (node->flags & (XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_C_ABI)) ||
        source_type_ref_form(ctx, form.type).parameter_escaping) return true;
    const bool nullable = xr_xir_type_is_nullable(&ctx->types, *type);
    const SourceTypeRef *function = form.type->row.kind == XR_HIR_SYNTAX_OPTIONAL ?
        source_type_ref_form(ctx, form.type).children[0] : form.type;
    const SourceTypeRefForm written = source_type_ref_form(ctx, function);
    if (written.may_suspend && !written.through_alias)
        return source_fail_position(ctx, (SourceNode *)parameter, written.line, written.column, XR_XIR_BAD_TYPE,
            "E0374: the body shows whether a call of this parameter can wait; remove 'suspend', or write "
            "'escaping suspend fn' if the function keeps the callback");
    XrXirTypeNode open = *node;
    open.flags &= ~(uint32_t)XR_XIR_CALLABLE_WAIT;
    return source_intern_type(ctx, open, type) && (!nullable || source_nullable_type(ctx, *type, type));
}
static bool source_c_callable_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children || !source_type_ref_form(ctx, ref).children[0] ||
        source_type_kind(source_type_ref_form(ctx, ref).children[0]) != XR_HIR_SYNTAX_FUNCTION)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn requires one function type");
    if (!source_type(ctx, source_type_ref_form(ctx, ref).children[0], type)) return false;
    const XrXirTypeNode *found = xr_xir_callable_signature(&ctx->types, *type);
    if (!found || found->element != XR_XIR_NEVER)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks must not throw business errors");
    if (found->flags & XR_XIR_CALLABLE_REST)
        return source_fail_feature(ctx, NULL, XR_XIR_BAD_TYPE, "variadic C callback type");
    if (found->flags & XR_XIR_CALLABLE_MAIN)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks cannot require the main execution domain");
    /* C may call back on any thread, so nothing pins the callback's thread. */
    if (found->flags & XR_XIR_CALLABLE_PINNED)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "CFn callbacks cannot require a pinned thread");
    if (found->flags & XR_XIR_CALLABLE_SUSPENDS)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "C cannot wait inside a callback, so remove 'suspend' from this CFn");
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
    const SourceTypeRef *outside = ctx->type_reference;
    if (ref && ref->row.line) ctx->type_reference = ref;
    bool valid = source_type_ref(ctx, ref, type);
    ctx->type_reference = outside;
    if (!valid && ctx->diagnostic.status != XR_XIR_OK && !ctx->diagnostic.line) {
        /* Shared primitive references carry no position; the owning declaration is the nearest one. */
        const SourceNode *owner = ctx->type_scope.active ? ctx->type_scope.node : ctx->bodies[ctx->function].node;
        const XrXirSourceRange *site = &ctx->debug_point.range;
        bool current_site = ctx->debug_function == ctx->function && site->module == ctx->module;
        const bool written = ref && source_type_ref_form(ctx, ref).line;
        int line = written ? source_type_ref_form(ctx, ref).line : owner ? source_span(ctx, owner).line : current_site ? site->line : 0;
        int column = written ? source_type_ref_form(ctx, ref).column : owner ? source_span(ctx, owner).column : current_site ? site->column : 0;
        if (line) {
            ctx->diagnostic.module = written ? source_type_module(ctx, ref) : owner ? source_node_module(ctx, owner) : ctx->module;
            ctx->diagnostic.line = line;
            ctx->diagnostic.column = column;
        }
    }
    return valid;
}
/* The type of a field or a payload. It outlives every view that could be put there. */
static bool source_stored_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (!source_type(ctx, ref, type)) return false;
    if (!source_type_has_view(ctx, *type)) return true;
    const SourceTypeRef *outside = ctx->type_reference;
    if (ref && ref->row.line) ctx->type_reference = ref;
    source_fail(ctx, NULL, XR_XIR_BAD_TYPE, SOURCE_VIEW_STORED);
    ctx->type_reference = outside;
    return false;
}
static bool source_type_by_name(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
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
static bool source_type_with_arguments(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (source_nominal_name(ctx, source_type_ref_form(ctx, ref).name))
        return source_nominal_arguments(ctx, source_type_ref_form(ctx, ref).name, source_type_ref_form(ctx, ref).children, source_type_ref_form(ctx, ref).nchildren, type);
    if (source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, "CFn"))
        return source_c_callable_type(ctx, ref, type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Ptr") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"MutPtr"))
        return source_pointer_type_ref(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Atomic"))
        return source_native_atomic_type(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Task"))
        return source_native_task_type(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Thread"))
        return source_native_thread_type(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Channel") ||
        source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Sender") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Receiver"))
        return source_native_channel_type(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Iterator"))
        return source_native_iterator_type(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Slice") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"MutSlice"))
        return source_view_type_ref(ctx,ref,type);
    if (source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Map") || source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Set"))
        return source_native_hash_type(ctx,ref,type);
    if (source_native_find(ctx,source_type_ref_form(ctx, ref).name))
        return source_native_array_type(ctx, ref, type);
    return source_nominal_arguments(ctx, source_type_ref_form(ctx, ref).name, source_type_ref_form(ctx, ref).children, source_type_ref_form(ctx, ref).nchildren, type);
}
static bool source_type_ref(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    if (ref && source_type_ref_form(ctx, ref).nchildren < 0) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"source type child count is negative");
    if (!ref) { *type = XR_XIR_UNIT; return true; }
    switch (source_type_kind(ref)) {
    case XR_HIR_SYNTAX_OPTIONAL: {
        if (source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children || ctx->depth >= 128)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"nullable type requires one bounded element");
        XrXirType element; ++ctx->depth;
        bool valid = source_type(ctx,source_type_ref_form(ctx, ref).children[0],&element); --ctx->depth;
        return valid && source_nullable_type(ctx,element,type);
    }
    case XR_HIR_SYNTAX_UNION: {
        if(source_type_ref_form(ctx, ref).nchildren<1 || !source_type_ref_form(ctx, ref).children || ctx->depth>=128)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"data union requires bounded members");
        /* `T | null` normalizes to `T?`: null is not a data-union member, it is
         * the Optional absence marker. A member with a type parameter still
         * fails below because it is not a closed atom or Class identity. */
        int nulls=0;
        for(int p=0;p<source_type_ref_form(ctx, ref).nchildren;++p)
            if(source_type_ref_form(ctx, ref).children[p] && source_type_kind(source_type_ref_form(ctx, ref).children[p]) == XR_HIR_SYNTAX_NULL)++nulls;
        if(nulls) {
            if(nulls>1 || source_type_ref_form(ctx, ref).nchildren-nulls<1)
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"nullable union requires exactly one non-null member");
            if(source_type_ref_form(ctx, ref).nchildren-nulls==1) {
                int only=0;
                while(source_type_kind(source_type_ref_form(ctx, ref).children[only]) == XR_HIR_SYNTAX_NULL)++only;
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
                if(source_type_kind(source_type_ref_form(ctx, ref).children[p]) == XR_HIR_SYNTAX_NULL)continue;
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
    case XR_HIR_SYNTAX_FUNCTION: return source_callable_type(ctx, ref, type);
    case XR_HIR_SYNTAX_TUPLE: return source_tuple_type_ref(ctx,ref,type);
    case XR_HIR_SYNTAX_FIXED_ARRAY: return source_fixed_type_ref(ctx,ref,type);
    case XR_HIR_SYNTAX_UNIT: *type = XR_XIR_UNIT; return true;
    case XR_HIR_SYNTAX_BOOL: *type = XR_XIR_BOOL; return true;
    case XR_HIR_SYNTAX_STRING: *type = XR_XIR_STRING; return true;
    case XR_HIR_SYNTAX_RUNE: *type = XR_XIR_RUNE; return true;
    case XR_HIR_SYNTAX_NAMED:
        if (!source_type_ref_form(ctx, ref).name) break;
        return source_is_type_name(ref) ? source_type_by_name(ctx, ref, type) : source_type_with_arguments(ctx, ref, type);
    case XR_HIR_SYNTAX_SCALAR:
        switch (ref->row.detail) {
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
    default: break;
    }
    const char *feature = source_type_kind(ref) == XR_HIR_SYNTAX_FIXED_ARRAY ? "fixed array type syntax" :
        source_type_kind(ref) == XR_HIR_SYNTAX_SCALAR && ref->row.detail == XR_NATIVE_ISIZE ? "isize type" :
        source_type_kind(ref) == XR_HIR_SYNTAX_SCALAR && ref->row.detail == XR_NATIVE_USIZE ? "usize type" :
        source_type_kind(ref) == XR_HIR_SYNTAX_SCALAR ? "this scalar type" : "this type syntax";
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
/* The kind of the place that a value of the current body names. */
static XrXirPlaceKind source_recipe_place_kind(const SourceContext *ctx, uint32_t value) {
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    const SourceFunction *body = &ctx->bodies[ctx->function];
    return value < parameters || value - parameters >= body->count ? XR_XIR_PLACE_NONE :
        xr_xir_place_op_kind(body->recipes[value - parameters].instruction.op);
}
/* A write names a binding, or a Cell that refers to one, and not a part of it. */
static bool source_recipe_is_binding(const SourceContext *ctx, uint32_t value) {
    XrXirPlaceKind kind = source_recipe_place_kind(ctx, value);
    return kind == XR_XIR_PLACE_NONE || xr_xir_place_is_binding(kind);
}
/* The binding that a value of the current body refers to as a whole, or the value itself. */
static uint32_t source_recipe_borrowed(const SourceContext *ctx, uint32_t value) {
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    const SourceFunction *body = &ctx->bodies[ctx->function];
    if (value < parameters || value - parameters >= body->count) return value;
    const XrXirInstruction *op = &body->recipes[value - parameters].instruction;
    return op->op == XR_XIR_PLACE_BORROW && xr_xir_place_is_binding(source_recipe_place_kind(ctx, op->args[0])) ?
        op->args[0] : value;
}
/* A loop or a match goes on with this value, whatever happens to where it came from. */
static void source_recipe_hold(SourceContext *ctx, uint32_t value) {
    const uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (value >= parameters && value - parameters < body->count) body->recipes[value - parameters].held = true;
}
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
        {.argument = XR_XIR_UNIT, .turns = body->turns},
        ctx->debug_function == ctx->function ? ctx->debug_point
                                             : (XrXirSourceDebugPoint) {.flags = 0},
        lexical_scope.index,
        body->expression.statement, body->expression.parent_statement, 0, 0, false};
    body->recipes[body->count].debug.environment=environment;
    if (ctx->debug_function==ctx->function && ctx->debug_entry && (op.op!=XR_XIR_JUMP || ctx->debug_jump_entry)) {
        body->recipes[body->count].debug.flags=XR_XIR_SOURCE_DEBUG_ENTRY;
        ctx->debug_entry=false;
    }
    if (op.op == XR_XIR_PHI || op.op == XR_XIR_ARRAY_NEW) {
        for (uint32_t a = op.op == XR_XIR_PHI ? 1 : 0; a < op.args[1]; a += op.op == XR_XIR_PHI ? 2 : 1) {
            uint32_t input = body->operands[op.args[0] + a], parameters = ctx->functions[ctx->function].parameter_count;
            /* A branch of a conditional argument meets the other one first and
             * is no argument itself. */
            if (input >= parameters && input - parameters < body->count)
                body->recipes[input - parameters].note.argument = XR_XIR_UNIT;
        }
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
#include "xxir_source_invoke.inc.c"
static bool source_slot_fact(SourceContext *,uint32_t,const char *,uint32_t,uint32_t);
#include "xxir_source_binding_cell.inc.c"
static bool expression(SourceContext *ctx, SourceNode *node, SourceValue *value);
static bool source_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value);
static bool source_expression_in(SourceContext *ctx, SourceExpression *self, SourceExpectedType context, SourceValue *value);
static bool source_expression_value(SourceContext *ctx, SourceExpression *self, SourceExpectedType context, SourceValue *value);
static bool source_expression_convert(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value);
static bool source_known_type(SourceContext *ctx, const SourceNode *node, SourceExpectedType *output);
static SourceNode *source_path_object(SourceContext *ctx, SourceNode *node);
static bool source_context_or_known(SourceContext *ctx, const SourceNode *node, SourceExpectedType *context);
static bool source_thread_member(SourceContext *, SourceNode *, SourceValue, bool, SourceValue *);
static bool source_function_generates(SourceContext *ctx, uint32_t index);
static bool source_collection_expression(SourceContext *,SourceNode *,SourceExpectedType,bool,SourceValue *);
static bool source_collection_type_failure(SourceContext *,SourceNode *,const XrXirTypedCollectionInput *,XrXirTypedCollectionError);
#include "xxir_source_conversion.inc.c"
#include "xxir_source_try_assert.inc.c"

static bool source_direct_integer(SourceContext *ctx, SourceNode *node, SourceInteger *literal) {
    *literal = (SourceInteger) {0};
    bool negative = false;
    for (uint32_t depth = ctx->depth; node; ++depth) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "integer literal depth exhausted");
        if (source_operator(node) == XR_HIR_NEGATE && !negative) { negative = true; node = source_only(ctx, node); continue; }
        if (!source_is(node, XR_HIR_NODE_INT)) return true;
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
        if (source_operator(node) == XR_HIR_NEGATE && !negative) { negative = true; node = source_only(ctx, node); continue; }
        if (source_is(node, XR_HIR_NODE_FLOAT)) *literal = (SourceDecimal) {node, negative};
        return true;
    }
    return true;
}
#include "xxir_source_numeric_literal.inc.c"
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
static bool source_dropped(SourceContext *ctx, SourceNode *node, SourceValue *value);
static SourceName *visible_name(SourceContext *ctx, const char *name) {
    SourceName *symbol = find_name(ctx, ctx->locals, name);
    if (!symbol) symbol=find_name(ctx,ctx->names[ctx->module],name);
    if (!symbol) symbol=source_history_name(ctx,name);
    if (!symbol && ctx->prelude_functions && xir_prelude_function(name))
        symbol=find_name(ctx,ctx->names[ctx->prelude_functions-1],name);
    return symbol ? symbol : source_regex_name(ctx,name);
}
static bool source_exported_const_syntax(SourceContext *ctx,SourceNode *node);
static bool source_exported_const(SourceContext *ctx,const SourceName *name);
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
/* An import names what is missing where it is written; `module.name` does so where it is used. */
static void source_export_missing(SourceContext *ctx, const SourceName *symbol, const char *name) {
    const bool imported = symbol->kind == SOURCE_IMPORT;
    source_fail_named(ctx, imported ? symbol->node : NULL, XR_XIR_BAD_STRUCTURE,
        "E0503: the module exports nothing with the name `%s`", name);
    if (!imported || !symbol->node || !source_is(symbol->node, XR_HIR_NODE_IMPORT)) return;
    const SourceImportStmtForm written = source_import_stmt_form(ctx, symbol->node);
    for (int p = 0; p < written.member_count; ++p) {
        const SourceImportMember member = source_import_member(ctx, written.row, p);
        if (member.name && !strcmp(member.name, name) && member.name_span.line) {
            ctx->diagnostic.line = member.name_span.line;
            ctx->diagnostic.column = member.name_span.column;
            ctx->failed_name = written.row->first_definition + (uint32_t)p;
            return;
        }
    }
}
static SourceName *imported_declaration(SourceContext *ctx, SourceName *symbol, const char *name) {
    SourceName *target = find_name(ctx, ctx->names[symbol->module], name);
    if (!target && ctx->reexports)
        target=xr_hir_items_reexport(ctx->items,symbol->module,name,NULL);
    if (!target || (!ctx->graph->specs[ctx->module].host && !source_declaration_exported(ctx, target))) {
        source_export_missing(ctx, symbol, name);
        return NULL;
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
/* `!` and the receiver of `?.` both name what is inside a nullable place. They
 * differ in what a null does: it ends the program or only the chain. */
static bool source_opens_nullable(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_OPTIONAL_FORCE) || source_is(node, XR_HIR_NODE_OPTIONAL_BIND);
}
/* The place that NODE names a part of, or NULL. */
static SourceNode *source_path_base(SourceContext *ctx, SourceNode *node) {
    if (source_is_member(ctx, node)) return source_member_access_form(ctx, node).object;
    if (source_is_index(ctx, node)) return source_index_get_form(ctx, node).array;
    return source_opens_nullable(node) ? source_only(ctx, node) : NULL;
}
/* A reference place has one authentic named root. Selectors are evaluated
 * by source_value_place; this finite syntax walk grants no storage authority. */
static SourceNode *source_ref_root_syntax(SourceContext *ctx, SourceNode *node) {
    uint32_t depth = 0;
    for (SourceNode *base; node && (base = source_path_base(ctx, node)); node = base) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        if (++depth >= 128 - ctx->depth) {
            source_fail(ctx,node,XR_XIR_BUDGET,"source reference place depth exhausted"); return NULL;
        }
    }
    return node && (source_is_name(node) || source_is(node, XR_HIR_NODE_THIS)) ? node : NULL;
}
static SourceName *source_ref_binding(SourceContext *ctx, SourceNode *node) {
    SourceNode *root = source_ref_root_syntax(ctx,node);
    return root ? visible_name(ctx,source_is(root, XR_HIR_NODE_THIS) ? "this" : source_variable_form(ctx, root).name) : NULL;
}
/* Why the place that starts at ROOT cannot be changed. */
static const char *source_read_only(SourceContext *ctx, const SourceName *root) {
    return root && !root->mutable && source_text_same(ctx, NULL, root->name, "this") ?
        "E0353: this method only reads `this`; write `ref` in front of its name to let it change the value" :
        "E0353: only a `var`, or a field or element of one, can be changed here";
}
static bool source_reference_place(SourceContext *ctx, SourceNode *node, bool receiver, SourceValue *cell);
static bool source_lent_receiver(SourceContext *ctx, SourceNode *object, SourceValue *receiver);
static bool source_view_place(SourceContext *ctx, SourceNode *node);
static bool source_lending_receiver(SourceContext *ctx, SourceNode *object, SourceValue *receiver);
static bool source_view_settled(SourceContext *ctx, SourceNode *node, bool *settled);
static bool source_view_binding(SourceContext *ctx, SourceNode *node, SourceValue value, SourceValue *root);
static bool source_move_part(SourceContext *ctx, const SourceNode *name, XrXirType type);
static bool source_reference_disjoint(SourceContext *ctx, SourceNode *earlier, SourceNode *later);
static bool source_reference_unread(SourceContext *ctx, SourceNode *reference, SourceNode *read, XrXirType type);
#include "xxir_source_flow.inc.c"
#include "xxir_source_json_refusal.inc.c"
static bool source_instantiation_prove(SourceContext *ctx, SourceNode *node,
    XrXirDeclarationContext callee, SourceSubstitution substitution) {
    /* Whether an argument `Box<i64>` is admitted can depend on its fields. */
    if (!source_applied_fields(ctx)) return false;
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
        if (status != XR_XIR_OK)
            return source_constraint_failure(ctx, node, callee, i, substitution.types[i], status);
        status = xr_xir_compile_type_access(&ctx->compile, &view, ctx->function, substitution.types[i]);
        if (status != XR_XIR_OK)
            return source_fail(ctx, node, status,
                "E0358: this type argument does not satisfy the constraint of its parameter: another module declares the type and does not export it");
    }
    return true;
}
static bool source_instantiation(SourceContext *ctx, SourceNode *node, XrXirDeclarationContext callee,
    SourceTypeArguments *arguments) {
    uint32_t expected = callee.kind == XR_XIR_CONTEXT_FUNCTION ? ctx->generics[callee.declaration].parameter_count :
        ctx->nominals.declarations[callee.declaration].parameter_count;
    uint32_t count = arguments->count;
    if (count > 65536 || count != expected || (count && !arguments->refs))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0357: this declaration takes another number of type arguments");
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
#include "xxir_source_tuple.inc.c"
static bool source_json_carrier(SourceContext *, SourceNode *, SourceValue *);
#include "xxir_source_tree_types.inc.c"
#include "xxir_source_call_plan.inc.c"
#include "xxir_source_rest_arguments.inc.c"
static bool source_unsafe_call(SourceContext *,SourceNode *,uint32_t);
static bool source_unsafe_value(SourceContext *,SourceNode *,uint32_t);
#include "xxir_source_direct_arguments.inc.c"
#include "xxir_source_indirect_call.inc.c"
#include "xxir_source_native_read_arguments.inc.c"
static bool source_value_place(SourceContext *ctx, SourceNode *node, SourceValue *place);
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
static bool source_range_is(SourceContext *ctx,XrXirType type);
static bool source_range_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value);
static bool source_range_index(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceNode *index,SourceValue *value);
static bool source_mem_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value);
static bool source_scalar_text(SourceContext *, SourceNode *, SourceValue, XrXirTypedCastRole, SourceValue *);
static bool source_copy_result_type(SourceContext *, XrXirType, XrXirType *);
static bool source_interface_array(SourceContext *,SourceNode *,const XrXirTypedArrayInterface *,SourceValue *,XrXirTypedCollectionEntry *);
static bool source_interface_call(SourceContext *,SourceNode *,SourceValue,const XrXirTypedInterfaceView *,SourceValue *);
static bool source_string_literal(SourceContext *, SourceNode *, const char *, size_t, SourceValue *);
#include "xxir_source_intrinsic.inc.c"
#include "xxir_source_array.inc.c"
#include "xxir_source_pointer.inc.c"
#include "xxir_source_map_literal_metadata.inc.c"
#include "xxir_source_collection_key.inc.c"
#include "xxir_source_hash.inc.c"
#include "xxir_source_index.inc.c"
static bool source_string_runes_signature(SourceContext *ctx,SourceNode *node,
    XrXirType receiver,const XrNativeMemberDeclaration *member,XrXirType *type);
static bool source_string_runes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
static bool source_forms_refused(SourceContext *ctx, SourceNode *node, const XrNativeMemberDeclaration *member,
    bool *refused);
static bool source_binary_apply(SourceContext *ctx, SourceNode *node, uint32_t operation, SourceValue left,
    SourceValue right, SourceValue *value);
#include "xxir_source_string.inc.c"
static bool source_literal_append(SourceContext *ctx, SourceNode *node, const char *bytes,
    size_t length, uint32_t *literal);
#include "xxir_source_integer_methods.inc.c"
#include "xxir_source_scalar_methods.inc.c"
static SourceName *source_constructor_receiver(SourceContext *ctx, SourceNode *node);
static bool source_constructor_field(SourceContext *ctx, SourceNode *node, const char *name, SourceValue *value, SourceNode *incoming);
static bool source_constructor_place(SourceContext *ctx, SourceNode *node, XrXirType receiver, SourceValue *place);
#include "xxir_source_nominal_contract.inc.c"
#include "xxir_source_struct.inc.c"
#include "xxir_source_path_prelude.inc.c"
#include "xxir_source_builtin_modules.inc.c"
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
#include "xxir_source_enum.inc.c"
#include "xxir_source_type_text.inc.c"
#include "xxir_type_text.h"
#include "xxir_source_type_name.inc.c"
#include "xxir_source_collection_diagnostic.inc.c"
#include "xxir_source_member_forms.inc.c"
#include "xxir_source_applied_fields.inc.c"
#include "xxir_source_type_obligation.inc.c"
#include "xxir_source_defaults.inc.c"
#include "xxir_source_atomic_calls.inc.c"
#include "xxir_source_channel_calls.inc.c"
static bool source_function_call(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceName *target,SourceValue *value);
#include "xxir_source_buffer_scoped.inc.c"
#include "xxir_source_move.inc.c"
#include "xxir_source_constructors.inc.c"
#include "xxir_source_range.inc.c"
static bool finish_body(SourceContext *ctx);
static bool source_generator_yield(SourceContext *ctx,SourceNode *node,bool top);
#include "xxir_source_requirement_calls.inc.c"
#include "xxir_source_requirement_values.inc.c"
/* `@strict` is the only attribute of a function that is not a module's own. */
static bool source_only_strict(const XrHirAttribute *attributes, int count) {
    for (int a = 0; a < count; ++a)
        if (attributes[a].kind != ATTR_STRICT) return false;
    return true;
}
#include "xxir_source_methods.inc.c"
static bool source_mem_length_marker(SourceContext *ctx,uint32_t nominal,const SourceTypeRef *ref) {
    if (!ref || !source_is_type_name(ref) || source_type_ref_form(ctx, ref).nchildren || !source_type_ref_form(ctx, ref).name ||
        !source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Lengthable") || !source_mem_buffer(ctx,nominal)) return false;
    uint32_t saved=ctx->module;ctx->module=ctx->nominal_sources[nominal]->module;
    bool shadowed=visible_name(ctx,source_type_ref_form(ctx, ref).name)!=NULL;ctx->module=saved;
    if (shadowed) return false;
    SourceName *method=find_name(ctx,ctx->nominal_methods[nominal],"len");
    if (!method || !method->node || !source_is_method(ctx, method->node)) return false;
    SourceMethodDeclForm declared=source_method_decl_form(ctx, method->node);
    if (!source_mem_plain_method(ctx,ctx->nominal_sources[nominal],&declared) || declared.borrow_origin_syntax)
        return false;
    const XrXirFunction *body=&ctx->functions[method->index];
    return body->parameter_count==1 && body->result==XR_XIR_I64 && body->error_type==XR_XIR_NEVER &&
        !ctx->generics[method->index].parameter_count;
}
static bool source_mem_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value) {
    const XrXirTypeNode *type=xr_xir_type_node(&ctx->types,receiver.type);
    if (!type || type->kind!=XR_XIR_TYPE_NOMINAL || !source_mem_buffer(ctx,type->nominal.declaration))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,xr_xir_type_is_nullable(&ctx->types,receiver.type) ?
            XR_XIR_MAY_BE_NULL : "E0352: `len` does not take a value of this type");
    SourceName *method=source_method_find(ctx,receiver.type,"len");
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
/* A declaration of the library can stand for one instruction instead of a function. */
static bool source_native_instruction(const XrNativeEntry *entry, XrXirInstruction *instruction) {
    static const struct { const char *symbol; XrXirOp op; int64_t immediate; } instructions[] = {
        {"string_replace_first", XR_XIR_STRING_REPLACE, 0}, {"string_replace_every", XR_XIR_STRING_REPLACE, 1},
        {"json_of_array", XR_XIR_JSON_VALUE_INJECT, 0}, {"json_of_object", XR_XIR_JSON_VALUE_INJECT, 0},
        {"json_again", XR_XIR_COPY, XR_XIR_COPY_SHARED},
        {"json_kind", XR_XIR_ENUM_TAG, 0}, {"json_bool", XR_XIR_ENUM_GET, XR_XIR_JSON_BOOL_ARM},
        {"json_i64", XR_XIR_ENUM_GET, XR_XIR_JSON_I64_ARM}, {"json_f64", XR_XIR_ENUM_GET, XR_XIR_JSON_F64_ARM},
        {"json_string", XR_XIR_ENUM_GET, XR_XIR_JSON_STRING_ARM}, {"json_array", XR_XIR_ENUM_GET, XR_XIR_JSON_ARRAY_ARM},
        {"json_object", XR_XIR_ENUM_GET, XR_XIR_JSON_OBJECT_ARM}};
    if (!entry || !(entry->flags & XR_NATIVE_ENTRY_BUILTIN)) return false;
    for (size_t i = 0; i < sizeof(instructions) / sizeof(*instructions); ++i) {
        if (strcmp(entry->symbol, instructions[i].symbol)) continue;
        instruction->op = instructions[i].op;
        instruction->immediate = instructions[i].immediate;
        return true;
    }
    return false;
}
static bool source_function_call(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceName *target,SourceValue *value) {
    /* A governed host fact answers its private callable from the declared
     * compilation target, so no body or runtime entry exists for the call. */
    const XrNativeEntry *fact = xr_native_entry(ctx->identities[target->index].native_callable);
    if (fact && (fact->flags & XR_NATIVE_ENTRY_TARGET)) {
        bool matches = false;
        if (!xr_target_fact_matches(&ctx->target, fact->target, &matches))
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "host fact has no admitted target query");
        SourceNode *reference=source_is_call(ctx, node)?source_call_expr_form(ctx, node).callee:node;
        if (!source_query_reference(ctx,reference,binding,target,XR_XIR_SOURCE_CALL)) return false;
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},
            matches ? 1 : 0,{0}},value);
    }
    const SourceDirectRequest direct = {.function = target->index};
    SourceDirectArguments prepared={0};
    if (!source_direct_arguments(ctx,node,&direct,&prepared)) return false;
    XrXirOp kind=(ctx->identities[target->index].promises & XR_XIR_FUNCTION_GENERATOR) ?
        XR_XIR_GENERATOR_NEW : XR_XIR_CALL;
    XrXirInstruction call_op={kind,prepared.result,{0},{0},target->index,{0}};
    SourceNode *reference=source_is_call(ctx, node)?source_call_expr_form(ctx, node).callee:node;
    uint32_t reference_before=ctx->query.reference_count;
    if (source_native_instruction(fact, &call_op)) {
        if (!source_query_reference(ctx, reference, binding, target, XR_XIR_SOURCE_CALL) ||
            !source_direct_call_signature(ctx, node, target->index, &prepared, reference_before) ||
            !source_hir_call_native_finish(ctx, prepared.signature)) return false;
        if (xr_xir_op_uses_operand_table(call_op.op))
            return source_recipe_group(ctx, call_op, prepared.values, fact->parameter_count, value);
        for (uint32_t i = 0; i < fact->parameter_count; ++i) call_op.args[i] = prepared.values[i].id;
        return source_recipe_record(ctx, call_op, value);
    }
    return source_type_arguments(ctx,node,prepared.substitution.types,prepared.substitution.count,&call_op) &&
        source_query_reference(ctx,reference,binding,target,XR_XIR_SOURCE_CALL) &&
        source_direct_call_signature(ctx,node,target->index,&prepared,reference_before) &&
        source_hir_call_group(ctx,prepared.signature,call_op,prepared.values,value);
}
/* Records the value of a callee that a call evaluated apart from its object. */
static bool source_callee_recorded(SourceContext *ctx, SourceNode *callee, SourceValue value) {
    return source_query_expression(ctx, callee, value.type);
}
#include "xxir_source_task_call.inc.c"
#include "xxir_source_thread.inc.c"
#include "xxir_source_iterator_call.inc.c"
#include "xxir_source_from_utf8.inc.c"
#include "xxir_source_from_utf8_lossy.inc.c"
#include "xxir_source_task_aggregate.inc.c"
/* A declaration of the program, or a class that the language supplies. */
static SourceName *source_named_callable(SourceContext *ctx, SourceNode *node, const char *name) {
    SourceName *binding = visible_name(ctx, name);
    return binding || !source_prelude_written_name(ctx, node, name) ? binding : source_prelude_lookup(ctx, name);
}
/* What the bare name in front of the arguments means, or NULL without one. A
 * function can stand for the constructor of a class, and the call then runs it. */
static SourceName *source_callee_name(SourceContext *ctx, SourceNode *node) {
    SourceNode *callee = source_call_expr_form(ctx, node).callee;
    if (!callee || !source_is_name(callee)) return NULL;
    SourceName *named = source_named_callable(ctx, node, source_variable_form(ctx, callee).name);
    const XrHirCall *call = named && named->kind == SOURCE_NOMINAL && node->row.data ?
        &ctx->tree->view.calls[node->row.data - 1] : NULL;
    return call && call->form == XR_HIR_CALL_DIRECT ? source_tree_name(ctx, call->target) : named;
}
/* The class that a construction names, or the module in front of it. */
static SourceName *source_construction_name(SourceContext *ctx, SourceNode *node) {
    const SourceNewExprForm form = source_new_expr_form(ctx, node);
    if (!form.class_name) return NULL;
    return form.module_name ? visible_name(ctx, form.module_name) : source_named_callable(ctx, node, form.class_name);
}
/* A JSON object, or a value already, where a JSON value is wanted. */
static bool source_json_carrier(SourceContext *ctx, SourceNode *site, SourceValue *input) {
    XrXirTypedConversion conversion;
    const SourceExpectedType expected = {.present=true,.type=XR_XIR_JSON_VALUE};
    const char *reason = NULL;
    XrXirStatus status = source_conversion_check_bound(ctx, site, input->type, expected, XR_XIR_TYPED_ARGUMENT_NONE, true,
        &conversion, &reason);
    return status == XR_XIR_OK ? source_conversion_emit(ctx, &conversion, input) :
        source_fail(ctx, site, status, reason);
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

static bool source_call(SourceContext *ctx, SourceNode *node, SourceExpectedType result_context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count < 0 || call.arg_count > 65536 || call.type_arg_count < 0 ||
        call.type_arg_count > 65536)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0355: this call takes another number of arguments or type arguments");
    SourceName *target = NULL, *binding = NULL;
    bool print = false;
    SourceNode *callee = call.callee;
    SourceValue receiver = {0}, indirect = {0};
    bool indirect_ready = false;
    SourceStaticMethod selected = {0};
    if (source_is_name(callee)) {
        const char *name = source_variable_form(ctx, callee).name;
        target = source_callee_name(ctx, node);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        binding = target;
        if (!target) {
            const XrCoreIntrinsicDesc *intrinsic = NULL;
            size_t name_length = source_text_size(ctx, name);
            if (ctx->diagnostic.status != XR_XIR_OK) return false;
            intrinsic = xr_core_intrinsic_by_source_name(name, name_length);
            if (intrinsic && intrinsic->id == XR_CORE_BUILTIN_ASSERT)
                return source_assert(ctx, node, &call, intrinsic, value);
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
                return source_expression(ctx, call.arguments[0], (SourceExpectedType){false, XR_XIR_UNIT, false}, &input) &&
                    source_string_conversion(ctx,node,input,XR_XIR_TYPED_CAST_TEXT,value);
            }
            if (source_text_same(ctx, NULL, name, "typeName")) {
                SourceValue input;
                if (call.arg_count != 1 || call.type_arg_count || !call.arguments ||
                    (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "typeName takes one value");
                SourceNode *argument = call.arguments[0];
                if (argument && source_is(argument, XR_HIR_NODE_NULL))
                    return source_string_literal(ctx, node, TYPE_NAME_NULL, strlen(TYPE_NAME_NULL), value);
                return source_expression(ctx, call.arguments[0], (SourceExpectedType){false, XR_XIR_UNIT, false}, &input) &&
                    source_type_name(ctx, node, input, value);
            }
            if (ctx->prelude_module==ctx->module+1 && source_text_same(ctx,node,name,"__contextCapture")) {
                if(call.arg_count || call.type_arg_count)
                    return source_fail(ctx,node,XR_XIR_BAD_TYPE,"context capture takes no arguments");
                return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONTEXT_CAPTURE,.type=XR_XIR_I64},value);
            }
            if (ctx->prelude_module==ctx->module+1 && source_text_same(ctx,node,name,"__taskLocalCurrent")) {
                if(call.arg_count!=1 || call.type_arg_count || !source_is(call.arguments[0], XR_HIR_NODE_THIS))
                    return source_fail(ctx,node,XR_XIR_BAD_TYPE,"task-local lookup requires its canonical receiver");
                SourceValue key;
                if(!expression(ctx,call.arguments[0],&key)) return false;
                return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_TASK_LOCAL_LOOKUP,.type=key.type,
                    .args={key.id,0}},value);
            }
            if (ctx->prelude_module==ctx->module+1 && source_text_same(ctx,node,name,"__weakUpgrade")) {
                if (call.arg_count != 1 || call.type_arg_count || !source_is(call.arguments[0], XR_HIR_NODE_THIS))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a weak upgrade requires its canonical receiver");
                SourceValue weak;
                XrXirType object = XR_XIR_UNIT;
                if (!expression(ctx, call.arguments[0], &weak)) return false;
                if (!xir_weak_type(&ctx->types, weak.type))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a weak upgrade requires its canonical receiver");
                return source_nullable_type(ctx, xr_xir_type_node(&ctx->types, weak.type)->nominal.arguments[0], &object) &&
                    source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_WEAK_UPGRADE, .type=object, .args={weak.id, 0}}, value);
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
    } else if (source_is_member(ctx, callee)) {
        SourceMemberAccessForm member = source_member_access_form(ctx, callee);
        if (source_json_space(ctx, callee))
            return source_library_member_call(ctx, node, NULL, (SourceSubstitution){0}, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (source_pointer_namespace(ctx,member.object)) return source_pointer_null_call(ctx,node,value);
        if (source_string_static_receiver(ctx,callee)) {
            const XrNativeMemberDeclaration *made = source_native_member(ctx,
                xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING), member.name);
            if (made && made->is_static && made->function)
                return source_library_member_call(ctx, node, NULL, (SourceSubstitution){0}, value);
            switch (made ? made->operation : XR_NATIVE_OPERATION_NONE) {
            case XR_NATIVE_OPERATION_STRING_FROM_UTF8: return source_from_utf8_call(ctx,node,value);
            case XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY: return source_from_utf8_lossy_call(ctx,node,value);
            case XR_NATIVE_OPERATION_STRING_FROM_RUNE: return source_string_from_rune_call(ctx,node,value);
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
        SourceName *base = source_is_name(member.object) ?
            visible_name(ctx, source_variable_form(ctx, member.object).name) : NULL;
        if (source_thread_spawn_callee(ctx, callee)) return source_thread_spawn(ctx, node, value);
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
                    return source_array_call(ctx, node, NULL, value);
            }
            if (xr_xir_type_is_nominal(&ctx->types, path_type)) {
                SourceName *ref_method = source_method_find(ctx, path_type, member.name);
                if (ref_method) {
                    const XrXirFunctionIdentity *identity = source_method_identity(ctx,node,ref_method);
                    if (!identity) return false;
                    if (identity->method_kind == XR_XIR_READ_METHOD &&
                        xr_xir_type_is_cell(&ctx->types,ctx->functions[ref_method->index].parameters[0]))
                        return source_ref_method_call(ctx, node, member.object, ref_method, value);
                }
            }
            if (!expression(ctx, member.object, &receiver)) return false;
            const XrXirTypedInterfaceView *view=source_interface_value(ctx,receiver.type);
            if(view)return source_interface_call(ctx,node,receiver,view,value);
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
                return source_enum_member_call(ctx, node, callee, receiver, XR_HIR_LIBRARY_TEXT, value);
            }
            if ((uint32_t)receiver.type >= XR_XIR_TYPE_PARAMETER_BASE &&
                (uint32_t)receiver.type < XR_XIR_TYPE_PARAMETER_LIMIT)
                return source_requirement_call(ctx,node,receiver,value);
            if (xr_xir_type_is_nominal(&ctx->types, receiver.type)) {
                SourceName *member_method = source_method_find(ctx, receiver.type, member.name);
                if (member_method) return source_method_call(ctx, node, receiver, NULL, member_method, value);
                if (!source_struct_get_value(ctx, callee, receiver, &indirect) || !source_callee_recorded(ctx, callee, indirect)) return false;
                indirect_ready = true;
            }
        }
    }
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (target && target->kind == SOURCE_NOMINAL) {
        if (call.type_arg_count < 0)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "invalid constructor type arguments");
        return source_constructor_call(ctx, node, binding, target, value);
    }
    if (target && target->kind == SOURCE_FUNCTION && !selected.method)
        return source_function_call(ctx,node,binding,target,value);
    if (target && target->kind == SOURCE_FUNCTION) {
        SourceDirectRequest direct = {.function=target->index,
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
        bool named = call.type_arg_count && source_is_name(callee);
        if (named && source_text_same(ctx, callee, source_variable_form(ctx, callee).name, "Thread"))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Thread has no constructor; start one with sys.Thread.spawn");
        if (named && source_text_same(ctx, callee, source_variable_form(ctx, callee).name, "Task"))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Task has no constructor; start one with go");
        /* What is called is checked first: it may not exist at all. */
        if (source_is_name(callee)) ctx->called_name = callee;
        if (!indirect_ready && !expression(ctx, callee, &indirect)) return false;
        if (call.type_arg_count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0357: a function value takes no type arguments");
        return source_indirect_call(ctx,node,indirect,value);
    }
    if (call.type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this function takes no type arguments");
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
        if (!source_expression(ctx, call.arguments[i], (SourceExpectedType){false, XR_XIR_UNIT, false}, &args[i])) return false;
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
    if (source_is(node, XR_HIR_NODE_RUNE))
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_RUNE,XR_XIR_RUNE,{0},{0},
            source_literal_form(ctx, node).raw_value.rune_val,{0}},value);
    if (source_is(node, XR_HIR_NODE_STRING))
        return source_string_literal(ctx, node, source_literal_form(ctx, node).raw_value.string_val,
            source_literal_form(ctx, node).string_length, value);
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0, 0}, {0, 0},
        node->row.data, {0}}, value);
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
        if (source_is(part, XR_HIR_NODE_STRING)) {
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
static XrXirTypedBooleanOperation source_boolean_operation(uint32_t operation) {
    return operation==XR_HIR_NOT?XR_XIR_TYPED_BOOLEAN_NOT:operation==XR_HIR_AND?XR_XIR_TYPED_BOOLEAN_AND:
        operation==XR_HIR_OR?XR_XIR_TYPED_BOOLEAN_OR:XR_XIR_TYPED_BOOLEAN_INVALID;
}
/* TESTED is the expression that gives OPERAND, or NULL for a loop without one. */
static bool source_boolean_check(SourceContext *ctx,SourceNode *node,SourceNode *tested,
    XrXirTypedBooleanOperation operation,SourceValue *operand,XrXirTypedBoolean *typed) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    XrXirTypedBooleanInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
        .operation=operation,.operand=operand->type};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_boolean_check(&ctx->types,&input,ctx->request,typed,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,tested?tested:node,status,reason);
    operand->type=typed->type;return true;
}
/* Negation has no conditional evaluation. */
static bool source_negation(SourceContext *ctx, SourceValue input, SourceValue *value) {
    SourceValue zero;
    return source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_CONST_BOOL, .type = XR_XIR_BOOL}, &zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_EQUAL, .type = XR_XIR_BOOL,
            .args = {input.id, zero.id}}, value);
}
static bool source_logic(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceValue left, place, right;
    const bool negation = source_operator(node) == XR_HIR_NOT;
    const SourceBinaryForm form = negation ? (SourceBinaryForm){.left = source_only(ctx, node)} : source_binary_form(ctx, node);
    if (!expression(ctx, form.left, &left)) return false;
    XrXirTypedBoolean typed;
    if (!source_boolean_check(ctx,node,form.left,source_boolean_operation(source_operator(node)),&left,&typed)) return false;
    if (negation) return source_negation(ctx, left, value);
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LOCAL_NEW, typed.type, {left.id, 0}, {0}, 0, {0}}, &place)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, rhs = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {left.id, 0}, {0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    if (!expression(ctx, form.right, &right)) return false;
    if (!source_boolean_check(ctx,node,form.right,typed.operation,&right,&typed)) return false;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {place.id, right.id}, {0}, 0, {0}}, NULL)) return false;
    uint32_t join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {join, 0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    bool conjunction = source_operator(node) == XR_HIR_AND;
    body->recipes[branch].instruction.targets[0] = conjunction ? rhs : join;
    body->recipes[branch].instruction.targets[1] = conjunction ? join : rhs;
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, typed.type, {place.id, 0}, {0}, 0, {0}}, value);
}
#include "xxir_source_condition.inc.c"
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
    /* Every integer type converts as i64 does. */
    const XrXirType operand=source_is_integer_parameter(ctx,input.type)?XR_XIR_I64:input.type;
    XrXirStatus status=xr_xir_typed_cast_check(&ctx->types,target,operand,ctx->request,&typed,&reason);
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
        return source_enum_display(ctx, node, input, value);
    if ((role==XR_XIR_TYPED_CAST_TEXT || role==XR_XIR_TYPED_CAST_INTERPOLATION) &&
        xr_xir_type_is_callable(&ctx->types,input.type) && !xr_xir_type_is_c_callable(&ctx->types,input.type)) {
        if (!source_evaluated_function(ctx,input))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"function display requires an evaluated function value");
        XrXirLiteral text=xr_xir_function_display();
        return source_string_literal(ctx,node,text.bytes,text.length,value);
    }
    if (input.type!=XR_XIR_UNIT && input.type!=XR_XIR_STRING && input.type!=XR_XIR_BOOL && input.type!=XR_XIR_RUNE &&
        !xr_xir_type_is_number(input.type) && !source_is_integer_parameter(ctx,input.type)) {
        /* Display reads an evaluated shared view. Only the owned snapshot
         * reaches the formatter. Its loan still ends at the original last use. */
        XrXirType owned;
        if (!source_copy_result_type(ctx,input.type,&owned)) return false;
        if (owned!=input.type &&
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RANGE_COPY,owned,{input.id},{0},0,{0}},&input))
            return false;
        XrXirStatus status=xir_display_type(&ctx->compile,&ctx->types,input.type,ctx->request);
        if (status!=XR_XIR_OK) {
            /* A context key is an identity, not its value; name the read the author meant. */
            if (status==XR_XIR_BAD_TYPE && source_context_key_type(ctx,input.type))
                return source_fail(ctx,node,status,"ContextKey has no display; read its value with .get()");
            return source_fail(ctx,node,status,"a value of this type cannot be shown as text");
        }
        XrXirType element = xr_xir_nullable_element(&ctx->types, input.type);
        if (element == XR_XIR_STRING || xr_xir_array_element(&ctx->types, element) == XR_XIR_U8)
            return source_library_value_call(ctx, node, XR_HIR_LIBRARY_TEXT, input, value);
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
    return source_method_call(ctx, call, input, NULL, method, value);
}

static bool source_explicit_cast(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceAsExprForm cast = source_as_expr_form(ctx, node);
    XrXirType type=XR_XIR_UNIT;SourceValue input;XrXirTypedCastTarget target;
    /* A safe scalar target needs a known dynamic source. Keep target
     * qualification ahead of evaluating its operand or reporting a read. */
    if (cast.is_safe) {
        SourceExpectedType operand;
        if (!source_known_type(ctx, cast.expr, &operand)) return false;
        if (operand.present && operand.type == XR_XIR_JSON_VALUE && !source_type(ctx, cast.type, &type)) return false;
    } else if (!source_type(ctx,cast.type,&type)) return false;
    const bool any=!cast.is_safe && source_is_integer_parameter(ctx,type);
    if(!source_cast_target(ctx,node,(XrXirTypedCastTargetInput){.role=XR_XIR_TYPED_CAST_EXPLICIT,
        .target=any?XR_XIR_I64:type,.safe=cast.is_safe},&target))return false;
    SourceExpectedType context={0};
    if(target.kind==XR_XIR_TYPED_CAST_NUMBER) {
        SourceInteger literal;
        if(!source_direct_integer(ctx,cast.expr,&literal))return false;
        XrXirTypedCastLiteralContext hint=xr_xir_typed_cast_literal_context(&target,literal.present,literal.negative,literal.magnitude);
        context=(SourceExpectedType){hint.present,hint.type,false};
    }
    if (!source_expression(ctx, cast.expr, context, &input)) return false;
    if (any) {
        XrXirTypedCast typed;
        const char *reason = NULL;
        const XrXirType operand = source_is_integer_parameter(ctx, input.type) ? XR_XIR_I64 : input.type;
        XrXirStatus status = xr_xir_typed_cast_check(&ctx->types, &target, operand, ctx->request, &typed, &reason);
        typed.target = type;
        return status == XR_XIR_OK ? source_recipe_record(ctx, xr_xir_typed_cast_instruction(&typed, input.id), value) :
            source_fail(ctx, node, status, reason);
    }
    return source_cast_emit(ctx, node, &target, input, value);
}
#include "xxir_source_binary_plan.inc.c"
static bool source_arithmetic(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceValue left, right;
    if (source_operator(node) == XR_HIR_NEGATE || source_operator(node) == XR_HIR_COMPLEMENT) {
        if (!expression(ctx, source_only(ctx, node), &right)) return false;
        XrXirSourceRange range=source_query_range(ctx,node,NULL);
        XrXirTypedUnaryInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
            .operation=source_operator(node) == XR_HIR_NEGATE?XR_XIR_TYPED_UNARY_NEGATE:XR_XIR_TYPED_UNARY_COMPLEMENT,.operand=right.type};
        XrXirTypedUnary typed;const char *reason=NULL;
        /* All bits of a type parameter are no digits that every integer type holds. */
        const bool any=source_operator(node) == XR_HIR_NEGATE && source_is_integer_parameter(ctx,right.type);
        if (any) input.operand=XR_XIR_I64;
        XrXirStatus status=xr_xir_typed_unary_check(&ctx->types,&input,ctx->request,&typed,&reason);
        if (any && status==XR_XIR_OK) typed.type=right.type;
        if (status == XR_XIR_BAD_TYPE && strcmp(reason, XR_XIR_MAY_BE_NULL))
            return source_fail_types(ctx, node, status, reason, right.type, NULL, right.type);
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason);
        if (source_constant_context(ctx) && xr_xir_type_is_number(right.type)) {
            XrXirConstantKey key;
            if (!source_collection_key(ctx, source_only(ctx, node), right, &key)) return false;
            if (key.kind == XR_XIR_KEY_SCALAR && xr_xir_float_bits(right.type)) {
                int64_t result;
                if (xr_xir_float_negative(right.type, xr_integer_signed_from_bits(key.bits), &result) != XR_XIR_RUN_OK)
                    return source_fail(ctx, node, XR_XIR_BAD_VALUE, "invalid constant floating-point negation");
                return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_FLOAT,.type=right.type,.immediate=result}, value);
            }
            XrXirInstruction written = {.op=XR_XIR_SUB_INT, .type=right.type, .immediate=XR_XIR_WRITTEN_NEGATION};
            if (key.kind == XR_XIR_KEY_SCALAR && source_operator(node) == XR_HIR_NEGATE &&
                source_constant_overflows(&written, right.type, right.type, 0, key.bits)) {
                SourceValue zero, unused;
                if (!source_recipe_record(ctx,xr_xir_typed_unary_seed_instruction(&typed),&zero) ||
                    !source_recipe_record(ctx,xr_xir_typed_unary_instruction(&typed,right.id,zero.id),&unused) ||
                    !source_constant_evaluated(ctx)) return false;
            }
            if (key.kind == XR_XIR_KEY_SCALAR)
                return source_constant_int(ctx, right.type, source_operator(node) == XR_HIR_NEGATE ?
                    UINT64_C(0) - key.bits : ~key.bits, value);
        }
        left=(SourceValue){0};
        if(typed.has_seed && !source_recipe_record(ctx,xr_xir_typed_unary_seed_instruction(&typed),&left))return false;
        return source_recipe_record(ctx,xr_xir_typed_unary_instruction(&typed,right.id,left.id),value);
    } else {
        const SourceBinaryForm form = source_binary_form(ctx, node);
        const bool absent = source_null_syntax(form.left);
        if (absent != source_null_syntax(form.right)) {
            if (source_operator(node) != XR_HIR_EQUAL && source_operator(node) != XR_HIR_UNEQUAL)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "null can only be compared with == and !=");
            return source_null_test(ctx, node, absent ? form.right : form.left, value);
        }
        XrXirTypedBinary binary;
        if (node->row.operator_call && !source_made(node) &&
            source_is(form.left, XR_HIR_NODE_TUPLE) && source_is(form.right, XR_HIR_NODE_TUPLE) &&
            (form.left->row.flags & form.right->row.flags & XR_HIR_FLAG_TUPLE_ARGUMENTS))
            return source_tuple_comparison(ctx, node, &form, value);
        if (!expression(ctx, form.left, &left) || !expression(ctx, form.right, &right)) return false;
        if (node->row.operator_call && !source_made(node))
            return source_comparison_call(ctx, node, left, right, value);
        if (!source_binary_check(ctx, node, source_operator(node), left.type, right.type, &binary)) return false;
        bool folded = false;
        if (source_constant_context(ctx) &&
            !source_constant_binary(ctx, node, &binary, left, right, value, &folded)) return false;
        return folded || source_binary_emit(ctx, &binary, left, right, value);
    }
}
#include "xxir_source_update.inc.c"
static bool source_conditional_check(SourceContext *ctx,SourceNode *node,XrXirType yes,XrXirType no,
    SourceExpectedType hint,XrXirTypedConditional *output) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    XrXirTypedConditionalInput input={.origin={source_origin(ctx, node),range.module,range.line,range.column,range.end_line,range.end_column},
        .yes=yes,.no=no,.expected=hint.type,.has_expected=hint.present,.inferred=hint.inferred,
        .argument=source_expression_argument(ctx,node),
        .interface_view=ctx->interface_values && hint.present && (yes!=hint.type || no!=hint.type)?
            source_interface_value(ctx,hint.type):NULL};
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirTypedConversionContext context={&ctx->compile,&ctx->types,&proof,ctx->request};
    const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_conditional_check(&context,&input,output,&reason);
    return status==XR_XIR_OK || source_fail(ctx,node,status,reason);
}
/* An arm takes the type of the place that the conditional stands in. An arm of
 * a call argument is that argument. */
static bool source_conditional_arm(SourceContext *ctx, const SourceNode *node, SourceNode *arm,
    SourceExpectedType expected, SourceValue *value) {
    const SourceExpression *argument = ctx->effect_argument;
    SourceExpression self = {.syntax = arm};
    if (argument && argument->owner == ctx->function && argument->syntax == node) {
        self.owner = ctx->function;
        self.argument = argument->argument;
        ctx->effect_argument = &self;
    }
    const bool built = source_expression_in(ctx, &self, expected, value);
    ctx->effect_argument = argument;
    return built;
}
static bool source_conditional(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    const SourceTernaryForm form = source_ternary_form(ctx, node);
    SourceValue yes, no;
    SourceBranchEnd *otherwise = NULL;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!source_context_or_known(ctx, node, &expected) ||
        !source_condition(ctx, node, form.condition, XR_XIR_TYPED_BOOLEAN_CONDITIONAL, &otherwise) ||
        !source_conditional_arm(ctx, node, form.true_expr, expected, &yes)) return false;
    uint32_t yes_end = body->current_block.identity, yes_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    uint32_t no_block = body->block_count;
    if (!begin_block(ctx) || !source_conditional_arm(ctx, node, form.false_expr, expected, &no)) return false;
    XrXirTypedConditional recipe;
    if (!source_conditional_check(ctx, node, yes.type, no.type, expected, &recipe) ||
        !source_conversion_emit(ctx, &recipe.no, &no)) return false;
    uint32_t no_end = body->current_block.identity, no_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    if (recipe.yes.kind!=XR_XIR_TYPED_CONVERSION_IDENTITY) {
        body->recipes[yes_jump].instruction.targets[0] = body->block_count;
        if (!begin_block(ctx) || !source_conversion_emit(ctx, &recipe.yes, &yes)) return false;
        yes_end = body->current_block.identity; yes_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    source_branch_arrive(ctx, otherwise, no_block);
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
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "only a declared function can be used as a function value");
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
    if (source_is(node, XR_HIR_NODE_SPECIALIZE)) {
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
            (!xr_xir_held_signature(&ctx->types, function->parameters[p]) &&
             xr_xir_type_holds_function(&ctx->types, parameters[p].type));
    }
    XrXirType result, error_type;
    if (!source_substitute(ctx,&arguments.substitution,function->result,0,&result) ||
        !source_substitute(ctx,&arguments.substitution,function->error_type,0,&error_type) ||
        !source_signature(ctx,parameters,count,result,error_type,&op.type)) return false;
    if ((ctx->identities[symbol->index].promises & XR_XIR_FUNCTION_REST) &&
        !source_signature_rest(ctx,&op.type)) return false;
    if (!source_reference_type(ctx, node, symbol->index, expected, &op.type)) return false;
    return source_type_arguments(ctx, node, arguments.substitution.types, arguments.count, &op) && source_recipe_record(ctx,op,value);
}
static bool source_explicit_reference(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    SourceNode *callee = source_function_ref_form(ctx, node).callee;
    SourceName *symbol = NULL, *binding = NULL;
    if (callee && source_is_name(callee)) {
        binding = symbol = visible_name(ctx,source_variable_form(ctx, callee).name);
        if (!symbol) binding = symbol = source_builtin_value(ctx, node, source_variable_form(ctx, callee).name);
    }
    else if (callee && source_is_member(ctx, callee)) {
        SourceName *json = source_json_function(ctx, callee);
        if (json) return source_function_value(ctx, node, json, json, expected, value);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        SourceMemberAccessForm member = source_member_access_form(ctx, callee);
        SourceName *base = source_is_name(member.object) ? visible_name(ctx,source_variable_form(ctx, member.object).name) : NULL;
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
static bool source_regex_literal(SourceContext *ctx, SourceNode *node, SourceValue *value);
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
    if (!optional) {
        SourceValue inputs[] = {{.id=other}, matches, {.id=found}, exact};
        return source_guard_close(ctx, &guard) && source_recipe_group(ctx,
            (XrXirInstruction){.op=XR_XIR_PHI,.type=matches.type}, inputs, 4, value);
    }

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
    bool null_target=check.type && source_type_kind(check.type) == XR_HIR_SYNTAX_NULL;
    XrXirType target=XR_XIR_UNIT;
    if (!null_target && !source_type(ctx,check.type,&target)) return false;
    SourceValue input;
    if (!expression(ctx, check.expr, &input)) return false;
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
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"`is` needs a value whose type is a union");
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
        "E0352: a union at module level starts with a value of its first class member; use the other members inside a function");
}
#define SOURCE_TYPE_AS_VALUE "E0352: this name is a type, not a value"
/* The test assertions that earlier releases spelled differently name their
 * replacement when nothing in scope declares the old spelling. */
static const char *source_undeclared_name(SourceContext *ctx, SourceNode *node) {
    static const struct { const char *name, *message; } retired[] = {
        {"assertEqual", "assertEqual does not exist; use expectEqual"},
        {"assertThrows", "assertThrows does not exist; use expectThrows"},
        {"assertPanics", "assertPanics does not exist; a test expects a panic with @test(panics: \"E0430\")"},
    };
    for (size_t i = 0; source_is_name(node) && i < sizeof(retired) / sizeof(*retired); ++i)
        if (source_text_same(ctx, node, source_variable_form(ctx, node).name, retired[i].name)) return retired[i].message;
    const uint32_t kind = source_is_name(node) ? source_definition(ctx, node)->kind : XR_HIR_DEF_NONE;
    if (kind == XR_HIR_DEF_BUILTIN_TYPE) {
        const char *refused = source_builtin_type_refused(ctx, source_written_name(ctx, node));
        return refused && !strcmp(refused, SOURCE_TYPE_ARGUMENTS_MISSING) ? refused : SOURCE_TYPE_AS_VALUE;
    }
    if (kind == XR_HIR_DEF_BINDING && source_definition(ctx, node)->flags & XR_HIR_DEF_BORROWED)
        return ctx->function == ctx->module ? "E0372: this name is used before its declaration" :
            "E0363: a function cannot use a name that the top level gave `ref`; pass it as an argument";
    return kind == XR_HIR_DEF_ALIAS || kind == XR_HIR_DEF_TYPE_PARAMETER ? SOURCE_TYPE_AS_VALUE :
        kind == XR_HIR_DEF_BUILTIN_FUNCTION ? "E0366: this built-in function can only be called" :
        "E0351: there is no value with this name here";
}
/* The name is declared, but nothing can be read from it where it is used. A
 * type reads no variable of the script, wherever the variable stands. */
static const char *source_unready_name(const SourceContext *ctx, const SourceNode *node, const SourceName *symbol) {
    const XrHirCaptures *captures = ctx->tree->captures;
    const XrHirDefinition *definition = captures && source_is_name(node) ? source_definition(ctx, node) : NULL;
    if (definition && definition->flags & XR_HIR_DEF_MUTABLE &&
        xr_hir_captures_from_type(captures, (XrHirId)(&node->row - ctx->tree->view.nodes) + 1, node->row.data))
        return "E0363: a type cannot use a `var` of the script; pass it in or keep it in a field";
    return symbol->kind == SOURCE_NOMINAL || symbol->kind == SOURCE_INTERFACE ? SOURCE_TYPE_AS_VALUE :
        symbol->kind == SOURCE_MODULE ? "E0352: this name is a module, not a value" :
        "E0372: this name is used before its declaration";
}
/* A type with written arguments: a declared one, or one that the language supplies. */
static bool source_construction(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    SourceName *binding = source_construction_name(ctx, node);
    if (binding) return source_constructor_new(ctx, node, binding, value);
    const char *name = source_new_expr_form(ctx, node).class_name;
    if (name && source_text_same(ctx, NULL, name, "Atomic"))
        return source_atomic_explicit_construct(ctx,node,value);
    if (name && source_text_same(ctx, NULL, name, "Channel"))
        return source_channel_explicit_construct(ctx,node,value);
    if (name && source_text_same(ctx, NULL, name, "Set"))
        return source_set_construct(ctx, node, context, value);
    if (name && source_text_same(ctx, NULL, name, "Map"))
        return source_hash_construct(ctx, node, value);
    return source_array_construct(ctx, node, value);
}
static bool source_member_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    SourceName *json = source_json_function(ctx, node);
    if (json) return source_function_value(ctx, node, json, json, context, value);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    SourceMemberAccessForm member = source_member_access_form(ctx, node);
    SourceName *base = source_is_name(member.object) ? visible_name(ctx, source_variable_form(ctx, member.object).name) : NULL;
    SourceTypeArguments arguments = {0};
    if (!base || base->kind != SOURCE_MODULE) return source_member_value(ctx, node, base, &arguments, context, value);
    if(!source_query_module_qualifier(ctx,node,base))return false;
    return source_imported_value(ctx, node, base, imported_declaration(ctx, base, member.name), context, value);
}
static bool source_name_is_function(const SourceContext *ctx, const SourceName *symbol) {
    return symbol->node && !symbol->is_parameter && source_item(ctx, symbol->node) == XR_HIR_DEF_FUNCTION &&
        xr_xir_callable_signature(&ctx->types, symbol->type);
}
/* A nested function that is read as a value becomes one like any other. */
static bool source_name_settle(SourceContext *ctx, SourceNode *node, SourceExpectedType context,
    SourceValue *value) {
    const XrXirTypeNode *place = context.present ? xr_xir_held_signature(&ctx->types, context.type) : NULL;
    const uint32_t thread = xr_xir_callable_signature(&ctx->types, value->type)->flags & XR_XIR_CALLABLE_THREAD;
    XrXirType settled = value->type;
    XrXirTypedConversion conversion;
    if (!source_reference_flags(ctx, thread, place, &settled)) return false;
    return settled == value->type || (source_conversion_plan(ctx, node, value->type,
        (SourceExpectedType){true, settled, false}, &conversion) && source_conversion_emit(ctx, &conversion, value));
}
static bool source_name_value(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    const bool named = source_is_name(node);
    const char *name = named ? source_variable_form(ctx, node).name : "this";
    SourceName *symbol = visible_name(ctx, name);
    if (!symbol && named) symbol = source_builtin_value(ctx, node, name);
    if (symbol && (symbol->kind == SOURCE_FUNCTION || symbol->kind == SOURCE_IMPORT))
        return source_imported_value(ctx, node, symbol, symbol, context, value);
    if (!source_name_ready(symbol))
        return source_fail(ctx, node, XR_XIR_BAD_VALUE, symbol ? source_unready_name(ctx, node, symbol) :
            source_undeclared_name(ctx, node));
    if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_READ)) return false;
    if (symbol->kind == SOURCE_UNIT_LOCAL)return source_binding_read(ctx,symbol,value);
    if (symbol->kind == SOURCE_LOCAL && symbol->construction) {
        if (xr_xir_type_is_class(&ctx->types,symbol->type)) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"`this` cannot be stored or passed on before the constructor has finished");
        return source_constructor_value(ctx,value);
    }
    if ((symbol->kind == SOURCE_SLOT || symbol->kind == SOURCE_CONSTANT) && source_constant_known(symbol))
        return source_constant_value(ctx, node, symbol, value);
    const SourceNarrowing known = source_narrowing(ctx, node, symbol);
    return source_binding_read(ctx, symbol, value) && (node == ctx->called_name ||
        !source_name_is_function(ctx, symbol) || source_name_settle(ctx, node, context, value)) &&
        source_narrow_value(ctx, node, known, value);
}
static bool source_name_assignment(SourceContext *ctx, SourceNode *node) {
    SourceName *symbol = visible_name(ctx, source_assignment_form(ctx, node).name);
    SourceValue assigned;
    if(!symbol)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0351: there is no value with this name here");
    const SourceNode *place = source_child(ctx, node, 0);
    if (place && source_is(place, XR_HIR_NODE_THIS) && !symbol->mutable)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, xr_xir_type_is_class(&ctx->types, symbol->type) ?
            "E0353: `this` is always the object that the method was called on; change its fields instead" :
            source_read_only(ctx, symbol));
    XrXirTypedBindingAction preparation;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_ASSIGN,(SourceValue){0},&preparation)||
        !source_hir_binding_emitted(ctx,&preparation,NULL,ctx->bodies[ctx->function].count))return false;
    if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_WRITE)) return false;
    if (!source_expression(ctx, source_assignment_form(ctx, node).value,
        (SourceExpectedType){true, symbol->type, symbol->inferred}, &assigned)) return false;
    if(symbol->kind==SOURCE_SLOT &&
        !source_module_union_storage(ctx,node,symbol->type,assigned.static_type)) return false;
    return symbol->kind == SOURCE_UNIT_LOCAL || source_binding_assign(ctx,node,symbol,assigned);
}
static bool source_call_kind(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    if (source_is_super_method_call(ctx, node)) return source_super_method(ctx, node, value);
    if (source_is_super_call(ctx, node)) return source_class_super(ctx, node, value);
    if (source_is_construction(ctx, node)) return source_construction(ctx, node, context, value);
    return source_call(ctx, node, context, value);
}
/* The compiler places the arguments of some calls itself, by their position.
 * Their names have to agree with it: one that nothing looked at would be
 * accepted whatever it says. */
static bool source_argument_names_agree(SourceContext *ctx, SourceNode *node) {
    const SourceArgumentRows rows = source_argument_rows(ctx, node);
    const SourceNode *callee = source_children(ctx, node)[0];
    const XrNativeMemberDeclaration *member = source_is_member(ctx, callee) ? ctx->call_member : NULL;
    if (member && !source_text_same(ctx, node, source_member_access_form(ctx, callee).name, member->name)) member = NULL;
    for (int a = 0; a < rows.count && ctx->diagnostic.status == XR_XIR_OK; ++a) {
        if (!rows.labels[a].name) continue;
        uint32_t p = 0;
        while (member && p < member->parameter_count &&
            !source_text_same(ctx, node, rows.labels[a].name, member->parameters[p].name)) ++p;
        if (member && p == (uint32_t)a) continue;
        return source_fail_at(ctx, rows.labels[a].span.line, rows.labels[a].span.column, XR_XIR_BAD_TYPE,
            !member ? "E0327: this call takes its arguments without names" :
            p == member->parameter_count ? "E0327: unknown named argument" :
            "E0327: this call takes its arguments in the order of its parameters");
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_call_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    const bool outer = ctx->argument_names_bound;
    const XrNativeMemberDeclaration *outer_member = ctx->call_member;
    ctx->argument_names_bound = false;
    ctx->call_member = NULL;
    const bool good = source_call_kind(ctx, node, context, value) &&
        (ctx->argument_names_bound || !source_argument_rows(ctx, node).labels || source_argument_names_agree(ctx, node));
    ctx->argument_names_bound = outer;
    ctx->call_member = outer_member;
    return good;
}
static bool expression_structural_body(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    switch (source_kind(node)) {
    case XR_HIR_NODE_TYPE_TEST: return source_is_expression(ctx,node,value);
    case XR_HIR_NODE_UNSAFE: return source_unsafe_expression(ctx,node,context,value);
    case XR_HIR_NODE_NULL:
        if(context.present && context.type==XR_XIR_JSON_VALUE)return source_json_null(ctx,node,value);
        return source_nullable_value(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_NULL,
            .has_expected=context.present,.expected=context.type},0,value);
    case XR_HIR_NODE_MAP:
        if (context.present && xr_xir_type_is_nullable(&ctx->types, context.type))
            context.type = xr_xir_nullable_element(&ctx->types, context.type);
        return source_map_literal(ctx, node, context, value);
    case XR_HIR_NODE_BYTES: return source_fixed_literal(ctx,node,value);
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_ARRAY_REPEAT:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type = xr_xir_nullable_element(&ctx->types,context.type);
        return source_array_literal(ctx, node, context, value);
    case XR_HIR_NODE_TUPLE:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type=xr_xir_nullable_element(&ctx->types,context.type);
        return source_tuple_literal(ctx,node,context,value);
    case XR_HIR_NODE_INDEX:
        return source_index_get(ctx, node, value);
    case XR_HIR_NODE_SLICE: return source_slice(ctx,node,context,value);
    case XR_HIR_NODE_RANGE: return source_range_value(ctx,node,value);
    case XR_HIR_NODE_BOOL: case XR_HIR_NODE_STRING: case XR_HIR_NODE_RUNE:
        return source_literal(ctx, node, value);
    case XR_HIR_NODE_CONCAT: return source_template(ctx, node, value);
    case XR_HIR_NODE_CHANNEL: return source_channel_context_construct(ctx,node,context,value);
    case XR_HIR_NODE_TYPE_NAME: return source_construction(ctx, node, context, value);
    case XR_HIR_NODE_CAST: return source_explicit_cast(ctx,node,value);
    case XR_HIR_NODE_TRY:
        return source_try_expr_form(ctx, node).asserts ? source_try_assert(ctx, node, context, value) :
            source_try_optional(ctx, node, context, value);
    case XR_HIR_NODE_CONDITIONAL: return source_conditional(ctx, node, context, value);
    case XR_HIR_NODE_MATCH: return source_match(ctx, node, context, !ctx->active_expression->statement, value);
    case XR_HIR_NODE_COMPTIME: return source_comptime_expression(ctx,node,context,value);
    case XR_HIR_NODE_REGEX: return source_regex_literal(ctx, node, value);
    case XR_HIR_NODE_COPY: return source_copy(ctx,node,context,value);
    case XR_HIR_NODE_MOVE: return source_move(ctx,node,value);
    case XR_HIR_NODE_CALL: return source_call_expression(ctx, node, context, value);
    case XR_HIR_NODE_OPTIONAL_BIND: return source_optional_bind(ctx, node, value);
    case XR_HIR_NODE_OPTIONAL_SCOPE: return source_optional_scope(ctx, node, value);
    case XR_HIR_NODE_GO: return source_go_call(ctx, node, value);
    case XR_HIR_NODE_AWAIT: return source_task_await(ctx, node, value);
    case XR_HIR_NODE_SPECIALIZE: return source_explicit_reference(ctx, node, context, value);
    case XR_HIR_NODE_CLOSURE:
        if (context.present && xr_xir_type_is_nullable(&ctx->types,context.type))
            context.type=xr_xir_nullable_element(&ctx->types,context.type);
        return source_closure(ctx, node, context, value);
    case XR_HIR_NODE_AGGREGATE: return source_struct_literal(ctx, node, value);
    case XR_HIR_NODE_VARIANT: return source_enum_literal(ctx, node, value);
    case XR_HIR_NODE_LOGICAL: case XR_HIR_NODE_UNARY: return source_logic(ctx, node, value);
    case XR_HIR_NODE_OPTIONAL_ELSE: return source_coalesce(ctx, node, context, value);
    case XR_HIR_NODE_OPTIONAL_FORCE: return source_force_unwrap(ctx, node, value);
    case XR_HIR_NODE_FIELD: case XR_HIR_NODE_REFERENCE:
        if (source_is_name(node)) return source_name_value(ctx, node, context, value);
        return source_member_expression(ctx, node, context, value);
    case XR_HIR_NODE_THIS: case XR_HIR_NODE_NAME: return source_name_value(ctx, node, context, value);
    default: return source_fail_syntax(ctx, node, "expression");
    }
}
/* Arithmetic chains retain only this dispatch frame, not every structural case. */
static bool expression_body(SourceContext *ctx,SourceNode *node,SourceExpectedType context,SourceValue *value) {
    if ((source_is(node, XR_HIR_NODE_BINARY)) ||
        source_operator(node) == XR_HIR_NEGATE || source_operator(node) == XR_HIR_COMPLEMENT)
        return source_arithmetic(ctx,node,value);
    return expression_structural_body(ctx,node,context,value);
}
static bool expression(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    return source_expression(ctx, node, (SourceExpectedType){false,XR_XIR_UNIT, false}, value);
}
#include "xxir_source_expression.inc.c"
#include "xxir_source_destructure.inc.c"
/* Assignment holds the whole RHS and every projected value before the first
 * existing binding is replaced. Discards never become writable names. */
static bool source_tuple_assignment_targets(SourceContext *ctx,SourceNode *node,SourceDestructurePlan *plan) {
    const SourceDestructure *pattern=source_destructure_assign_form(ctx, node).pattern;
    if (!pattern || !source_takes_tuple(pattern) || source_destructure_form(ctx, pattern).as.array.element_count<=0 ||
        (source_destructure_form(ctx, pattern).as.array.element_count && !source_destructure_form(ctx, pattern).as.array.elements))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"only a tuple pattern can stand on the left side of an assignment: (a, b) = value");
    plan->count=(uint32_t)source_destructure_form(ctx, pattern).as.array.element_count;
    plan->fields=plan->count?source_alloc(ctx,plan->count,sizeof(*plan->fields)):NULL;
    if (plan->count && !plan->fields) return false;
    for (uint32_t i=0;i<plan->count;++i) {
        if (!source_request_poll(ctx,node)) return false;
        const SourceDestructure *field=source_destructure_form(ctx, pattern).as.array.elements[i];
        if (!field || (!source_takes_name(field) && !source_takes_nothing(field)) ||
            (source_takes_name(field) && (!source_destructure_form(ctx, field).as.identifier.name || source_destructure_form(ctx, field).as.identifier.type)))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"an assignment to a tuple pattern takes only names and `_` inside the parentheses");
        plan->fields[i].pattern=field;
        if (source_takes_nothing(field)) continue;
        for (uint32_t j=0;j<i;++j) {
            if (!(j%64u) && !source_request_poll(ctx,node)) return false;
            const SourceName *prior=plan->fields[j].symbol;
            if (!prior) continue;
            if (source_text_same(ctx,node,prior->name,source_destructure_form(ctx, field).as.identifier.name))
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"one assignment cannot write the same variable twice");
        }
        SourceName *symbol=visible_name(ctx,source_destructure_form(ctx, field).as.identifier.name);
        if (!symbol) {
            char message[160];
            snprintf(message,sizeof(message),"E0351: there is no value with this name here: `%.80s`",
                source_destructure_form(ctx, field).as.identifier.name);
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
        }
        if (!symbol->mutable || symbol->construction || (symbol->kind!=SOURCE_LOCAL && symbol->kind!=SOURCE_SLOT))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0353: only a `var` can be changed here");
        plan->fields[i].symbol=symbol;
        XrXirTypedBindingAction preparation;
        if (!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_ASSIGN,(SourceValue){0},&preparation) ||
            !source_hir_binding_emitted(ctx,&preparation,NULL,ctx->bodies[ctx->function].count) ||
            !source_query_target_reference(ctx,source_destructure_range(ctx,field),symbol->declaration,XR_XIR_SOURCE_WRITE))
            return false;
    }
    return true;
}
static bool source_tuple_assignment_types(SourceContext *ctx,SourceNode *node,
    XrXirType tuple,const SourceDestructurePlan *plan) {
    XrXirStatus status=xr_xir_typed_tuple_arity(&ctx->types,tuple,plan->count,ctx->request,NULL);
    if (status!=XR_XIR_OK) return source_tuple_refused(ctx,node,status,tuple);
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
        if (field->symbol && !source_binding_assign(ctx,node,field->symbol,field->value)) return false;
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
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceFullExpression enclosing=body->expression;
    SourceNode *condition=source_if_stmt_form(ctx, node).condition;
    SourceBranchEnd *otherwise = NULL;
    if (!source_full_expression(ctx,condition,enclosing,true) ||
        !source_condition(ctx,node,condition,XR_XIR_TYPED_BOOLEAN_IF,&otherwise) ||
        !source_full_expression(ctx,condition,enclosing,false) ||
        !scoped_statement(ctx, source_if_stmt_form(ctx, node).then_branch)) return false;
    uint32_t yes_jump = UINT32_MAX, no_jump = UINT32_MAX;
    if (!ctx->returned) {
        yes_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t no = body->block_count;
    if (!begin_block(ctx)) return false;
    if (source_if_stmt_form(ctx, node).else_branch && !scoped_statement(ctx, source_if_stmt_form(ctx, node).else_branch)) return false;
    if (!ctx->returned) {
        no_jump = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    source_branch_arrive(ctx, otherwise, no);
    ctx->returned = yes_jump == UINT32_MAX && no_jump == UINT32_MAX;
    if (!ctx->returned) {
        uint32_t join = body->block_count;
        if (!begin_block(ctx)) return false;
        if (yes_jump != UINT32_MAX) body->recipes[yes_jump].instruction.targets[0] = join;
        if (no_jump != UINT32_MAX) body->recipes[no_jump].instruction.targets[0] = join;
    }
    return true;
}
static bool source_increment(SourceContext *ctx, SourceNode *node) {
    const char *name = source_inc_form(ctx, node).name;
    SourceName *symbol = visible_name(ctx, name);
    if(!symbol)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"increment requires a mutable integer binding");
    XrXirTypedBindingAction qualification;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_INCREMENT,(SourceValue){0},&qualification)||
        !source_hir_binding_emitted(ctx,&qualification,NULL,ctx->bodies[ctx->function].count))return false;
    if (!source_query_reference(ctx, node, symbol, symbol, XR_XIR_SOURCE_READ_WRITE)) return false;
    SourceValue old, one, result;
    if (!source_binding_read(ctx, symbol, &old) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, qualification.logical, {0}, {0}, 1, {0}}, &one) ||
        !source_recipe_record(ctx, (XrXirInstruction) {source_child(ctx, node, 1)->row.data == XR_HIR_ADD ? XR_XIR_ADD_INT : XR_XIR_SUB_INT, qualification.logical, {old.id, one.id}, {0}, XR_XIR_WRITTEN_OPERATOR, {0}}, &result)) return false;
    return source_binding_write(ctx, symbol, result);
}
/* Stores once and gives no value. The frame tells the code for the value which
 * assignment it belongs to. */
static bool source_assignment(SourceContext *ctx, SourceNode *node) {
    if (source_is(node, XR_HIR_NODE_DESTRUCTURE)) return source_tuple_assignment(ctx, node);
    if (source_is_step(node)) return source_increment(ctx, node);
    bool appended = false;
    if (!source_string_append_statement(ctx, node, &appended)) return false;
    if (appended) return true;
    const SourceExpression *outer = ctx->active_expression;
    const SourceExpression self = {.syntax = node, .owner = ctx->function, .statement = true,
        .parent = outer && outer->owner == ctx->function ? outer : NULL};
    ctx->active_expression = &self;
    const bool stored = source_writes_element(ctx, node) ? source_index_set(ctx, node) :
        source_is_compound(node) ? source_compound(ctx, node) :
        source_is_name_assignment(ctx, node) ? source_name_assignment(ctx, node) : source_struct_set(ctx, node);
    ctx->active_expression = outer;
    return stored;
}
/* An expression that stands as a statement: nothing takes its value. A send
 * answers with the message that it could not deliver, so its answer is not
 * dropped without a word. */
static bool source_dropped(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceExpression whole = {.syntax = node, .statement = true};
    if (!source_expression_in(ctx, &whole, (SourceExpectedType){0}, value)) return false;
    const XrXirTypeNode *outer = xr_xir_type_node(&ctx->types, value->type);
    const XrXirNominalNativeRecord *native = xr_xir_nominal_native_record(&ctx->types,
        outer && outer->kind == XR_XIR_TYPE_NULLABLE ? outer->element : value->type);
    if (native && (native->native_id == XR_NATIVE_DECLARATION_SEND_RESULT ||
        native->native_id == XR_NATIVE_DECLARATION_TRY_SEND_RESULT))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0706: this send may give its message back, and nothing reads the "
            "answer; read it with `match`, return it, or write `_ =` in front to drop the message");
    return true;
}
/* `_ = value` drops the value on purpose. */
static bool source_discard(SourceContext *ctx, SourceNode *node) {
    SourceValue value;
    if (!expression(ctx, source_only(ctx, node), &value)) return false;
    return value.type != XR_XIR_UNIT || source_fail(ctx, node, XR_XIR_BAD_TYPE,
        "E0207: this expression gives no value to drop; remove `_ =`");
}
static bool source_step(SourceContext *ctx, SourceNode *node) {
    if (!node) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    SourceFullExpression enclosing=ctx->bodies[ctx->function].expression;
    if (!source_full_expression(ctx,node,enclosing,true)) return false;
    SourceValue ignored;
    bool ok=source_is_assignment(node) ? source_assignment(ctx,node) :
        source_is(node, XR_HIR_NODE_DISCARD) ? source_discard(ctx,node) : source_dropped(ctx,node,&ignored);
    return ok && source_full_expression(ctx,node,enclosing,false);
}
/* What a function had before code that is built only to be checked. */
typedef struct SourceProbe { SourceFunction body; XrXirGeneric generic; bool returned; } SourceProbe;
static SourceProbe source_probe_here(const SourceContext *ctx) {
    return (SourceProbe){ctx->bodies[ctx->function], ctx->generics[ctx->function], ctx->returned};
}
static SourceProbe source_probe_begin(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    const SourceProbe probe = source_probe_here(ctx);
    /* Unreachable code leads to no handler, and adds no error to what the
     * handlers around it can receive. */
    body->error_context = NULL;
    body->catch_inference_boundary = body->local_handler;
    return probe;
}
/* Drops the code. The arrays that grew meanwhile keep their current owners, and
 * deferred checks own their spans, so live argument counts rewind. */
static bool source_probe_end(SourceContext *ctx, SourceProbe *probe, bool ok) {
    SourceFunction *body = &ctx->bodies[ctx->function], *saved = &probe->body;
    saved->recipe_storage = body->recipe_storage;
    if (ok) ok = source_hir_discard_to(ctx, saved->typed_projections);
    saved->operands = body->operands;
    saved->operand_capacity = body->operand_capacity;
    saved->debug_bindings = body->debug_bindings;
    saved->debug_binding_capacity = body->debug_binding_capacity;
    probe->generic.arguments = ctx->generics[ctx->function].arguments;
    saved->type_capacity = body->type_capacity;
    saved->pending_errors = body->pending_errors;
    saved->try_regions = body->try_regions;
    *body = *saved;
    ctx->generics[ctx->function] = probe->generic;
    ctx->returned = probe->returned;
    return ok;
}
static bool check_dead_step(SourceContext *ctx, SourceNode *node) {
    if (!node) return true;
    SourceProbe probe = source_probe_begin(ctx);
    return source_probe_end(ctx, &probe, begin_block(ctx) && source_step(ctx, node));
}
static bool patch_exits(SourceContext *ctx, SourcePatch *patch, uint32_t target) {
    for (; patch; patch = patch->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        ctx->bodies[ctx->function].recipes[patch->instruction].instruction.targets[0] = target;
    }
    return true;
}
static const char *source_loop_label(const SourceContext *ctx, const SourceNode *node) {
    if (source_is(node, XR_HIR_NODE_FOR_IN) || source_is_while(node)) return source_tree_text(ctx, node->row.data);
    return source_is_counted_loop(node) ? source_for_stmt_form(ctx, node).label : NULL;
}
static const char *source_loop_exit_label(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_BREAK) || source_is(node, XR_HIR_NODE_CONTINUE) ?
        source_break_stmt_form(ctx, node).label : NULL;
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
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"E0350: a loop around this one has the same label");
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_loop_exit_failure(SourceContext *ctx, SourceNode *node, bool cleanup, const char *label) {
    if (cleanup)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0395: defer cannot exit an enclosing loop outside its body");
    if (label)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, source_is(node, XR_HIR_NODE_BREAK) ?
            "E0304: this label does not name a loop around it" : "E0305: this label does not name a loop around it");
    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, source_is(node, XR_HIR_NODE_BREAK) ?
        "E0304: there is no loop around this `break`" : "E0305: there is no loop around this `continue`");
}
static bool source_loop(SourceContext *ctx, SourceNode *node, SourceNode *condition_node, SourceNode *loop_body, SourceNode *step) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t condition_block = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {condition_block, 0}, 0, {0}}, NULL) || !begin_block(ctx)) return false;
    SourceBranchEnd *otherwise = NULL;
    if (condition_node) {
        const SourceFullExpression enclosing=body->expression;
        if (!source_full_expression(ctx,condition_node,enclosing,true) ||
            !source_condition(ctx,node,condition_node,XR_XIR_TYPED_BOOLEAN_LOOP,&otherwise) ||
            !source_full_expression(ctx,condition_node,enclosing,false)) return false;
    } else {
        SourceValue always;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}}, &always) ||
            !source_branch_test(ctx, always, true, &otherwise)) return false;
    }
    SourceLoop loop = {.parent=ctx->loop,.frontier=body->frontier,.lexical_scope=body->typed_scope,
        .label=source_loop_label(ctx, node)};
    ctx->loop = &loop; ++body->turns;
    bool ok = scoped_statement(ctx, loop_body); ctx->loop = loop.parent; --body->turns;
    if (!ok) return false;
    if (!ctx->returned || loop.continues) {
        uint32_t next = step ? body->block_count : condition_block;
        if (!ctx->returned && !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {next, 0}, 0, {0}}, NULL)) return false;
        if (!patch_exits(ctx, loop.continues, next)) return false;
        if (step && (!begin_block(ctx) || !source_step(ctx, step) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {condition_block, 0}, 0, {0}}, NULL))) return false;
    } else if (!check_dead_step(ctx, step)) return false;
    uint32_t exit = body->block_count;
    if (!begin_block(ctx)) return false;
    source_branch_arrive(ctx, otherwise, exit);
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
    bool stop = source_is(node, XR_HIR_NODE_BREAK);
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
    SourceTypeRef *result = source_type_kind(action) == XR_HIR_SYNTAX_FUNCTION && source_type_ref_form(ctx, action).nchildren == 1 && source_type_ref_form(ctx, action).children ? source_type_ref_form(ctx, action).children[0] : NULL;
    if (!result || !source_is_type_name(result) || !source_type_ref_form(ctx, result).name || !source_text_same(ctx, NULL, source_type_ref_form(ctx, result).name, "R") || source_type_ref_form(ctx, result).nchildren)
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
        const XrHirAttribute *attribute = &decl.attributes[a];
        if (attribute->kind == ATTR_STRICT) continue; /* A promise about the body goes with any role. */
        if (identity->test_role)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "conflicting test attributes");
        switch (attribute->kind) {
        case ATTR_TEST: case ATTR_TEST_TIMEOUT: case ATTR_TEST_PANICS:
            identity->test_role = XR_XIR_TEST_ROLE_TEST; break;
        case ATTR_TEST_SKIP: identity->test_role = XR_XIR_TEST_ROLE_SKIP; break;
        case ATTR_BEFORE_ALL: identity->test_role = XR_XIR_TEST_ROLE_BEFORE_ALL; break;
        case ATTR_AFTER_ALL: identity->test_role = XR_XIR_TEST_ROLE_AFTER_ALL; break;
        case ATTR_BEFORE_EACH: identity->test_role = XR_XIR_TEST_ROLE_BEFORE_EACH; break;
        case ATTR_AFTER_EACH: identity->test_role = XR_XIR_TEST_ROLE_AFTER_EACH; break;
        case ATTR_NATIVE: case ATTR_BY_TYPE: continue;
        default: return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, "this function attribute");
        }
        if (attribute->kind != ATTR_TEST_TIMEOUT && attribute->timeout)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid test timeout");
        identity->test_timeout_milliseconds = attribute->timeout;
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
#include "xxir_source_type_selection.inc.c"
static bool source_package_c_declaration(SourceContext *ctx, SourceNode *node, XrXirFunctionIdentity *identity) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (!(decl.extern_flags & XR_EXTERN_UNSAFE_BLOCK))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declarations require unsafe extern \"C\"");
    const XrModuleIdentityAuthority *authority = &ctx->graph->specs[ctx->module].authority;
    const XrNativePackagePlan *package = ctx->native_package;
    if (!package || !package->valid || !package->root || !authority->physical_root ||
        authority->kind != XR_MODULE_IDENTITY_PROJECT || ctx->module != (uint32_t)ctx->graph->entry_index ||
        ctx->linkage_kind != XR_XIR_PROGRAM || !source_text_same(ctx, node, authority->physical_root, package->root))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this foreign function belongs to the native package of another project");
    const XrNativeUnit *image = NULL;
    const XrNativeUnit *source = xr_native_package_scalar_source(package, &image);
    if (!source)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "foreign declarations currently require a single C source with same-name symbols");
    if (image && (!decl.name || !xr_native_package_scalar_contract(package, source, decl.name, strlen(decl.name))))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a foreign declaration of this form is not supported");
    if (decl.extern_flags & XR_EXTERN_REENTERS)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "foreign reentry requires a verified callback bridge");
    if (!source_text_same(ctx, node, decl.extern_abi, "C") || decl.body || decl.type_param_count ||
        decl.is_unsafe || decl.attr_count ||
        decl.param_count != 1 || !decl.params || !decl.params[0] ||
        source_parameter_form(ctx, decl.params[0]).passing_mode != XR_PARAM_READ || source_parameter_form(ctx, decl.params[0]).is_rest || source_parameter_form(ctx, decl.params[0]).default_value)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "foreign declaration requires the C signature fn(value: i64) -> i64");
    identity->promises |= XR_XIR_FUNCTION_PACKAGE_C;
    if (!(decl.extern_flags & XR_EXTERN_SAFE)) identity->promises |= XR_XIR_FUNCTION_UNSAFE;
    identity->promises |= decl.thread;
    if (decl.extern_flags & XR_EXTERN_BLOCKS) identity->promises |= XR_XIR_FUNCTION_PACKAGE_C_BLOCKS;
    return true;
}

/* Whether the result of a declaration borrows from the parameter that its registry entry names. */
static bool source_native_lender(SourceContext *ctx, const SourceFunctionDeclForm *decl, const XrNativeEntry *entry) {
    if (!entry->lender) return !decl->borrow_origin_count;
    return decl->borrow_origin_count == 1 && decl->borrow_origins &&
        decl->borrow_origins[0].kind == AST_BORROW_ORIGIN_PARAM_NAME && entry->lender <= (uint32_t)decl->param_count &&
        source_text_same(ctx, NULL, source_tree_text(ctx, decl->borrow_origins[0].name), source_parameter_form(ctx, decl->params[entry->lender - 1]).name);
}

static bool source_any_default(const SourceContext *ctx, SourceParameter **params, int count) {
    for (int p = 0; p < count; ++p)
        if (source_parameter_form(ctx, params[p]).default_value) return true;
    return false;
}

/* The generated registry already holds every declaration of the library. */
static bool source_native_declaration(SourceContext *ctx, SourceNode *node, XrXirFunctionIdentity *identity) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (ctx->graph->specs[ctx->module].authority.kind != XR_MODULE_IDENTITY_STDLIB)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@native declares only functions of the standard library");
    /* A builtin declaration stands for an instruction and names no runtime entry. */
    if ((source_is_exported(ctx, node) && !(decl.native->flags & XR_NATIVE_ENTRY_BUILTIN)) ||
        decl.attr_count != 1 || decl.type_param_count ||
        source_any_default(ctx, decl.params, decl.param_count) || decl.throws_clause.type ||
        decl.is_unsafe ||
        (decl.thread == XR_XIR_FUNCTION_MAIN) != !!(decl.native->flags & XR_NATIVE_ENTRY_MAIN) ||
        decl.thread == XR_XIR_FUNCTION_PINNED)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "a @native function is private and has no other attribute, modifier or default value");
    const XrXirSourceModule *module = &ctx->modules[ctx->module];
    identity->native_callable = xr_native_entry_declaration(module->name, module->name_length, decl.name);
    if (!xir_native_suspends(identity->native_callable)) identity->promises |= XR_XIR_FUNCTION_NO_SUSPEND;
    const XrNativeEntry *entry = xr_native_entry(identity->native_callable);
    return (entry && entry->flags == decl.native->flags && source_native_lender(ctx, &decl, entry) &&
        source_text_same(ctx, node, source_tree_text(ctx, decl.native->text), entry->symbol)) || source_fail(ctx, node, XR_XIR_BAD_TYPE,
        "@native declaration differs from the generated native registry");
}

static bool declare_function(SourceContext *ctx, SourceNode *node, uint32_t index) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (decl.type_param_count < 0 || decl.type_param_count > 65536 || (decl.borrow_origin_count && !decl.native) ||
        (!decl.is_extern && !decl.body) || decl.param_count > 65536 || decl.param_count < 0)
        return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, "this function declaration syntax");
    XrXirFunctionIdentity identity = {.module = ctx->module, .exported = source_is_exported(ctx, node)};
    identity.promises |= decl.guarantees;
    if (decl.is_unsafe) identity.promises |= XR_XIR_FUNCTION_UNSAFE;
    if (!decl.is_extern) identity.promises |= decl.thread;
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
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0302: this name is declared twice");
        }
    }
    if (ctx->core_factory && index == 3 && !source_core_result_scope(ctx,node,index)) return false;
    body->parameters = decl.param_count ? source_alloc(ctx, (size_t) decl.param_count, sizeof(*body->parameters)) : NULL;
    if (decl.param_count && !body->parameters) return false;
    XrXirFunction *function = &ctx->functions[index];
    *function = (XrXirFunction) {decl.name, (uint32_t) source_text_size(ctx, decl.name), body->parameters,
        (uint32_t) decl.param_count, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0, XR_XIR_NEVER,0,NULL,0,NULL};
    if (!source_type(ctx, decl.return_type, &function->result) ||
        !source_error_clause_type(ctx, &decl.throws_clause, decl.guarantees, &function->error_type)) return false;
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
        if (!decl.is_extern && !source_callback_type(ctx, param, &body->parameters[i])) return false;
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
    if (!source_move_parameters(ctx,index,decl.params,(uint32_t)decl.param_count,0) ||
        !source_type_selection_declare(ctx,node,index) ||
        !source_generator_declaration(ctx,node,index,&identity,0)) return false;
    if ((source_definition(ctx, node)->flags & XR_HIR_DEF_COMPARE_FIELDS) &&
        !source_comparison_helper(ctx, node, function, &identity)) return false;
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
#include "xxir_source_function_inventory.inc.c"
#include "xxir_source_library.inc.c"
#include "xxir_source_outline.inc.c"
#include "xxir_source_exported_const.inc.c"
#include "xxir_source_history_receive.inc.c"
#include "xxir_source_declaration_storage.inc.c"
#include "xxir_source_entry.inc.c"

#include "xxir_source_internal_storage.inc.c"
#include "xxir_source_copyable.inc.c"
static bool collect_declarations(SourceContext *ctx) {
    uint32_t count = (uint32_t) ctx->graph->spec_count, functions = count + (ctx->linkage_kind == XR_XIR_PROGRAM), slots = 0, nominals = 0, interfaces = 0;
    uint32_t readers = ctx->repl_tail ? 1u : 0u, function_values=0;
    SourceClosureCount closures = {.ctx=ctx};
    if (!source_captures_read(ctx)) return false;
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
        if (!ast || !source_is(ast, XR_HIR_NODE_MODULE)) return source_fail(ctx, ast, XR_XIR_BAD_STRUCTURE, "parsed module required");
        if (!source_module_entry_check(ctx,ast) || !count_closures(ast,&closures)) return false;
        for (int i = 0; i < source_program_form(ctx, ast).count; ++i) {
            SourceNode *node = source_program_form(ctx, ast).statements[i];
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_item(ctx, node) == XR_HIR_DEF_FUNCTION) {
                ++functions;
                if(ctx->interactive && ctx->binding_readers && m==(uint32_t)ctx->graph->entry_index && !source_function_decl_form(ctx, node).type_param_count) {
                    if(readers==UINT32_MAX)return source_fail(ctx,node,XR_XIR_BUDGET,"function reader inventory exhausted");
                    ++readers;++function_values;
                }
            }
            if (source_item(ctx, node) == XR_HIR_DEF_INTERFACE) ++interfaces;
            if (source_item(ctx, node) == XR_HIR_DEF_STRUCT || source_item(ctx, node) == XR_HIR_DEF_CLASS || source_item(ctx, node) == XR_HIR_DEF_ENUM) ++nominals;
            if (source_item(ctx, node) == XR_HIR_DEF_STRUCT || source_item(ctx, node) == XR_HIR_DEF_CLASS || source_item(ctx, node) == XR_HIR_DEF_ENUM) {
                SourceNominalDeclaration declaration;
                if (!source_nominal_declaration(ctx,node,&declaration)) return false;
                if (functions > ctx->compile.limits.functions || declaration.method_count < 0 ||
                    (uint32_t)declaration.method_count > ctx->compile.limits.functions - functions)
                    return source_fail(ctx,node,XR_XIR_BUDGET,"method function budget exhausted");
                functions += (uint32_t)declaration.method_count;
            }
            if (source_item(ctx, node) == XR_HIR_DEF_STRUCT || source_item(ctx, node) == XR_HIR_DEF_CLASS) {
                SourceClassDeclForm decl = source_class_decl_form(ctx, node);
                for (int f = 0; f < decl.field_count; ++f) {
                    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                    if (source_item(ctx, decl.fields[f]) == XR_HIR_DEF_FIELD && source_field_decl_form(ctx, decl.fields[f]).initializer) {
                        if (functions >= ctx->compile.limits.functions)
                            return source_fail(ctx, node, XR_XIR_BUDGET, "field initializer function budget exhausted");
                        ++functions;
                    }
                }
            }
            if (source_is(node, XR_HIR_NODE_BIND) && !source_binding_is_local(ctx, m, &node->row)) {
                if (slots==UINT32_MAX) return source_fail(ctx,node,XR_XIR_BUDGET,"module binding inventory exhausted");
                ++slots;
                if (ctx->diagnostic.status!=XR_XIR_OK) return false;
                if (ctx->binding_readers && m==(uint32_t)ctx->graph->entry_index) {
                    uint32_t added=source_is_variable(ctx, node) ? 3u : 1u;
                    if (readers>UINT32_MAX-added) return source_fail(ctx,node,XR_XIR_BUDGET,"binding accessor inventory exhausted");
                    readers+=added;
                }
            }
            if(source_is_destructure_binding(node)) {
                SourceDestructurePlan plan={0};
                if (!source_destructure_pattern(ctx,node,&plan)) return false;
                if (plan.count>UINT32_MAX-slots)
                    return source_fail(ctx,node,XR_XIR_BUDGET,"module binding inventory exhausted");
                for (uint32_t f=0;f<plan.count;++f) slots+=!source_binding_is_local(ctx,m,&plan.fields[f].pattern->row);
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
    /* A source nominal can add a default constructor or an explicit
     * constructor's field helper. Only resolved fields decide the latter. */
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
            if (source_item(ctx, node) == XR_HIR_DEF_INTERFACE && !source_interface_declare(ctx,node)) return false;
            if (source_item(ctx, node) == XR_HIR_DEF_STRUCT && !source_struct_declare(ctx, node)) return false;
            if (source_item(ctx, node) == XR_HIR_DEF_CLASS && !source_class_declare(ctx,node)) return false;
            if (source_item(ctx, node) == XR_HIR_DEF_ENUM && !source_enum_declare(ctx, node)) return false;
            if (source_is(node, XR_HIR_NODE_IMPORT) && !declare_import(ctx, node)) return false;
        }
    }
    if (!source_library_metadata(ctx) || !source_history_bindings(ctx,true) || !source_bind_reexports(ctx)) return false;
    if (!source_internal_storage_declare(ctx) || !source_nominal_constraints(ctx) || !source_interface_constraints(ctx) ||
        !source_interface_signatures(ctx) || !source_struct_fields(ctx) || !source_enum_fields(ctx) ||
        !source_class_field_capabilities(ctx)) return false;
    if (!source_struct_defaultability(ctx)) return false;
    if (!source_history_dependencies(ctx) || !source_written_scopes(ctx)) return false;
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
            if (source_item(ctx, node) == XR_HIR_DEF_FUNCTION) { if (!declare_function(ctx, node, function++)) return false; }
            else if (source_is(node, XR_HIR_NODE_BIND)) {
                if (source_is_exported(ctx, node) && !source_exported_const_syntax(ctx,node))
                    return ctx->diagnostic.status==XR_XIR_OK ? source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"a mutable module variable cannot be exported") : false;
                uint32_t item;
                if (source_binding_is_local(ctx, m, &node->row)) {
                    if (!source_module_name_claim(ctx, m, source_var_decl_form(ctx, node).name, node, &item)) return false;
                    continue;
                }
                SourceName *symbol = add_module_name(ctx, m, source_var_decl_form(ctx, node).name, node);
                if (!symbol) return false;
                symbol->kind = SOURCE_SLOT; symbol->index = slot; symbol->module=m; symbol->mutable = !source_var_decl_form(ctx, node).is_const;
                if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_BINDING, 0, source_query_range(ctx, node, symbol->name))) return false;
                ctx->slots[slot++] = (XrXirSlot) {m, XR_XIR_UNIT, symbol->mutable};
            } else if(source_is_destructure_binding(node)) {
                SourceDestructurePlan plan={0};
                if (!source_destructure_pattern(ctx,node,&plan)) return false;
                for(uint32_t f=0;f<plan.count;++f) {
                    if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
                    const SourceDestructure *field=plan.fields[f].pattern;
                    if(source_is_exported(ctx, node)) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"a mutable module variable cannot be exported");
                    uint32_t item;
                    if(source_binding_is_local(ctx,m,&field->row)) {
                        if(!source_module_name_claim(ctx,m,source_destructure_form(ctx, field).as.identifier.name,node,&item))return false;
                        continue;
                    }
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
    if (!source_type_selections_bind(ctx)) return false;
    if (!source_nominal_methods(ctx, &function) || !source_class_stage_declarations(ctx,&function) || !source_struct_default_functions(ctx, &function) || !source_struct_constructors(ctx, &function) || !source_signatures_copyable(ctx, function) ||
        !source_argument_functions(ctx, &function) || function>ctx->first_closure ||
        ctx->first_closure-function!=ctx->nested_default_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "field initializer function inventory mismatch");
    ctx->next_nested_default=function;
    ctx->closure_limit = ctx->function_count - (ctx->linkage_kind == XR_XIR_PROGRAM);
    ctx->entry_function = ctx->linkage_kind == XR_XIR_PROGRAM ? ctx->function_count - 1 : UINT32_MAX;
    bool missing = false; /* names that imports ask for */
    for (uint32_t m = 0; m < count; ++m) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = m;
        for (SourceName *p = ctx->names[m]; p; p = p->next)
            if (p->kind == SOURCE_IMPORT && !source_import_selectors(ctx, p)) {
                if (!ctx->failed_name || !source_mistake_take(ctx, false)) return false;
                missing = true;
            }
    }
    if (missing) ctx->diagnostic = ctx->mistakes->first;
    return !missing;
}
#include "xxir_source_hashable.inc.c"
#include "xxir_source_implements.inc.c"
static bool finish_body(SourceContext *ctx) {
    /* A body without one of its statements is built only to read the others. */
    if (ctx->mistakes && !ctx->mistakes->complete && (ctx->function < (uint32_t)ctx->graph->spec_count ?
            source_is_partial(source_module_root(ctx, ctx->function)) : source_is_partial(ctx->bodies[ctx->function].node)))
        return true;
    XrXirFunction *function = &ctx->functions[ctx->function];
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!ctx->returned) {
        if (!(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR) &&
            function->result != XR_XIR_UNIT) return source_fail(ctx, body->node, XR_XIR_BAD_TYPE, "not every path through this function returns a value");
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_RETURN, XR_XIR_UNIT, {0, 0}, {0, 0}, 0, {0}}, NULL)) return false;
    }
    return source_region_emit(ctx,function,NULL);
}
typedef struct SourceCapture {
    struct SourceCapture *next;
    SourceName *source;
    uint32_t index;
    SourceLent lent;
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
/* Whether PLACE names a variable that the turns of a loop share and change. */
static bool source_turn_variable(const SourceContext *ctx, const SourceNode *place) {
    if (!source_is(place, XR_HIR_NODE_REFERENCE) || !place->row.data) return false;
    const XrHirDefinition *name = &ctx->tree->view.definitions[place->row.data - 1];
    return name->kind == XR_HIR_DEF_BINDING && (name->flags & XR_HIR_DEF_LOOP_HEAD) && (name->flags & XR_HIR_DEF_MUTABLE);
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
    /* A closure reads this constant by its declaration just as a named
     * function does. It has no use for the local that the script owns. */
    if (source->const_origin && (source->const_origin->kind == SOURCE_CONSTANT ||
            source->const_origin->constant_object.pending)) return true;
    for (SourceCapture *p = scan->captures; p; p = p->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (p->source == source) return true;
    }
    if (source->borrowed)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "E0363: a closure cannot use a name that was given `ref` yet; pass it as an argument, or give the closure a `copy`");
    if (source_type_holds_pointer(ctx, source->type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "E0383: a closure cannot capture a pointer, because nothing keeps its data alive");
    if (source->construction)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, xr_xir_type_is_class(&ctx->types, source->type) ?
            "a closure in a constructor cannot use `this`, because the instance is not complete yet" :
            "a closure in the constructor of a struct cannot use `this` yet");
    SourceCapture *capture = source_alloc(ctx, 1, sizeof(*capture));
    if (!capture) return false;
    XrHirLent lent;
    const SourceNode *place = source_is(node, XR_HIR_NODE_ASSIGN) || source_is(node, XR_HIR_NODE_UPDATE) ?
        source_child(ctx, node, 0) : node;
    *capture = (SourceCapture) {scan->captures, source,
        source->kind == SOURCE_UNIT_LOCAL ? UINT32_MAX : scan->count++,
        source_turn_variable(ctx, place) ? SOURCE_LENT_TURN :
        !xr_hir_tree_lent(&ctx->tree->view, source_row_ordinal(ctx, place) + 1, &lent) ? SOURCE_LENT_NOT :
            lent.parts ? SOURCE_LENT_ELEMENTS : SOURCE_LENT_WHOLE}; scan->captures = capture;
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
    if (source_is(node, XR_HIR_NODE_ALTERNATIVES)) {
        if (source_pattern_multi_form(scan->ctx, node).count<=0) return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"empty multi-pattern");
        return capture_pattern(scan,source_pattern_multi_form(scan->ctx, node).patterns[0],depth+1);
    }
    if (node->row.kind==XR_HIR_NODE_NAME) return capture_bind(scan,source_variable_form(scan->ctx, node).name,node);
    if (source_is(node, XR_HIR_NODE_TUPLE_SHAPE)) {
        int count=source_pattern_tuple_form(scan->ctx, node).count;
        SourceNode **patterns=source_pattern_tuple_form(scan->ctx, node).patterns;
        if (count<0 || (count && !patterns))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"product capture patterns are missing");
        for (int i=0;i<count;++i)
            if (!capture_pattern(scan,patterns[i],depth+1)) return false;
    }
    if (source_is(node, XR_HIR_NODE_ARRAY_SHAPE)) {
        SourcePatternArrayForm array = source_pattern_array_form(scan->ctx, node);
        if (array.count<0 || (array.count && !array.patterns))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"Array capture patterns are missing");
        for (int i=0;i<array.count;++i)
            if (!capture_pattern(scan,array.patterns[i],depth+1)) return false;
        if (array.rest_binding && !capture_bind(scan,array.rest_name,array.rest_binding)) return false;
    }
    if (source_is_variant_pattern(node)) {
        for (int i=0;i<source_pattern_adt_form(scan->ctx, node).count;++i)
            if (!capture_pattern(scan,source_pattern_adt_form(scan->ctx, node).patterns[i],depth+1)) return false;
    }
    return true;
}
/* The names that a destructuring assigns. */
static bool capture_assigned(SourceCaptureScan *scan, SourceNode *node) {
    const SourceDestructure *pattern=source_destructure_assign_form(scan->ctx, node).pattern;
    if (!pattern || !source_takes_tuple(pattern) || source_destructure_form(scan->ctx, pattern).as.array.element_count<0 ||
        (source_destructure_form(scan->ctx, pattern).as.array.element_count && !source_destructure_form(scan->ctx, pattern).as.array.elements))
        return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"capture needs a flat Tuple assignment");
    for (int i=0;i<source_destructure_form(scan->ctx, pattern).as.array.element_count;++i) {
        const SourceDestructure *field=source_destructure_form(scan->ctx, pattern).as.array.elements[i];
        if (!source_request_poll(scan->ctx,node)) return false;
        if (!field || (!source_takes_name(field) && !source_takes_nothing(field)) ||
            (source_takes_name(field) && (!source_destructure_form(scan->ctx, field).as.identifier.name || source_destructure_form(scan->ctx, field).as.identifier.type)))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"capture needs assignment names or discards");
        if (source_takes_name(field) &&
            !capture_name(scan,source_destructure_form(scan->ctx, field).as.identifier.name,node)) return false;
    }
    return true;
}
static bool capture_destructured(SourceCaptureScan *scan, SourceNode *node) {
    SourceDestructurePlan plan={0};
    if (!source_destructure_pattern(scan->ctx,node,&plan) ||
        !capture_scan(source_destructure_decl_form(scan->ctx, node).initializer,scan)) return false;
    for (uint32_t i=0;i<plan.count;++i)
        if (!capture_bind(scan,source_destructure_form(scan->ctx, plan.fields[i].pattern).as.identifier.name,node)) return false;
    return true;
}
static bool capture_counted_loop(SourceCaptureScan *scan, SourceNode *node) {
    SourceName *saved = scan->bound;
    SourceForStmtForm loop = source_for_stmt_form(scan->ctx, node);
    bool ok = capture_scan(loop.initializer, scan) && capture_scan(loop.condition, scan) &&
        capture_scope(scan, loop.body) && capture_scope(scan, loop.increment);
    scan->bound = saved; return ok;
}
static bool capture_children(SourceCaptureScan *scan, SourceNode *node) {
    switch (source_kind(node)) {
    case XR_HIR_NODE_COPY: return capture_scan(source_only(scan->ctx, node),scan);
    case XR_HIR_NODE_MOVE: return capture_scan(source_only(scan->ctx, node),scan);
    case XR_HIR_NODE_MATCH: {
        if (!capture_scan(source_match_expr_form(scan->ctx, node).expr,scan)) return false;
        SourceName *saved=scan->bound;
        for (int i=0;i<source_match_expr_form(scan->ctx, node).arm_count;++i) {
            SourceMatchArmForm arm = source_match_arm_form(scan->ctx, source_match_expr_form(scan->ctx, node).arms[i]);
            scan->bound=saved;
            if (!capture_pattern(scan,arm.pattern,0) || !capture_scan(arm.guard,scan) || !capture_scan(arm.body,scan)) return false;
        }
        scan->bound=saved; return true;
    }
    case XR_HIR_NODE_HANDLE: {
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
    case XR_HIR_NODE_THIS: return capture_name(scan, "this", node);
    case XR_HIR_NODE_CALL:
        if (source_is_super_method_call(scan->ctx, node) && !capture_name(scan, "this", node)) return false;
        break;
    case XR_HIR_NODE_REFERENCE:
        if (node->row.count) break;
        /* fallthrough */
    case XR_HIR_NODE_NAME: return capture_name(scan, source_variable_form(scan->ctx, node).name, node);
    case XR_HIR_NODE_ASSIGN:
        if (source_is_name_assignment(scan->ctx, node) && !capture_name(scan, source_assignment_form(scan->ctx, node).name, node)) return false;
        break;
    case XR_HIR_NODE_UPDATE:
        if (source_is_step(node)) return capture_name(scan, source_inc_form(scan->ctx, node).name, node);
        if (!source_compound_assignment_form(scan->ctx, node).object && source_compound_assignment_form(scan->ctx, node).name &&
            !capture_name(scan, source_compound_assignment_form(scan->ctx, node).name, node)) return false;
        break;
    case XR_HIR_NODE_BIND:
        return capture_scan(source_var_decl_form(scan->ctx, node).initializer, scan) && capture_bind(scan, source_var_decl_form(scan->ctx, node).name, node);
    case XR_HIR_NODE_DESTRUCTURE:
        if (source_is_destructure_binding(node)) return capture_destructured(scan, node);
        if (!capture_assigned(scan, node)) return false;
        break;
    case XR_HIR_NODE_BLOCK: {
        if (source_is_counted_loop(node)) return capture_counted_loop(scan, node);
        SourceName *saved = scan->bound;
        for (int i = 0; i < source_block_form(scan->ctx, node).count; ++i)
            if (!capture_scan(source_block_form(scan->ctx, node).statements[i], scan)) return false;
        scan->bound = saved; return true;
    }
    case XR_HIR_NODE_CLOSURE: case XR_HIR_NODE_FUNCTION: {
        if (source_is_member_function(scan->ctx, node)) break;
        SourceName *saved = scan->bound;
        bool declaration = source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION;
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
    case XR_HIR_NODE_IF:
        return capture_scan(source_if_stmt_form(scan->ctx, node).condition, scan) && capture_scope(scan, source_if_stmt_form(scan->ctx, node).then_branch) &&
            capture_scope(scan, source_if_stmt_form(scan->ctx, node).else_branch);
    case XR_HIR_NODE_LOOP:
        if (source_is_counted_loop(node)) return capture_counted_loop(scan, node);
        return capture_scan(source_while_stmt_form(scan->ctx, node).condition, scan) && capture_scope(scan, source_while_stmt_form(scan->ctx, node).body);
    case XR_HIR_NODE_FOR_IN: {
        SourceForInStmtForm loop = source_for_in_stmt_form(scan->ctx, node);
        if (!capture_scan(loop.collection, scan)) return false;
        SourceName *saved = scan->bound;
        bool ok = (source_text_same(scan->ctx, node, loop.item_name, "_") || capture_bind(scan,loop.item_name,node)) &&
            (!loop.is_keyvalue || source_text_same(scan->ctx, node, loop.value_name, "_") || capture_bind(scan,loop.value_name,node)) &&
            capture_scope(scan,loop.body);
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
    body->capture_count = scan->count;
    ctx->identities[ctx->function].capture_count = scan->count;
    body->capture_names = scan->count ? source_alloc(ctx,scan->count,sizeof(*body->capture_names)) : NULL;
    body->capture_lent = scan->count ? source_alloc(ctx,scan->count,sizeof(*body->capture_lent)) : NULL;
    if (scan->count && (!body->capture_names || !body->capture_lent)) return false;
    for (SourceCapture *p = scan->captures; p; p = p->next) {
        SourceName *symbol = add_name(ctx, &ctx->locals, p->source->name, node);
        if (!symbol) return false;
        symbol->kind = p->source->kind; symbol->index = p->index; symbol->type = p->source->type;
        symbol->mutable = p->source->mutable; symbol->inferred = p->source->inferred;
        symbol->direct_borrowed = p->source->direct_borrowed;
        symbol->captured = true;
        symbol->declared_const = p->source->declared_const;
        if (symbol->declared_const)
            symbol->const_origin = p->source->const_origin ? p->source->const_origin : p->source;
        symbol->declaration = p->source->declaration;
        if (symbol->kind == SOURCE_UNIT_LOCAL) {
            if(!source_hir_value_declared(ctx,node,symbol,(SourceValue){.id=UINT32_MAX,.type=XR_XIR_UNIT,.place={0}}))return false;
            continue;
        }
        body->capture_names[p->index] = p->source->name;
        body->capture_lent[p->index] = p->lent;
        /* A closure reaches a mutable binding of the function around it through a Cell. */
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
        if(inherited!=XR_XIR_OK)return source_fail(ctx,node,inherited,p->source->construction ?
            "a closure cannot use `this` before the constructor has finished" : "captured declaration binding receive failed");
    }
    return true;
}
#include "xxir_source_closure_parameters.inc.c"
/* Inside its own body a nested declaration is the closure value rebuilt from the
 * body's captures, so recursion needs no extra capture and no cell. */
static bool source_closure_self(SourceContext *ctx, SourceNode *node, const SourceCaptureScan *scan,
    uint32_t index, uint32_t target, XrXirType type) {
    SourceFunction *body = &ctx->bodies[index];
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
            .construction=false,.declaration=node==ctx->recursive_initializer?ctx->recursive_declaration:body->declaration,
            .inferred=false,.checked_library=false};
    ctx->locals = symbol;
    return source_hir_value_declared(ctx,node,symbol,self)&&source_hir_declared_function(ctx,node,symbol,self);
}
#include "xxir_source_generator_closure.inc.c"
static bool source_closure(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    const XrXirTypeNode *context = expected.present ? xr_xir_callable_signature(&ctx->types, expected.type) : NULL;
    if (expected.present && !context)
        return source_fail_types(ctx, node, XR_XIR_BAD_TYPE,
            "E0352: a function cannot be a value of the type that this place needs", expected.type, NULL, expected.type);
    if (context && (context->flags & XR_XIR_CALLABLE_C_ABI))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a CFn value is a function that a module declares, so it captures nothing");
    /* The node pool can grow while parameter annotations and the body are built.
     * Callable parameter storage is source-arena owned and does not relocate. */
    XrXirTypeNode context_copy = {0};
    if (context) { context_copy = *context; context = &context_copy; }
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if (decl.is_extern || !source_only_strict(decl.attributes, decl.attr_count) || decl.type_param_count ||
        decl.borrow_origin_count || !decl.body || decl.param_count < 0 || decl.param_count > 65536)
        return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE,
            decl.type_param_count ? "generic anonymous function syntax" : "this anonymous function syntax");
    if (context) {
        if (source_item(ctx, node) != XR_HIR_DEF_FUNCTION && (context->flags & XR_XIR_CALLABLE_REST))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"an ordinary closure cannot satisfy a rest function type");
        if (context->parameter_count != (uint32_t) decl.param_count)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0352: the function takes a different number of parameters than this place gives it");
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
    body->infers_result = source_is(node, XR_HIR_NODE_CLOSURE) && !decl.return_type && !context;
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
    declaration.name = source_item(ctx, node) == XR_HIR_DEF_FUNCTION?source_owned_text(ctx,decl.name):name;
    declaration.node = node;
    if(!declaration.name)return false;
    if (!source_query_declare(ctx, &declaration, XR_XIR_SOURCE_FUNCTION, ctx->bodies[outer].declaration,
        source_query_range(ctx, node, source_item(ctx, node) == XR_HIR_DEF_FUNCTION?decl.name:NULL))) return false;
    body->declaration = declaration.declaration;
    if (!source_query_syntax_role(ctx, body->declaration,
        source_item(ctx, node) == XR_HIR_DEF_FUNCTION?XR_XIR_SOURCE_SYNTAX_NAME:XR_XIR_SOURCE_SYNTAX_CLOSURE,0)) return false;
    /* An unnamed body carries an explicit internal upper bound, not a proof
     * of its source-level callable error contract. */
    ctx->functions[index] = (XrXirFunction) {name, (uint32_t) source_text_size(ctx, name), body->parameters,
        scan.count + (uint32_t) decl.param_count, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0,
        source_item(ctx, node) == XR_HIR_DEF_FUNCTION ? XR_XIR_NEVER : XR_XIR_ERROR,0,NULL,0,NULL};
    ctx->identities[index].module = ctx->module;
    ctx->identities[index].capture_owner = outer + 1;
    ctx->identities[index].nominal_owner = ctx->identities[outer].nominal_owner;
    ctx->identities[index].method_kind = ctx->identities[index].nominal_owner ? XR_XIR_MEMBER_HELPER : XR_XIR_NON_MEMBER;
    ctx->identities[index].promises = decl.guarantees | decl.thread;
    SourceName *locals = ctx->locals, *scope = ctx->scope;
    SourceLoop *loop = ctx->loop; bool returned = ctx->returned;
    ctx->function = index; ctx->locals = ctx->scope = NULL; ctx->loop = NULL; ctx->returned = false;
    XrXirType type = XR_XIR_UNIT;
    /* The program tree knows what the place of a closure leaves out. */
    const XrXirTypeNode *known = NULL;
    XrXirTypeNode own = {0};
    SourceExpectedType tree = {0};
    bool ok = context || !source_is(node, XR_HIR_NODE_CLOSURE) || source_known_type(ctx, node, &tree);
    if (tree.present && xr_xir_callable_signature(&ctx->types, tree.type)) {
        own = *xr_xir_callable_signature(&ctx->types, tree.type);
        if (own.parameter_count == (uint32_t)decl.param_count) known = &own;
    }
    ok = ok && closure_parameters(ctx, node, &scan, parameters, context ? context : known);
    if (ok && decl.throws_clause.type)
        ok = source_error_clause_type(ctx, &decl.throws_clause, decl.guarantees, &ctx->functions[index].error_type);
    else if (ok && source_is(node, XR_HIR_NODE_CLOSURE))
        ctx->functions[index].error_type = context ? context->element : known ? known->element :
            source_yields(ctx, node) ? XR_XIR_NEVER : XR_XIR_ERROR;
    if (ok) {
        if (decl.return_type) ok = source_type(ctx, decl.return_type, &ctx->functions[index].result);
        else if (context) ctx->functions[index].result = context->result;
        else if (known) ctx->functions[index].result = known->result;
        else body->open_result = body->infers_result;
    }
    /* A declaration states its result, so its signature is known before the body
     * and the body can name the function it belongs to. */
    uint32_t factory=index;
    if(ok) ok=source_generator_declaration(ctx,node,index,&ctx->identities[index],scan.count);
    if (ok && (ctx->identities[index].promises & XR_XIR_FUNCTION_GENERATOR))
        ok = source_generator_closure_factory(ctx, node, index, &factory);
    if(ok&&source_item(ctx, node) == XR_HIR_DEF_FUNCTION)ok=source_nested_argument_functions(ctx,factory);
    bool nested_function = source_item(ctx, node) == XR_HIR_DEF_FUNCTION;
    if (ok && (nested_function || scan.self_used)) {
        ok = source_signature(ctx, parameters, (uint32_t) decl.param_count, ctx->functions[factory].result,
            ctx->functions[factory].error_type, &type);
        if(ok&&(ctx->identities[factory].promises&XR_XIR_FUNCTION_REST))ok=source_signature_rest(ctx,&type);
        if (ok && scan.self_used) ok = source_closure_self(ctx, node, &scan, index, factory, type);
    }
    ok = ok &&
        statement(ctx, decl.body, false) && finish_body(ctx) &&
        (nested_function || !source_is_partial(node) || source_mistake_follows(ctx, node)) &&
        (nested_function || source_signature(ctx, parameters, (uint32_t) decl.param_count, ctx->functions[factory].result,
            ctx->functions[factory].error_type, &type));
    if(ok&&(ctx->identities[factory].promises&XR_XIR_FUNCTION_REST))ok=source_signature_rest(ctx,&type);
    /* The name of a nested function stands for the function until it is read as
     * a value: a call by the name sees what the function does. */
    const uint32_t thread = xir_thread_flags(ctx->identities[index].promises);
    if (ok && nested_function && thread) {
        XrXirTypeNode signature = *xr_xir_callable_signature(&ctx->types, type);
        signature.flags |= thread;
        ok = source_intern_type(ctx, signature, &type);
    }
    if (ok && !nested_function) ok = source_reference_flags(ctx, thread, context, &type);
    if (ok && context && (context->flags & XR_XIR_CALLABLE_SENDABLE))
        ok = source_captures_share(ctx, node, index, "a `sendable fn`", false);
    body=&ctx->bodies[index];
    if (ok && body->open_result && !context)
        ok = source_fail(ctx, node, XR_XIR_BAD_TYPE, "the program does not tell what this function returns; write its result type");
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
        query_declaration->failure = source_query_type(ctx, ctx->functions[factory].error_type);
        query_declaration->parameters = query_parameters; query_declaration->parameter_count = (uint32_t) decl.param_count;
        query_declaration->flags=ctx->identities[index].promises&XR_XIR_FUNCTION_REST?XR_XIR_SOURCE_DECL_REST:0;
        query_declaration->generic_parent = body->generic_owner;
        query_declaration->generic_parent_count = body->type_parameter_count;
        query_declaration->generic_parameter_count = body->type_parameter_count;
        query_declaration->generic_constraints = ctx->generics[index].constraints;
        query_declaration->type_parameter_kinds = ctx->generics[index].parameter_kinds;
    }
    ctx->function = outer; ctx->locals = locals; ctx->scope = scope; ctx->loop = loop; ctx->returned = returned;
    if (!ok) return false;
    for (SourceCapture *p = scan.captures; p; p = p->next) {
        if (p->source->kind == SOURCE_UNIT_LOCAL) continue;
        if (!p->source->mutable && xr_xir_type_is_fixed_array(&ctx->types, p->source->type)) {
            if (!source_binding_read(ctx, p->source, &captures[p->index])) return false;
        } else if (!p->source->mutable || p->source->direct_borrowed)
            captures[p->index] = (SourceValue) {.id=p->source->index, .type=p->source->type,.place={0}};
        else if (!source_binding_reference(ctx, p->source, &captures[p->index])) return false;
    }
    XrXirInstruction op = {XR_XIR_FUNCTION_REF, type, {0}, {0}, factory, {0}};
    uint32_t count = ctx->generics[index].parameter_count;
    XrXirType *types = count ? source_alloc(ctx, count, sizeof(*types)) : NULL;
    if (count && !types) return false;
    for (uint32_t i = 0; i < count; ++i) types[i] = (XrXirType) (XR_XIR_TYPE_PARAMETER_BASE + i);
    return source_type_arguments(ctx, node, types, count, &op) && source_recipe_group(ctx, op, captures, scan.count, value)&&
        source_hir_function_reference(ctx,node,factory,*value);
}
#include "xxir_source_array_spread.inc.c"
#include "xxir_source_pattern_array_tail.inc.c"
#include "xxir_source_string_value.inc.c"
#include "xxir_source_string_runes.inc.c"
#include "xxir_source_decimal.inc.c"
#include "xxir_source_set_construct.inc.c"
#include "xxir_source_core_throws.inc.c"
#include "xxir_source_comptime_expression.inc.c"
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
            "the errors this throws depend on the value being initialized");
    SourceEmissionScope saved=source_emission_scope(ctx);
    XrXirSourceDebugPoint debug_point=ctx->debug_point;
    uint32_t debug_function=ctx->debug_function,statement_outside=ctx->statement;
    ctx->statement=0;
    bool debug_entry=ctx->debug_entry,debug_jump_entry=ctx->debug_jump_entry,ok=false;
    ctx->function=function;ctx->module=ctx->bodies[function].module;ctx->depth=0;
    ctx->locals=ctx->scope=NULL;
    ctx->loop=NULL;ctx->returned=false;ctx->active_expression=NULL;ctx->effect_argument=NULL;
    ctx->type_scope=(SourceTypeScope){0};ctx->debug_function=UINT32_MAX;
    ctx->debug_entry=ctx->debug_jump_entry=false;
    ctx->bodies[function].initializer_state=SOURCE_INITIALIZER_PREPARING;
    ctx->bodies[function].initializer_seed=XR_XIR_NEVER;
    ++ctx->preparing_initializers;
    if (!source_request_poll(ctx,ctx->bodies[function].node)) goto done;
    SourceNode *node=ctx->bodies[function].node;
    if (node && (source_item(ctx, node) == XR_HIR_DEF_STRUCT || source_item(ctx, node) == XR_HIR_DEF_CLASS)) {
        if (!source_struct_constructor_body(ctx)) goto done;
    } else if (node && (ctx->bodies[function].default_expression || source_item(ctx, node) == XR_HIR_DEF_FIELD)) {
        SourceValue value;XrXirType result=ctx->functions[function].result;
        SourceNode *expression=ctx->bodies[function].default_expression ? ctx->bodies[function].default_expression :
            source_field_decl_form(ctx, node).initializer;
        if (!source_expression(ctx,expression,(SourceExpectedType){result!=XR_XIR_UNIT,result,false},&value) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{value.id,0},{0},0,{0}},NULL)) goto done;
        ctx->returned=true;
    } else {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"generated initialization body is missing");goto done;
    }
    if (!finish_body(ctx)) goto done;
    ctx->bodies[function].initializer_state=SOURCE_INITIALIZER_PREPARED;ok=true;
done:
    --ctx->preparing_initializers;ctx->statement=statement_outside;
    source_emission_restore(ctx,&saved);ctx->debug_point=debug_point;ctx->debug_function=debug_function;
    ctx->debug_entry=debug_entry;ctx->debug_jump_entry=debug_jump_entry;return ok;
}
static bool source_module_body(SourceContext *ctx, uint32_t module) {
    ctx->module = ctx->function = module;
    ctx->locals = ctx->scope = NULL; ctx->returned = false;
    const SourceProgramForm program = source_program_form(ctx, source_module_root(ctx, module));
    for (int i = 0; i < program.count; ++i) if (!statement(ctx, program.statements[i], true)) return false;
    return finish_body(ctx);
}
static bool source_function_body(SourceContext *ctx, uint32_t f) {
    if (ctx->bodies[f].infer_initializer) {
        return source_initialization_prepare(ctx,f);
    }
    ctx->function = f; ctx->module = ctx->bodies[f].module; ctx->returned = false;
    ctx->locals = ctx->scope = NULL;
    if (source_is_method(ctx, ctx->bodies[f].node)) {
        if (!(source_method_decl_form(ctx, ctx->bodies[f].node).is_constructor ? source_constructor_body(ctx) : source_method_body(ctx)) || !finish_body(ctx)) return false;
        return true;
    }
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, ctx->bodies[f].node);
    if (decl.is_extern) return true;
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
    return true;
}
#include "xxir_source_lent_value.inc.c"
#include "xxir_source_captures.inc.c"
static bool source_library_constants_check(SourceContext *ctx);
#include "xxir_source_threads.inc.c"
static bool build_bodies(SourceContext *ctx) {
    uint32_t count = (uint32_t) ctx->graph->spec_count;
    if (!source_applied_fields_all(ctx)) return false;
    if (!source_captures_open(ctx) || !source_threads_check(ctx)) return false;
    for (int t = 0; t < ctx->graph->topo_count; ++t) {
        if (!source_request_poll(ctx, NULL)) return false;
        ctx->module = ctx->function = (uint32_t) ctx->graph->topo_order[t];
        if(source_owned_checked(&ctx->graph->specs[ctx->module]))continue;
        if (!source_body_collect(ctx, ctx->module, source_module_body)) return false;
    }
    if (!source_captures_check(ctx) || !source_library_constants_check(ctx)) return false;
    for (uint32_t f = count; f < ctx->first_closure; ++f) {
        if (!source_request_poll(ctx, ctx->bodies[f].node)) return false;
        if(ctx->bodies[f].checked_library)continue;
        if (!source_body_collect(ctx, f, source_function_body)) return false;
    }
    if (!source_lent_values(ctx)) return false;
    if (ctx->mistakes && ctx->mistakes->site_count && !ctx->mistakes->complete) {
        ctx->mistakes->again = ctx->mistakes->complete = true;
        ctx->diagnostic = ctx->mistakes->first;
        return false;
    }
    if(ctx->next_nested_default!=ctx->first_closure)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"nested default declaration was not checked");
    if (ctx->next_closure != ctx->closure_limit)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"closure declaration was not checked");
    if (ctx->linkage_kind == XR_XIR_LIBRARY) return true;
    ctx->function = ctx->entry_function; ctx->module = (uint32_t) ctx->graph->entry_index;
    ctx->locals=ctx->scope=NULL;ctx->loop=NULL;
   ctx->returned=false;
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
