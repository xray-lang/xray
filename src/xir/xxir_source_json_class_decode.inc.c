/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Bind direct JSON class decoding to an ordinary explicit constructor. */
typedef struct SourceJsonDecodeClass {
    XrXirType type;
    uint32_t constructor;
    const uint32_t *parameters;
} SourceJsonDecodeClass;

struct SourceJsonClassSchema {
    struct SourceJsonClassSchema *next;
    SourceJsonDecodeClass plan;
};

typedef struct SourceJsonPendingRecord {
    XrXirType type;
    uint32_t count;
    SourceValue *fields;
    struct SourceJsonPendingRecord **children;
    const SourceJsonDecodeClass *class_plan;
    const struct SourceJsonPendingCollection *collection;
    const uint32_t *defaults;
    XrXirType nullable;
    SourceValue is_null, missing;
    bool *lifted;
    bool required_default;
} SourceJsonPendingRecord;

typedef struct SourceJsonClassReceiver {
    SourceContext *ctx;
    SourceNode *node;
    const XrXirProofContext *proof;
    SourceJsonClassSchema *classes;
} SourceJsonClassReceiver;

static bool source_initialization_prepare(SourceContext *, uint32_t);

/* Concrete parse expansions without a generic Decodable witness can share
 * the scalar default once the verified body proves the independent public
 * UnknownFields.Reject value. */
static bool source_json_class_parse_default(SourceContext *ctx, SourceNode *node, uint32_t parser) {
    const XrXirDefaultBinding *binding = NULL;
    if (!source_default_binding_get(ctx, node, parser, 1, &binding)) return false;
    if (!binding || binding->function >= ctx->function_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser lost its policy default");
    uint32_t helper = binding->function;
    if (!ctx->bodies[helper].checked_library && !source_initialization_prepare(ctx, helper)) return false;
    const XrXirFunction *declaration = &ctx->functions[parser];
    const XrXirFunction *function = &ctx->functions[helper];
    if (function->parameter_count || declaration->parameter_count != 2 ||
        function->result != declaration->parameters[1] || function->block_count != 1 ||
        !function->blocks || function->blocks[0].first || function->blocks[0].count != 2 ||
        function->instruction_count != 2 || !function->instructions || function->operand_count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser requires its constant Reject default");
    const XrXirInstruction *code = function->instructions;
    if (code[0].op != XR_XIR_ENUM_NEW || code[0].type != function->result || code[0].immediate ||
        code[0].args[0] || code[0].args[1] || code[1].op != XR_XIR_RETURN ||
        code[1].type != XR_XIR_UNIT || code[1].args[0] || code[1].args[1])
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser requires its constant Reject default");
    return true;
}

static bool source_json_receive_constructor(SourceContext *ctx, SourceNode *node, XrXirType type,
    const XrXirProofContext *proof, SourceJsonDecodeClass *plan) {
    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    XrXirStatus visibility = xr_xir_compile_type_access(&ctx->compile, proof->module, ctx->function, type);
    if (visibility != XR_XIR_OK)
        return source_fail(ctx, node, visibility, "JSON class decoding requires an accessible nominal type");
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[info.declaration];
    if (!(info.flags & XR_XIR_NOMINAL_DERIVE_JSON) || info.kind != XR_XIR_NOMINAL_CLASS ||
        info.argument_count || declaration->parameter_count || declaration->parent || declaration->native.native_id)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires a concrete @derive(JSON) class without a base class");
    const XrXirTypedNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    uint32_t index = defaults.constructor;
    if (!index || index >= ctx->function_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires an explicit constructor");
    const char *constructor_reason = "JSON class decoding requires an authentic constructor signature";
    XrXirStatus shape_status = xir_json_class_constructor_signature(proof->module, ctx->function, type, index,
        &constructor_reason);
    if (shape_status != XR_XIR_OK) return source_fail(ctx, node, shape_status, constructor_reason);
    if (defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class constructor parameters must match the declared fields");
    const XrXirFunction function = ctx->functions[index];

    XrXirTypedSignatureInput signature = {.family=XR_XIR_TYPED_CALL_CONSTRUCTOR,.function=index,.count=info.count};
    XrXirTypedCallDeclarationNames names = {0};
    XrXirStatus status = source_hir_call_names(ctx, &signature, &names);
    if (status != XR_XIR_OK)
        return source_fail(ctx, node, status, "JSON class decoding requires the declared constructor parameter names");
    if (names.count != info.count || (info.count && !names.parameters))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class decoding requires the declared constructor parameter names");
    /* One-to-one mapping from declaration field order to constructor order.
     * The name receiver supplies the same authority for source and Checked imports. */
    uint32_t *parameters = info.count ? source_alloc(ctx, info.count, sizeof(*parameters)) : NULL;
    if (info.count && !parameters) return false;
    for (uint32_t p = 0; p < info.count; ++p) {
        uint32_t field;
        const char *reason = NULL;
        XrXirTypedNominalField member;
        const XrXirDefaultBinding *binding = NULL;
        if (!source_request_poll(ctx, node)) return false;
        status = xr_xir_typed_body_nominal_find(ctx->typed_body, shape, names.parameters[p], ctx->request, &field, &reason);
        if (status != XR_XIR_OK)
            return source_fail(ctx, node, status, "JSON class constructor parameters must match the declared field names");
        if (field >= info.count)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class constructor field is outside its exact nominal shape");
        if (!source_hir_nominal_field(ctx, node, shape, field, &member) ||
            !source_default_binding_get(ctx, node, index, p, &binding)) return false;
        if (parameters[field] || function.parameters[p] != member.type || binding || defaults.fields[field] ||
            (member.flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED)))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON class constructor requires exact public fields without declaration defaults");
        parameters[field] = p + 1;
    }
    *plan = (SourceJsonDecodeClass){type,index,parameters};
    return true;
}

static XrXirStatus source_json_receive_class(void *owner, XrXirType type) {
    SourceJsonClassReceiver *receiver = owner;
    SourceContext *ctx = receiver->ctx;
    XrXirTypes types = ctx->types;
    SourceJsonClassSchema *schema = source_alloc(ctx, 1, sizeof(*schema));
    if (!schema || !source_json_receive_constructor(ctx, receiver->node, type, receiver->proof, &schema->plan))
        return ctx->diagnostic.status;
    if (types.nodes != ctx->types.nodes || types.count != ctx->types.count ||
        types.nominals != ctx->types.nominals) {
        source_fail(ctx, receiver->node, XR_XIR_BAD_STRUCTURE, "JSON class schema changed its proof type domain");
        return XR_XIR_BAD_STRUCTURE;
    }
    schema->next = receiver->classes;
    receiver->classes = schema;
    return XR_XIR_OK;
}

static bool source_json_concrete_schema(SourceContext *ctx, SourceNode *node, XrXirType type,
    const XrXirProofContext *proof, SourceJsonClassSchema **classes) {
    SourceJsonClassReceiver receiver = {.ctx=ctx,.node=node,.proof=proof};
    XrXirStatus status = xir_compile_json_constructor_schema(&ctx->compile, proof, type,
        source_json_receive_class, &receiver, ctx->request);
    if (status != XR_XIR_OK)
        return source_fail(ctx, node, status, "JSON record does not satisfy JSON.Decodable");
    *classes = receiver.classes;
    return true;
}

/* Resolve the nominal by its exact declaration ordinal. The caller alone
 * supplies visibility and the forwarder supplies no constructor authority. */
static uint32_t source_json_public_nominal_owner(const SourceContext *ctx, const XrXirModule *module,
    XrXirType schema, uint32_t caller) {
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, schema);
    if (!type || type->kind != XR_XIR_TYPE_NOMINAL || type->nominal.declaration >= ctx->nominals.count)
        return UINT32_MAX;
    uint32_t declaration = type->nominal.declaration;
    const SourceName *name = ctx->nominal_sources[declaration];
    if (!name || (name->module != caller && !ctx->nominals.declarations[declaration].exported))
        return UINT32_MAX;
    const XrXirJsonRecordReader owner = {name->module, 0, schema};
    if (!xir_json_record_reader_owns_result(module, &owner) ||
        !xr_xir_module_imports(module->declarations, caller, owner.module)) return UINT32_MAX;
    return owner.module;
}

static XrXirStatus source_json_class_argument(SourceContext *ctx, SourceNode *node,
    const XrXirProofContext *proof, uint32_t forwarder, uint32_t parameter, XrXirType type) {
    bool rest = xir_json_rest_forwarder_parameter(proof->module, forwarder) == parameter;
    XrXirType schema = xir_json_constructor_reader_schema(&ctx->types, type);
    bool materialized = schema && schema != type &&
        xir_json_class_materialized_parameter(proof->module, forwarder) == parameter;
    if (!ctx->json_parse_module || forwarder == ctx->json_parse.caller ||
        !schema || (rest && schema != type) || ctx->identities[ctx->function].nominal_owner ||
        (!rest && !materialized && (xir_json_class_forwarder_result_parameter(proof->module, forwarder) != parameter ||
            ctx->functions[forwarder].error_type != ctx->functions[ctx->json_parse.caller].error_type)) ||
        !xir_json_class_forwarder_access(proof->module, ctx->function, forwarder))
        return XR_XIR_UNSUPPORTED;
    bool exact_rest = rest && xir_json_rest_forwarder_body(proof->module, forwarder);
    if (ctx->functions[forwarder].block_count &&
        ((rest && !exact_rest) ||
            (materialized && !xir_json_class_materialized_forwarder(proof->module, forwarder)))) return XR_XIR_UNSUPPORTED;
    const XrXirJsonRecordReader owner = {ctx->identities[forwarder].module, 0, schema};
    if (schema != type) {
        if (source_json_public_nominal_owner(ctx, proof->module, schema, ctx->module) == UINT32_MAX)
            return XR_XIR_UNSUPPORTED;
    } else if (!xir_json_record_reader_owns_result(proof->module, &owner)) return XR_XIR_UNSUPPORTED;
    /* The retained rest operation can prepare its declaration-owned reader on
     * first use. Standalone lexical class reads require an existing reader. */
    if (!exact_rest && schema == type && owner.module != ctx->module && ctx->bodies[forwarder].checked_library) {
        const SourceJsonRecordReader *reader = ctx->json_record_readers;
        for (; reader; reader = reader->next) {
            if (!source_request_poll(ctx, node)) return ctx->diagnostic.status;
            if (reader->result != schema || reader->module != owner.module) continue;
            const XrXirFunction *body = &ctx->functions[reader->function];
            if (rest ? xir_json_with_rest_payload(&ctx->types, body->result) == type : body->result == type) break;
        }
        if (!reader) return XR_XIR_UNSUPPORTED;
    }
    SourceJsonClassSchema *classes = NULL;
    if (!source_json_concrete_schema(ctx, node, type, proof, &classes)) return ctx->diagnostic.status;
    return classes ? XR_XIR_OK : XR_XIR_UNSUPPORTED;
}

static const SourceJsonDecodeClass *source_json_find_class(const SourceJsonClassSchema *classes, XrXirType type) {
    for (const SourceJsonClassSchema *schema = classes; schema; schema = schema->next)
        if (schema->plan.type == type) return &schema->plan;
    return NULL;
}

static bool source_json_decode_class_call(SourceContext *ctx, SourceNode *node, SourceJsonDecodeClass plan,
    const SourceValue *fields, uint32_t count, SourceValue *output) {
    SourceValue *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if (count && !arguments) return false;
    SourceCallPlan call = {.family=SOURCE_CALL_CONSTRUCTOR,.declaration={.function=plan.constructor},
        .function_parameters=ctx->functions[plan.constructor].parameters};
    if (!source_hir_call_prepare(ctx, node, &call, count)) return false;
    for (uint32_t f = 0; f < count; ++f) {
        uint32_t parameter = plan.parameters[f] - 1;
        XrXirTypedCallUseInput access = {.kind=XR_XIR_TYPED_CALL_ACCESS,.formal=parameter,.argument=parameter,.access=XR_CALL_ARG_PLAIN};
        arguments[parameter] = fields[f];
        if (!source_request_poll(ctx, node) || !source_hir_call_use(ctx, node, &call, access, NULL, NULL))
            return false;
    }
    return source_constructor_emit(ctx, node,
        &(SourceConstructorEmission){plan.type,plan.constructor,count,arguments,call.signature}, output);
}

static bool source_json_decode_default_member(SourceContext *, SourceNode *, XrXirType, uint32_t, SourceValue *);

static bool source_json_decode_phi(SourceContext *ctx, uint32_t first_block, SourceValue first,
    uint32_t second_block, SourceValue second, SourceValue *output) {
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=first_block}, first, {.type=XR_XIR_UNIT,.id=second_block}, second};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=first.type}, inputs, 4, output);
}

typedef struct SourceJsonPendingJoin {
    struct SourceJsonPendingJoin *next;
    SourceValue *slot, absent;
    bool absent_true, absent_array;
} SourceJsonPendingJoin;

static bool source_json_pending_slot(SourceContext *ctx, SourceValue *slot, bool absent_true, bool wrap,
    SourceJsonPendingJoin **joins) {
    SourceJsonPendingJoin *entry = source_alloc(ctx, 1, sizeof(*entry));
    if (!entry) return false;
    if (wrap) {
        XrXirType type;
        if (!source_nullable_type(ctx, slot->type, &type) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=type,
                .args={slot->id}}, slot)) return false;
    }
    *entry = (SourceJsonPendingJoin){.next=*joins,.slot=slot,.absent_true=absent_true};
    *joins = entry;
    return true;
}

/* Carry validated leaves through optional branches with one nullable layer.
 * Inner presence tests stay available, including when an outer branch was skipped. */
static bool source_json_pending_fields(SourceContext *ctx, SourceNode *node, SourceJsonPendingRecord *record,
    SourceJsonPendingJoin **joins) {
    if (record->nullable && !source_json_pending_slot(ctx, &record->is_null, true, false, joins)) return false;
    if (record->missing.type == XR_XIR_BOOL && !source_json_pending_slot(ctx, &record->missing, true, false, joins))
        return false;
    if (record->collection) {
        /* The staged buffers are private and read only on the field's present edge.
         * Keep their exact Array type at the join, with empty inactive buffers. */
        for (uint32_t f = 0; f < record->count; ++f) {
            if (!source_request_poll(ctx, node) ||
                !source_json_pending_slot(ctx, &record->fields[f], false, false, joins)) return false;
            (*joins)->absent_array = true;
        }
        return true;
    }
    if (record->count && !record->lifted) {
        record->lifted = source_alloc(ctx, record->count, sizeof(*record->lifted));
        if (!record->lifted) return false;
    }
    for (uint32_t f = 0; f < record->count; ++f) {
        if (!source_request_poll(ctx, node)) return false;
        if (record->children[f]) {
            if (!source_json_pending_fields(ctx, node, record->children[f], joins)) return false;
            continue;
        }
        bool wrap = !xr_xir_type_is_nullable(&ctx->types, record->fields[f].type);
        if (!source_json_pending_slot(ctx, &record->fields[f], false, wrap, joins)) return false;
        record->lifted[f] |= wrap;
    }
    return true;
}

static bool source_json_stage_optional(SourceContext *ctx, SourceNode *node, SourceGuard guard,
    XrXirType type, SourceValue is_null, SourceJsonPendingRecord *record) {
    if (!record || (!record->class_plan && !record->collection && !xr_xir_type_is_struct(&ctx->types, record->type)) || record->nullable ||
        xr_xir_nullable_element(&ctx->types, type) != record->type)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "nullable JSON nominal value lost its staged fields");
    SourceJsonPendingJoin *joins = NULL;
    if (!source_json_pending_fields(ctx, node, record, &joins)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t supplied = body->current_block.identity, supplied_jump = body->count;
    uint32_t omitted = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx)) return false;
    for (SourceJsonPendingJoin *entry = joins; entry; entry = entry->next) {
        if (!source_request_poll(ctx, node)) return false;
        if (entry->absent_array) {
            XrXirType array_type = entry->slot->type;
            XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array_type,.has_expected=true};
            if (!source_collection_construct(ctx, node, &literal, array_type, NULL, 0, 0, &entry->absent)) return false;
            continue;
        }
        XrXirInstruction empty = {.op=XR_XIR_NULLABLE_NONE,.type=entry->slot->type};
        if (entry->absent_true) empty = (XrXirInstruction){.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL,.immediate=1};
        if (!source_recipe_record(ctx, empty, &entry->absent)) return false;
    }
    uint32_t join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={join,0}}, NULL) ||
        !begin_block(ctx)) return false;
    body->recipes[guard.branch].instruction.targets[guard.when_false ? 0 : 1] = omitted;
    body->recipes[supplied_jump].instruction.targets[0] = join;
    for (SourceJsonPendingJoin *entry = joins; entry; entry = entry->next)
        if (!source_request_poll(ctx, node) ||
            !source_json_decode_phi(ctx, supplied, *entry->slot, omitted, entry->absent, entry->slot)) return false;
    record->nullable = type;
    record->is_null = is_null;
    return true;
}

static bool source_json_finish_record(SourceContext *, SourceNode *, const SourceJsonPendingRecord *, SourceValue *);
static bool source_json_finish_fields(SourceContext *, SourceNode *, const SourceJsonPendingRecord *, SourceValue *);
static bool source_json_finish_pending_collection(SourceContext *, SourceNode *, const SourceJsonPendingRecord *, SourceValue *);

static bool source_json_finish_required_default(SourceContext *ctx, SourceNode *node, XrXirType owner,
    uint32_t field, const SourceJsonPendingRecord *record, SourceValue *output) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, absent = body->block_count;
    SourceValue fallback, provided;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
            .args={record->is_null.id},.targets={absent,0}}, NULL) || !begin_block(ctx) ||
        !source_hir_nominal_helper(ctx, node, owner, field, &fallback, NULL)) return false;
    uint32_t absent_block = body->current_block.identity, absent_jump = body->count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;
    uint32_t present = body->block_count;
    if (!begin_block(ctx) || !source_json_finish_fields(ctx, node, record, &provided)) return false;
    uint32_t present_block = body->current_block.identity, present_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    body->recipes[branch].instruction.targets[1] = present;
    body->recipes[absent_jump].instruction.targets[0] = join;
    body->recipes[present_jump].instruction.targets[0] = join;
    return source_json_decode_phi(ctx, absent_block, fallback, present_block, provided, output);
}

static bool source_json_finish_child_default(SourceContext *ctx, SourceNode *node, XrXirType type,
    uint32_t field, SourceValue missing, SourceValue *slot) {
    if (missing.type != XR_XIR_BOOL)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class field default lost its omission test");
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t supplied = body->current_block.identity;
    SourceValue fallback;
    SourceGuard guard;
    if (!source_guard_open(ctx, missing, false, &guard) ||
        !source_hir_nominal_helper(ctx, node, type, field, &fallback, NULL)) return false;
    uint32_t omitted = body->current_block.identity;
    return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, supplied, *slot, omitted, fallback, slot);
}

static bool source_json_finish_fields(SourceContext *ctx, SourceNode *node,
    const SourceJsonPendingRecord *record, SourceValue *output) {
    for (uint32_t f = 0; f < record->count; ++f) {
        if (!source_request_poll(ctx, node)) return false;
        SourceValue *slot = &record->fields[f];
        if (record->children && record->children[f]) {
            if (!record->children[f]->required_default && !source_json_finish_record(ctx, node, record->children[f], slot))
                return false;
        } else if (record->lifted && record->lifted[f] &&
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,
                .type=xr_xir_nullable_element(&ctx->types, slot->type),.args={slot->id}}, slot)) return false;
    }
    for (uint32_t f = 0; record->defaults && f < record->count; ++f) {
        if (!source_request_poll(ctx, node)) return false;
        if (!record->defaults[f]) continue;
        const SourceJsonPendingRecord *child = record->children[f];
        SourceValue *slot = &record->fields[f];
        if (child && child->required_default) {
            if (!source_json_finish_required_default(ctx, node, record->type, f, child, slot)) return false;
        } else if (child) {
            if (!source_json_finish_child_default(ctx, node, record->type, f, child->missing, slot)) return false;
        } else if (!source_json_decode_default_member(ctx, node, record->type, f, slot)) return false;
    }
    if (record->collection) return source_json_finish_pending_collection(ctx, node, record, output);
    if (record->class_plan)
        return source_json_decode_class_call(ctx, node, *record->class_plan, record->fields, record->count, output);
    return source_hir_nominal_construct(ctx, node,
        &(SourceNominalEmission){record->type,0,record->fields,record->count}, output);
}

/* Only the input's success block may turn staged fields into class instances. */
static bool source_json_finish_record(SourceContext *ctx, SourceNode *node,
    const SourceJsonPendingRecord *record, SourceValue *output) {
    if (!record->nullable) return source_json_finish_fields(ctx, node, record, output);
    SourceValue absent, payload, present;
    SourceGuard guard;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=record->nullable}, &absent))
        return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t omitted = body->current_block.identity;
    if (!source_guard_open(ctx, record->is_null, true, &guard) ||
        !source_json_finish_fields(ctx, node, record, &payload) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=record->nullable,
            .args={payload.id}}, &present)) return false;
    uint32_t supplied = body->current_block.identity;
    return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, omitted, absent, supplied, present, output);
}
