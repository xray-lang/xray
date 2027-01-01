/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Binding producers retain declaration order while consuming typed actions. */
#include "xxir_source_recursive_binding.inc.c"
#include "xxir_source_borrowed_binding.inc.c"
/* A generation keeps its root bindings for later inputs, even when the
 * caller did not request reader functions. Only a standalone entry can
 * decide their lifetime from the uses in this input alone. */
static bool source_standalone_entry(const SourceContext *ctx, uint32_t module) {
    return ctx->linkage_kind == XR_XIR_PROGRAM && !ctx->self_unit && module == (uint32_t)ctx->graph->entry_index;
}

static bool source_binding(SourceContext *ctx, SourceNode *node, bool top) {
    SourceVarDeclForm decl = source_var_decl_form(ctx, node);
    if (decl.attr_count || (!decl.initializer && (decl.is_const || !decl.type_annotation)))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "binding needs an initializer or explicit mutable type and no attributes");
    SourceValue initial;
    bool pending = false;
    uint32_t declared = 0;
    XrXirType annotation = XR_XIR_UNIT;
    top = top && !source_binding_is_local(ctx, ctx->module, &node->row);
    SourceBorrowed borrowed = {0};
    if (decl.borrows) {
        if (top) return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "E0383: a name of a module cannot be given `ref`, because it would outlive the use of the place; do it in a function");
        if (!source_borrowed_binding(ctx, node, &decl, &borrowed)) return false;
        if (borrowed.declared) return true;
    }
    if (decl.type_annotation && !source_type(ctx, decl.type_annotation, &annotation)) return false;
    /* The variable of a module keeps its value, and what a `ref` names is also
     * written elsewhere, so the function type of both is settled. */
    bool settled = false;
    if (source_definition(ctx, node)->flags & (XR_HIR_DEF_MODULE_LEVEL | XR_HIR_DEF_REFERRED) && !decl.type_annotation) {
        settled = source_tree_type(ctx, source_definition(ctx, node)->value, 0, &annotation) &&
            xr_xir_callable_signature(&ctx->types, annotation);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (!settled) annotation = XR_XIR_UNIT;
    }
    if (borrowed.evaluated) initial = borrowed.value;
    else if (decl.initializer) {
        SourceNode *saved_initializer=ctx->recursive_initializer;
        const char *saved_name=ctx->recursive_name;
        SourceNode *saved_binding=ctx->binding_site;ctx->binding_site=node;
        bool recursive=!top && source_recursive_binding_readonly(ctx,node);
        const char *recursive_name=recursive?source_owned_text(ctx,decl.name):NULL;
        if(recursive&&!recursive_name)return false;
        /* The function uses the name before the binding has its value. */
        SourceName early={.node=node,.name=decl.name,.module=ctx->module,.mutable=!decl.is_const};
        if(recursive&&!source_query_declare(ctx,&early,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,
            source_query_range(ctx,node,decl.name)))return false;
        declared=early.declaration;
        const uint32_t saved_declaration=ctx->recursive_declaration;
        ctx->recursive_declaration=declared;
        ctx->recursive_initializer=recursive?decl.initializer:NULL;
        ctx->recursive_name=recursive_name;
        uint32_t saved_constant = ctx->constant_initializer_owner;
        const bool closed = decl.is_const && source_constant_tree(ctx, decl.initializer, 0, &pending);
        pending = closed && pending;
        ctx->constant_initializer_owner = closed && !pending ? ctx->function + 1 : 0;
        bool built=source_expression(ctx,decl.initializer,
            (SourceExpectedType){decl.type_annotation!=NULL || settled,annotation,settled},&initial);
        ctx->constant_initializer_owner = saved_constant;
        ctx->recursive_initializer=saved_initializer;ctx->recursive_name=saved_name;
        ctx->recursive_declaration=saved_declaration;
        ctx->binding_site=saved_binding;
        if(!built)return false;
    } else if (!source_default_value(ctx, node, annotation, &initial)) return false;
    if (top && decl.type_annotation &&
        !source_module_union_storage(ctx, node, annotation,
            decl.initializer ? initial.static_type : XR_XIR_UNIT)) return false;
    if (top && !decl.type_annotation) {
        XrXirType first=XR_XIR_UNIT;
        if (source_class_union_first_member(ctx, initial.type, &first))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,
                "E0352: a union at module level starts with a value of its first class member; use the other members inside a function");
    }

    XrXirConstantKey constant={0};
    SourceConstantObject object = {0};
    SourceStaticInteger integer = {0};
    bool has_static_integer = false;
    if(decl.is_const && decl.initializer) {
        if ((uint32_t)initial.type >= XR_XIR_CONSTRUCTED_TYPE_BASE)
            object = source_constant_object(ctx, decl.initializer, initial.type);
        /* Literal bytes and resolved aliases share the Source lifetime.
         * Publishing a slot fact owns a separate copy at that boundary. */
        if (!source_collection_key(ctx, decl.initializer, initial, &constant)) return false;
        if (!constant.kind && xr_xir_type_is_integer(initial.type))
            has_static_integer = source_fold_integer(ctx, decl.initializer, initial.type, &integer);
        object.pending = pending && initial.type != XR_XIR_UNIT && xir_settled_type(initial.type);
    }
    SourceName *symbol, *constant_name = NULL;
    if (top) {
        symbol = find_name(ctx, ctx->names[ctx->module], decl.name);
        if (!symbol || symbol->kind != SOURCE_SLOT || symbol->index >= ctx->slot_count)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "binding declaration missing");
        const bool private_script = !symbol->mutable && ctx->tree->captures &&
            source_standalone_entry(ctx, ctx->module) && !source_is_exported(ctx, node);
        symbol->constant_key=constant;
        symbol->constant_object=object;
        symbol->has_static_integer=has_static_integer;
        symbol->static_integer=integer.value;
        symbol->inferred=!decl.type_annotation;symbol->annotation=annotation;symbol->has_annotation=decl.type_annotation!=NULL;
        if (private_script && source_constant_known(symbol)) {
            /* A function reads the value at its declaration. The statements
             * of the script own an ordinary local with the same identity. */
            if (!ctx->slot_projection) {
                ctx->slot_projection = source_alloc(ctx, ctx->slot_capacity, sizeof(*ctx->slot_projection));
                if (!ctx->slot_projection) return false;
            }
            ctx->slot_projection[symbol->index] = UINT32_MAX;
            symbol->kind = SOURCE_CONSTANT;
            symbol->type = initial.type;
            constant_name = symbol;
        } else {
            /* During checked evaluation the helper needs a real, initialized
             * snapshot. The script still owns its local. Replay substitutes
             * the literal and publishes no slot for that snapshot. */
            if (private_script && object.pending) constant_name = symbol;
            if (!source_binding_initialize(ctx, symbol, &initial)) return false;
            if (!constant_name) return true;
        }
    }
    if (decl.initializer && !borrowed.evaluated &&
            !source_value_apart(ctx,&node->row,source_row_ordinal(ctx,decl.initializer)+1,&initial))return false;
    if (!source_local_name_free(ctx, node, decl.name)) return false;
    symbol = source_name_allocate(ctx);
    if (!symbol) return false;
    XrXirType logical_type=initial.type;
    *symbol=(SourceName){.node=node,.kind=logical_type==XR_XIR_UNIT&&decl.is_const?SOURCE_UNIT_LOCAL:SOURCE_LOCAL,
        /* owned: This AST loan ends with Source construction; HIR/history copy the name. */
        .name=decl.name,.type=logical_type,.module=ctx->module,.mutable=!decl.is_const,.inferred=!decl.type_annotation,.borrowed=decl.borrows,
        .owned=borrowed.owned,.owner=borrowed.owner,
        .constant_object=object,.initializer_locals=ctx->locals,.declared_const=decl.is_const,.annotation=annotation,.has_annotation=decl.type_annotation!=NULL,.constant_key=constant,
        .has_static_integer=has_static_integer,.static_integer=integer.value};
    bool direct_borrowed=false;
    if(!decl.is_const&&!source_local_borrowed_storage(ctx,symbol,&direct_borrowed))return false;
    symbol->direct_borrowed=direct_borrowed;
    if (constant_name) {
        symbol->declaration = constant_name->declaration;
        symbol->const_origin = constant_name;
    }
    else if(declared)symbol->declaration=declared;
    else if(!source_query_declare(ctx,symbol,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,
        source_query_range(ctx,node,symbol->name)))return false;
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
    XrXirTypedBindingAction initialization;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_INITIALIZE,initial,&initialization))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    if(initialization.operation!=XR_XIR_INVALID&&
        !source_recipe_record(ctx,(XrXirInstruction){initialization.operation,initialization.logical,
            {initialization.logical==XR_XIR_UNIT?0:initial.id,0},{0},0,{0}},&initial))return false;
    if(!source_hir_binding_emitted(ctx,&initialization,&initial,before))return false;
    symbol->index=initialization.route==XR_XIR_TYPED_BINDING_UNIT?UINT32_MAX:initial.id;
    symbol->next=ctx->locals;ctx->locals=symbol;
    source_query_binding_type(ctx,symbol);
    return true;
}
#include "xxir_source_repl.inc.c"
/* A nested function is a closure value bound immutably from its declaration on. */
static bool source_nested_function(SourceContext *ctx, SourceNode *node) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    SourceName *symbol = NULL;
    for (SourceName *p = ctx->locals; p != ctx->scope; p = p->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (p->kind == SOURCE_PENDING && p->node == node) symbol = p;
        else if (source_text_same(ctx, NULL, p->name, decl.name))
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0302: this name is declared twice");
    }
    SourceValue value;
    if (!source_closure(ctx, node, (SourceExpectedType){false, XR_XIR_UNIT, false}, &value)) return false;
    if (!symbol) {
        symbol = source_alloc(ctx, 1, sizeof(*symbol));
        if (!symbol) return false;
        /* owned: The graph outlives this temporary binding; snapshot publication copies its name. */
        *symbol = (SourceName){.next=ctx->locals,.name=decl.name,.imported=NULL,.node=node,.kind=SOURCE_PENDING,
            .index=UINT32_MAX,.module=ctx->module,.type=XR_XIR_UNIT,.mutable=false,
            .construction=false,.declaration=0,.inferred=false,.checked_library=false};
        if (!symbol->name) return false;
        ctx->locals = symbol;
    }
    symbol->kind = SOURCE_LOCAL; symbol->index = value.id; symbol->type = value.type;
    symbol->module = ctx->module; symbol->mutable = false; symbol->construction = false; symbol->inferred = true;
    if (!symbol->declaration && !source_query_declare(ctx, symbol, XR_XIR_SOURCE_BINDING, ctx->bodies[ctx->function].declaration,
        source_query_range(ctx, node, symbol->name))) return false;
    if(!source_hir_value_declared(ctx,node,symbol,value)||!source_hir_declared_function(ctx,node,symbol,value))return false;
    source_query_binding_type(ctx, symbol);
    return true;
}
/* Reserve every nested function name of a block before its first statement runs. */
static bool source_block_functions(SourceContext *ctx, SourceNode *block) {
    for (int i = 0; i < source_block_form(ctx, block).count; ++i) {
        SourceNode *node = source_block_form(ctx, block).statements[i];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!node || source_item(ctx, node) != XR_HIR_DEF_FUNCTION) continue;
        for (SourceName *p = ctx->locals; p != ctx->scope; p = p->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, p->name, source_function_decl_form(ctx, node).name))
                return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0302: this name is declared twice");
        }
        SourceName *symbol = source_alloc(ctx, 1, sizeof(*symbol));
        if (!symbol) return false;
        *symbol = (SourceName){.next=ctx->locals,.name=source_function_decl_form(ctx, node).name,.imported=NULL,.node=node,.kind=SOURCE_PENDING,
            .index=UINT32_MAX,.module=ctx->module,.type=XR_XIR_UNIT,.mutable=false,
            .construction=false,.declaration=0,.inferred=false,.checked_library=false};
        ctx->locals = symbol;
        if (!source_query_declare(ctx,symbol,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,
            source_query_range(ctx,node,symbol->name))) return false;
    }
    return true;
}
