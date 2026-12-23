/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_context.inc.c - One Source construction and its owned semantic units
 *
 * KEY CONCEPT:
 *   Actual receiving maps outlive the temporary checker before storage admission.
 */
/* split, replace and replaceAll each own one throwing helper per module. */
enum { SOURCE_STRING_PATTERNS = 3 };
typedef struct SourceStringPattern {
    const char *name, *helper, *signature;
    XrNativeOperation operation;
    uint32_t parameters;
} SourceStringPattern;
static const SourceStringPattern source_string_patterns[SOURCE_STRING_PATTERNS]={
    {"split","$string_split%u","(text: string, separator: string) throws(StringPatternError) -> Array<string>",
        XR_NATIVE_OPERATION_STRING_SPLIT,2},
    {"replace","$string_replace%u","(text: string, search: string, replacement: string) throws(StringPatternError) -> string",
        XR_NATIVE_OPERATION_STRING_REPLACE,3},
    {"replaceAll","$string_replace_all%u","(text: string, search: string, replacement: string) throws(StringPatternError) -> string",
        XR_NATIVE_OPERATION_STRING_REPLACE_ALL,3},
};
typedef struct SourceReexport {
    struct SourceReexport *next;
    SourceNode *node;
    uint32_t *items;
} SourceReexport;
typedef struct SourceFunctionValue {
    struct SourceFunctionValue *next;
    SourceName *function, *value;
} SourceFunctionValue;
typedef struct SourceHistoryCorrespondence {
    const struct XrXirSourceHistoryUnit *unit;
    uint32_t *modules, *functions, *slots;
    XrXirType *types;
    uint32_t module_count, function_count, slot_count, type_count;
} SourceHistoryCorrespondence;
struct SourceSemanticEnvironment {
    XrModuleGraph *graph;
    SourceName **names, *symbols, **latest;
    SourceName *implicit_result;
    uint32_t module_count, symbol_count, latest_count;
    uint32_t *binding_reads, *binding_writes, *binding_pushes;
    uint32_t slot_count;
    SourceHistoryCorrespondence history;
};
typedef struct XrXirSourceHistoryUnit {
    const struct XrXirSourceGenerations *owner;
    uint64_t serial;
    const SourceSemanticEnvironment *semantic;
    const XrXirArtifact *checked;
    uint32_t entry_module;
    bool published;
    bool interactive;
} SourceHistoryUnit;
typedef struct SourceHistoryEdge { uint32_t from,to; } SourceHistoryEdge;

typedef struct SourceGeneratedDebug {
    struct SourceGeneratedDebug *next;
    XrXirSourceDebugFunction function;
} SourceGeneratedDebug;
typedef struct SourceHistoryReceive {
    const SourceHistoryUnit *unit;
    struct SourceLibraryMap *map;
    SourceName **symbols, **latest;
    SourceName *implicit_result;
    uint32_t latest_count;
    SourceHistoryEdge *edges;
    uint32_t edge_count, edge_capacity;
} SourceHistoryReceive;
typedef struct SourceImportedParameterNames {
    XrXirParameterNames row;
    bool present;
} SourceImportedParameterNames;

typedef struct SourceDecimalQuery {
    uint32_t declaration, parse, try_parse;
    uint32_t *producers; /* The throwing helper of each module. */
} SourceDecimalQuery;
/* Query arrays can move. Native member ordinals are local to their parent. */
typedef struct SourceHashDeclarations {
    uint32_t module, declaration;
    uint32_t *members;
} SourceHashDeclarations;
typedef struct SourceChannelDeclaration {
    uint32_t module, declaration, members[7];
} SourceChannelDeclaration;

typedef struct SourceJsonRecordReader {
    struct SourceJsonRecordReader *next;
    XrXirType result;
    uint32_t module, function;
} SourceJsonRecordReader;

struct SourceContext {
    XrModuleGraph *graph;
    SourceTree *tree; /* Of every module that the graph has; a derived context borrows it. */
    SourceNode **roots; /* What each module declares, when a stage reads less than the module says. */
    struct SourceEarlyInteger *early_integers;
    struct SourceLayoutIntegers *layout_integers;
    struct SourceContext *integer_parent;
    bool require_static_integer;
    SourceNode *integer_site;
    XrXirType integer_site_type;
    const XrNativePackagePlan *native_package; /* Borrowed for this project file check. */
    XrXirEscapeBuilder *escape_builder; /* Synchronous single-inventory lifetime observer. */
    XrXirEffects *semantic_prepare; /* Private numeric owner before lifetime relocation. */
    XrXirTypedBody *typed_body; /* Closed before this construction replaces its type view. */
    XrHirItems *items; /* Synchronous module namespace; never a persistent graph borrow. */
    XrFrontendReport *report; /* Sole transferred child failure, before this context retires. */
    XrXirLinkageKind linkage_kind;
    XrXirCompileContext compile;
    XrXirTarget target;
    /* Borrowed only by this synchronous construction, never semantic history. */
    XrCompileRequestControl *request;
    uint32_t remaining_blocks, remaining_instructions;
    /* One more than the value the latest generator call produced, directly
     * or through its factory; zero before any. produce admits exactly that
     * value as its source. */
    uint32_t fresh_iterator;
    XrXirSourceDiagnostic diagnostic;
    SourceMemory *memory,*retired_arrays;
    SourceName *name_block;
    uint8_t name_used, name_capacity;
    XrXirConstruction *construction;
    bool view_normalized;
    SourceSemanticEnvironment **semantic_output;
    const struct XrXirSourceHistoryUnit *history_input, *self_unit;
    struct SourceHistoryReceive *history;
    SourceLibraryUnit *library_units;
    SourceRootQuery *root_queries;
    SourceRootQuery **pending_root_queries;
    uint32_t pending_root_capacity;
    SourceGeneratedDebug *generated_debug;
    uint32_t generated_debug_count;
    SourceRootFlow *root_flow;
    const XrXirEffects *root_refinement;
    XrXirProvenance *effect_evidence;
    XrXirFunction *functions;
    SourceFunction *bodies;
    XrXirSourceModule *modules;
    XrXirFunctionIdentity *identities;
    XrXirGeneric *generics;
    XrXirTypes types;
    XrXirNominalTable nominals;
    SourceTypeScope type_scope;
    XrXirInterfaceTable interfaces;
    XrXirImplementationTable implementations;
    XrXirDefaultTable defaults;
    uint32_t default_capacity;
    bool implementations_ready, declarations_building;
    SourceName **interface_sources, **interface_members;
    uint32_t **interface_member_declarations;
    uint32_t **nominal_members, **nominal_variants;
    SourceName **nominal_sources, **nominal_methods;
    uint32_t type_capacity, nominal_capacity;
    uint32_t *type_slots, type_slot_count, types_indexed; /* One plus a type, found by its parts. */
    uint8_t *owner_kinds; /* By type: one plus what it owns, once asked. */
    uint32_t *owner_work, owner_kind_count;
    XrXirTypedInterfaceView *interface_values;
    uint32_t interface_value_first;
    XrXirSlot *slots;
    XrXirSlotFact *slot_facts;
    bool *slot_fact_present;
    XrXirLiteral *literals;
    XrXirMapLiteral *map_literals;
    uint32_t map_literal_count,map_literal_capacity;
    XrXirParameterNames *parameter_names;
    uint32_t parameter_name_count;
    XrXirHashableWitness *hashable_witnesses;
    uint32_t hashable_witness_count;
    SourceImportedParameterNames **imported_parameter_names;
    uint32_t imported_parameter_owner_count;
    SourceName **names, *locals, *scope;
    SourceReexport **reexports;
    XrXirTypeBindings type_bindings[XR_XIR_BIND_FAMILIES];
    uint32_t type_binding_capacity[XR_XIR_BIND_FAMILIES];
    SourceNode *recursive_initializer;
    SourceNode *binding_site;
    uint32_t constant_initializer_owner; /* Function ordinal + 1, during a constant-form initializer. */
    /* Only the exact operand of the active builtin len can elide a temporary String byte loan. */
    const SourceNode *byte_length_operand;
    const char *recursive_name;
    SourceFact *facts;
    SourceEpoch *epochs;
    uint64_t next_epoch;
    uint32_t flow_alternatives;
    uint32_t function_count, slot_count, literal_count, literal_capacity;
    uint32_t slot_capacity, function_value_capacity;
    uint32_t module_count, entry_function;
    bool core_factory, binding_readers;
    bool interactive, type_query;
    const char *module_scope;
    SourceNode *repl_tail;
    SourceName *repl_result;
    SourceFunctionValue *function_values;
    uint32_t *binding_reads, *binding_writes, *binding_pushes;
    SourceName *assertion, *expect, *expect_equal, *expect_throws;
    uint32_t *string_pattern_producers[SOURCE_STRING_PATTERNS];
    uint32_t first_closure, next_closure, closure_limit, function_capacity;
    uint32_t next_nested_default,nested_default_count;
    uint32_t function, module, depth;
    SourceComptimeSite *comptime_sites;
    const SourceInstanceBatch *instance_constants;
    const XrXirModule *literal_definition;
    const SourceComptimeSite *comptime_input;
    const XrXirTypes *comptime_input_types;
    SourceMaterialization *materializations,*materialization_tail;
    uint32_t materialization_begin,materialization_count;
    uint32_t comptime_capacity,comptime_count,comptime_matched;
    SourceExpressionPlan *active_expression;
    XrXirSourceDebugPoint debug_point;
    uint32_t debug_function;
    bool debug_entry, debug_jump_entry;
    SourceName **debug_names;
    uint32_t debug_name_capacity;
    /* This exact argument plan owns the pre-loss role, never its children. */
    SourceExpressionPlan *effect_argument;
    SourceLoop *loop;
    SourceTaskScope *task_scope;
    bool returned, has_generics, query_ready;
    bool call_observations;
    XrXirSourceView query;
    XrXirSourceSyntaxView syntax;
    XrXirSourceCalls calls;
    uint32_t call_capacity;
    uint32_t syntax_declaration_capacity, syntax_reference_capacity, syntax_marker_capacity;
    uint32_t declaration_capacity, reference_capacity, expression_capacity;
    uint32_t prelude_module; /* One-based actual graph index, zero when unused. */
    /* One-based owners of ordinary JSON namespace declarations. */
    uint32_t json_types_module, json_syntax_module, json_inspection_module, json_parse_module;
    uint32_t json_dynamic_module, json_encode_module, json_require_module, json_edit_module, json_merge_module, json_rest_module;
    XrXirJsonCodecSite json_parse;
    bool has_json_parse;
    SourceNode *json_parse_call;
    struct SourceJsonRecordReader *json_record_readers;
    uint32_t atomic_module, atomic_declaration, atomic_members[10];
    uint32_t task_module, task_declaration, task_members[3];
    uint32_t thread_module, thread_declaration, thread_members[2];
    SourceChannelDeclaration channel_constructor, sender, receiver;
    uint32_t iterator_module, iterator_declaration, iterator_members[3];
    uint32_t query_module_capacity, array_module, array_declaration, array_members[XR_NATIVE_OPERATION_COUNT], length_declaration;
    uint32_t string_module, string_declaration, string_members[24], string_static_members[4];
    SourceDecimalQuery i64_parse, f64_parse, bool_parse;
    SourceHashDeclarations map_declarations, set_declarations;
};
typedef struct SourceEmissionScope {
    uint32_t function,module,depth,alternatives;
    SourceName *locals,*scope;
    SourceFact *facts;
    SourceEpoch *epochs;
    SourceExpressionPlan *active,*argument;
    SourceLoop *loop;
    SourceTypeScope types;
    bool returned;
} SourceEmissionScope;
static SourceEmissionScope source_emission_scope(const SourceContext *ctx) {
    return (SourceEmissionScope){ctx->function,ctx->module,ctx->depth,ctx->flow_alternatives,
        ctx->locals,ctx->scope,ctx->facts,ctx->epochs,ctx->active_expression,ctx->effect_argument,
        ctx->loop,ctx->type_scope,ctx->returned};
}
static void source_emission_restore(SourceContext *ctx,const SourceEmissionScope *scope) {
    ctx->function=scope->function;ctx->module=scope->module;ctx->depth=scope->depth;
    ctx->flow_alternatives=scope->alternatives;ctx->locals=scope->locals;ctx->scope=scope->scope;
    ctx->facts=scope->facts;ctx->epochs=scope->epochs;ctx->active_expression=scope->active;
    ctx->effect_argument=scope->argument;ctx->loop=scope->loop;ctx->type_scope=scope->types;
    ctx->returned=scope->returned;
}
static const XrXirTypedInterfaceView *source_interface_value(const SourceContext *ctx,XrXirType type) {
    if(!ctx->interface_values)return NULL;
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
    if(!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->nominal.declaration<ctx->interface_value_first ||
        node->nominal.declaration>=ctx->nominals.count)return NULL;
    const XrXirTypedInterfaceView *view=&ctx->interface_values[node->nominal.declaration-ctx->interface_value_first];
    return view->type==type?view:NULL;
}
