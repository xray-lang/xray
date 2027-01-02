#include "../types/xty_native_opaque.h"
/* Builtin contract discovery supplies candidate IDs. Common signature and
 * obligation verification supplies their meaning, including conditional bounds. */
static bool source_hashable_marker(SourceContext *ctx,const SourceTypeRef *ref) {
    return ref && source_is_type_name(ref) && !source_type_ref_form(ctx, ref).nchildren && source_type_ref_form(ctx, ref).name &&
        source_predicate_marker(ctx,source_type_ref_form(ctx, ref).name)==XR_XIR_CONSTRAINT_HASHABLE;
}
static bool source_hashable_owner_marker(SourceContext *ctx,SourceName *owner,const SourceTypeRef *ref) {
    SourceTypeScope scope=ctx->type_scope;uint32_t module=ctx->module;
    SourceNominalDeclaration declaration;
    if(!source_nominal_declaration(ctx,owner->node,&declaration))return false;
    ctx->module=owner->module;
    ctx->type_scope=(SourceTypeScope){true,owner->node,declaration.parameters,
        (uint32_t)declaration.parameter_count,0};
    bool marker=source_hashable_marker(ctx,ref);
    ctx->type_scope=scope;ctx->module=module;return marker;
}
/* Operator punctuation has no entry in the method namespace. Read the
 * exact declaration selected by the owner, including a derived reader. */
static const SourceName *source_hashable_equality(SourceContext *ctx, SourceName *owner) {
    XrHirDefId id = source_item_signature(ctx, owner->node)->comparisons.equal;
    if (!id) return NULL;
    const XrHirDefinition *declaration = &ctx->tree->view.definitions[id - 1];
    if (declaration->kind == XR_HIR_DEF_FUNCTION && declaration->flags & XR_HIR_DEF_COMPARE_FIELDS)
        return source_tree_name(ctx, id);
    uint32_t item;
    return declaration->kind == XR_HIR_DEF_METHOD && declaration->operator_code == XR_HIR_EQUAL + 1 &&
        xr_hir_items_find_scope(ctx->items, declaration->module, declaration->origin, &item) ?
            xr_hir_items_binding(ctx->items, item) : NULL;
}

static bool source_hashable_missing(SourceContext *ctx, uint32_t d, XrXirStatus status) {
    SourceName *owner = ctx->nominal_sources[d];
    const XrXirNominalDeclaration *type = &ctx->nominals.declarations[d];
    const char *kind = type->kind == XR_XIR_NOMINAL_CLASS ? "Class" :
        type->kind == XR_XIR_NOMINAL_ENUM ? "Enum" : "Struct";
    const SourceName *hash = find_name(ctx, ctx->nominal_methods[d], "hash");
    const bool equality = source_hashable_equality(ctx, owner) != NULL;
    const bool method = hash && hash->kind == SOURCE_FUNCTION &&
        ctx->identities[hash->index].method_kind == XR_XIR_READ_METHOD &&
        ctx->identities[hash->index].member_access != XR_XIR_MEMBER_PRIVATE &&
        ctx->functions[hash->index].parameter_count == 1 && ctx->functions[hash->index].result == XR_XIR_I64 &&
        ctx->functions[hash->index].error_type == XR_XIR_NEVER;
    const char *missing = equality ? "hash() -> i64" : method ? "operator ==" : "operator == and hash() -> i64";
    char reason[sizeof(ctx->diagnostic.message)];
    if (source_format(ctx, reason, sizeof(reason), "E0375: %s '%s' implements Hashable but is missing %s",
            kind, owner->name, missing) != XR_DIAG_OK)
        return source_fail(ctx, owner->node, XR_XIR_BUDGET, "Hashable type name exceeds diagnostic capacity");
    return source_fail(ctx, owner->node, status, reason);
}
static bool source_hashable_fields(SourceContext *ctx, SourceName *owner, uint32_t method) {
    const XrXirNominalDeclaration *type = &ctx->nominals.declarations[owner->index];
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, method, 0}};
    const bool enumeration = type->kind == XR_XIR_NOMINAL_ENUM;
    const uint32_t names = enumeration ? type->variant_count : type->field_count;
    const uint32_t *members = enumeration ? ctx->nominal_variants[owner->index] : ctx->nominal_members[owner->index];
    for (uint32_t i = 0; i < names; ++i) {
        if (!source_request_poll(ctx, owner->node)) return false;
        const XrXirSourceDeclaration *decl = &ctx->query.declarations[members[i] - 1];
        if (source_text_same(ctx, NULL, decl->name, "hash")) {
            ctx->module = owner->module;
            return source_fail_position(ctx, owner->node, decl->range.line, decl->range.column, XR_XIR_BAD_TYPE,
                enumeration ? "E0212: enum method conflicts with variant" : "E0212: field and method names must be distinct");
        }
    }
    for (uint32_t f = 0; f < type->field_count; ++f) {
        if (!source_request_poll(ctx, owner->node)) return false;
        XrXirType field = type->fields[f].type;
        XrXirStatus status = xir_compile_type_markers_prove_controlled(&ctx->compile, &proof, field,
            XR_XIR_CONSTRAINT_HASHABLE, ctx->request);
        if (status == XR_XIR_OK) continue;
        if (status != XR_XIR_BAD_TYPE)
            return source_fail(ctx, owner->node, status, "cannot check field hash method");
        const uint32_t member = ctx->nominal_members[owner->index][f];
        const XrXirSourceDeclaration *decl = &ctx->query.declarations[member - 1];
        const char *kind = type->kind == XR_XIR_NOMINAL_CLASS ? "class" :
            type->kind == XR_XIR_NOMINAL_ENUM ? "enum" : "struct";
        char message[sizeof(ctx->diagnostic.message)];
        if (source_format(ctx, message, sizeof(message), "E0375: Derived Hash for %s '%s' cannot use field '%s' of type '",
                kind, owner->name, decl->name) != XR_DIAG_OK)
            return source_fail(ctx, owner->node, XR_XIR_BUDGET, "field name exceeds diagnostic capacity");
        SourceObligationText text = {message, strlen(message), sizeof(message) - 1};
        XrValueFormatSink sink = {&text, source_obligation_write};
        if (!source_type_text(ctx, sink, field, false)) source_obligation_text(sink, "?");
        source_obligation_text(sink, "'; field type must satisfy Hashable");
        message[text.used] = 0;
        ctx->module = owner->module;
        return source_fail_position(ctx, owner->node, decl->range.line, decl->range.column, status, message);
    }
    return true;
}

static bool source_hashable_prepare(SourceContext *ctx) {
    uint32_t capacity=ctx->nominals.count;
    for(SourceLibraryUnit *u=ctx->library_units;u;u=u->next) {
        if(u->hashable_witness_count>UINT32_MAX-capacity)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"Hashable candidate count exhausted");
        capacity+=u->hashable_witness_count;
    }
    XrXirHashableWitness *rows=capacity?source_alloc(ctx,capacity,sizeof(*rows)):NULL;
    bool *required=ctx->nominals.count?source_alloc(ctx,ctx->nominals.count,sizeof(*required)):NULL;
    if((capacity && !rows) || (ctx->nominals.count && !required))return false;
    uint32_t count=0;
    for(SourceLibraryUnit *u=ctx->library_units;u;u=u->next)
        for(uint32_t i=0;i<u->hashable_witness_count;++i)rows[count++]=u->hashable_witnesses[i];
    uint32_t saved_module=ctx->module;SourceTypeScope saved_scope=ctx->type_scope;
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        SourceName *owner=ctx->nominal_sources[d];
        if(owner->checked_library)continue;
        /* The storage classes have no source AST and no guest methods. */
        if(xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id))continue;
        SourceNominalDeclaration declaration;
        if(!source_nominal_declaration(ctx,owner->node,&declaration))return false;
        ctx->module=owner->module;
        ctx->type_scope=(SourceTypeScope){true,owner->node,declaration.parameters,
            (uint32_t)declaration.parameter_count,0};
        for(int i=0;i<declaration.interface_count;++i)
            if(source_hashable_marker(ctx,declaration.interfaces[i]))required[d]=true;
        SourceName *hash=find_name(ctx,ctx->nominal_methods[d],"hash");
        const XrHirDefId derived = source_item_signature(ctx, owner->node)->hash;
        if (derived) {
            if (hash) return source_fail(ctx, hash->node, XR_XIR_BAD_TYPE,
                "E0212: this type already derives 'hash'. Remove Hash or the written method");
            const SourceName *reader = source_tree_name(ctx, derived);
            if (!reader || reader->kind != SOURCE_FUNCTION)
                return source_fail(ctx, owner->node, XR_XIR_BAD_STRUCTURE, "the type has no generated hash method");
            hash = add_name(ctx, &ctx->nominal_methods[d], reader->name, reader->node);
            if (!hash) return false;
            hash->kind = SOURCE_FUNCTION;
            hash->module = owner->module;
            hash->index = reader->index;
            hash->declaration = reader->declaration;
        }
        const SourceName *equals=hash?source_hashable_equality(ctx,owner):NULL;
        if(!equals || equals->kind!=SOURCE_FUNCTION || hash->kind!=SOURCE_FUNCTION)continue;
        /* The witness gets the interface's effect obligation. The body
         * must prove it just as for a method of the interface. */
        const uint32_t previous=ctx->identities[hash->index].promises;
        ctx->identities[hash->index].promises|=XR_XIR_FUNCTION_NO_SUSPEND;
        XrXirHashableWitness candidate={owner->type,equals->index,hash->index};
        XrXirDeclarations declarations;
        XrXirModule module=source_module_view(ctx,&declarations);
        declarations.hashable_witnesses=&candidate;declarations.hashable_witness_count=1;
        XirMetadataDomain domain=xir_metadata_domain_from_module(&module);
        XirMetadataProofContext proof={&domain,{XR_XIR_CONTEXT_NOMINAL,d,0}};
        XrXirStatus status=xir_hashable_witness_read(&ctx->compile,&proof,owner->type,ctx->request);
        if(status==XR_XIR_OK)status=xr_xir_compile_method_signature_verify(&ctx->compile,&module,equals->index);
        if(status==XR_XIR_OK)status=xr_xir_compile_method_signature_verify(&ctx->compile,&module,hash->index);
        if(status==XR_XIR_OK)rows[count++]=candidate;
        else {
            ctx->identities[hash->index].promises=previous;
            if(status!=XR_XIR_BAD_TYPE)return source_fail(ctx,owner->node,status,"Hashable candidate signature could not be read");
        }
    }
    ctx->module=saved_module;ctx->type_scope=saved_scope;
    XrXirStatus status=xir_hashable_witnesses_sort(&ctx->compile,&ctx->types,rows,count,ctx->request);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"Hashable candidate order is invalid");
    ctx->hashable_witnesses=count?rows:NULL;ctx->hashable_witness_count=count;
    /* Real method requirements are goals, never facts. Remove optional
     * candidates with stronger bounds and recheck their dependants. */
    uint64_t attempts=ctx->compile.limits.instructions;
    for(uint32_t i=0;i<count;) {
        if(!attempts--)return source_fail(ctx,NULL,XR_XIR_BUDGET,"Hashable candidate proof budget exhausted");
        const XrXirTypeNode *n=xr_xir_type_node(&ctx->types,rows[i].nominal_type);
        XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
        XrXirProofContext proof={&module,xir_hashable_witness_context(&module,&rows[i])};
        status=xir_compile_type_markers_prove_controlled(&ctx->compile,&proof,rows[i].nominal_type,XR_XIR_CONSTRAINT_HASHABLE,ctx->request);
        if(status==XR_XIR_OK){++i;continue;}
        if(status!=XR_XIR_BAD_TYPE || required[n->nominal.declaration])
            return source_fail(ctx,ctx->nominal_sources[n->nominal.declaration]->node,status,"the type does not have the methods Hashable needs");
        XrXirFunctionIdentity *refused=&ctx->identities[rows[i].hash_function];
        const SourceNode *written=ctx->bodies[rows[i].hash_function].node;
        if(!written || !(source_definition(ctx,written)->flags & XR_HIR_DEF_NO_SUSPEND))
            refused->promises&=~XR_XIR_FUNCTION_NO_SUSPEND;
        for(uint32_t j=i+1;j<count;++j) {
            if(!attempts--)return source_fail(ctx,NULL,XR_XIR_BUDGET,"Hashable candidate removal budget exhausted");
            status=xir_receive_poll(ctx->request);if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"Hashable candidate removal interrupted");
            rows[j-1]=rows[j];
        }
        --count;ctx->hashable_witness_count=count;ctx->hashable_witnesses=count?rows:NULL;i=0;
    }
    /* Use the complete candidate set, including types declared after the
     * enclosing record. Refuse the field itself before checking helper bodies. */
    for (uint32_t d = 0; d < ctx->nominals.count; ++d) {
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library || !(ctx->nominals.declarations[d].flags & XR_XIR_NOMINAL_DERIVE_HASH)) continue;
        const SourceName *hash = find_name(ctx, ctx->nominal_methods[d], "hash");
        if (!hash || !source_hashable_fields(ctx, owner, hash->index)) return false;
    }
    for(uint32_t d=0;d<ctx->nominals.count;++d)if(required[d]) {
        XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
        XrXirProofContext proof={&module,{XR_XIR_CONTEXT_NOMINAL,d,0}};
        status=xir_compile_type_markers_prove_controlled(&ctx->compile,&proof,ctx->nominal_sources[d]->type,XR_XIR_CONSTRAINT_HASHABLE,ctx->request);
        if(status!=XR_XIR_OK)return source_hashable_missing(ctx,d,status);
    }
    return true;
}
