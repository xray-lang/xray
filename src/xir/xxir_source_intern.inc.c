/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_intern.inc.c - Declaration names and canonical Source types
 *
 * KEY CONCEPT:
 *   Canonical type nodes share the declaration checker's finite ownership ledger.
 */
static SourceName *find_name(SourceContext *ctx, SourceName *names, const char *name) {
    if(names && ctx->items) {
        uint32_t module=0,item=0;
        if(xr_hir_items_binding_module(ctx->items,names,&module)) {
            if(!xr_hir_items_find(ctx->items,module,0,name,&item))return NULL;
            return xr_hir_items_binding(ctx->items,item);
        }
    }
    for (SourceName *p = names; p; p = p->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        if (source_text_same(ctx, NULL, p->name, name)) return p;
    }
    return NULL;
}
/* Declaration and local identities stay live until Source teardown. Restoring
 * a scope only changes visibility, never the address or contents of a name. */
static SourceName *source_name_allocate(SourceContext *ctx) {
    if (ctx->diagnostic.status != XR_XIR_OK) return NULL;
    if (ctx->name_used == ctx->name_capacity) {
        /* Limit unused slots for small scripts. Earlier blocks remain on the
         * context's allocation list while HIR and query builders borrow them. */
        uint8_t count = ctx->name_capacity < 16 ? (uint8_t)(ctx->name_capacity + 1) : 16;
        SourceName *block = source_alloc(ctx, count, sizeof(*block));
        if (!block) return NULL;
        ctx->name_block = block;
        ctx->name_capacity = count;
        ctx->name_used = 0;
    }
    return &ctx->name_block[ctx->name_used++];
}
static SourceName *source_name_bind(SourceContext *ctx,SourceName **head,const char *name,
    SourceNode *node,uint32_t item) {
    SourceName *symbol=source_name_allocate(ctx);
    if(!symbol)return NULL;
    if(item&&!xr_hir_items_bind(ctx->items,item-1,symbol)) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"declaration was bound twice");return NULL;
    }
    symbol->name=name;symbol->node=node;symbol->hir_item=item;
    symbol->next=*head;*head=symbol;return symbol;
}
static bool source_method_parameter_scope(SourceContext *ctx,SourceNode *node,uint32_t *out) {
    uint32_t item=0;
    if(!xr_hir_items_find_scope(ctx->items,ctx->module,source_origin(ctx, node),&item))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method parameter scope was not reserved");
    *out=item+1;return true;
}
/* Requirements claim the same declarations without creating body bindings. */
static bool source_parameter_item(SourceContext *ctx,SourceNode *node,const SourceParameter *param,
    uint32_t parent,uint32_t *item) {
    XrHirItemSpec spec={source_parameter_form(ctx, param).name,ctx->module,parent,source_origin(ctx, node),source_parameter_form(ctx, param).line,source_parameter_form(ctx, param).column,XR_HIR_ITEM_PARAMETER};
    XrCompileResourceStatus status=xr_hir_items_claim(ctx->items,&spec,item);
    if(status!=XR_COMPILE_RESOURCE_OK)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"parameter declaration was not reserved");
    return true;
}
static SourceName *source_parameter_name(SourceContext *ctx,SourceNode *node,const SourceParameter *param,
    uint32_t parent) {
    uint32_t item=0;
    if(!source_parameter_item(ctx,node,param,parent,&item))return NULL;
    return source_name_bind(ctx,&ctx->locals,source_parameter_form(ctx, param).name,node,item+1);
}
static SourceName *source_member_name(SourceContext *ctx,SourceName *owner,SourceName **head,
    SourceNode *node,const char *name) {
    uint32_t item=0;
    XrHirItemSpec spec={name,owner->module,owner->hir_item,source_origin(ctx, node),source_span(ctx, node).line,source_span(ctx, node).column,
        XR_HIR_ITEM_METHOD};
    if(!owner->hir_item||xr_hir_items_claim(ctx->items,&spec,&item)!=XR_COMPILE_RESOURCE_OK) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"method declaration was not reserved");return NULL;
    }
    return source_name_bind(ctx,head,name,node,item+1);
}
static SourceName *add_name(SourceContext *ctx, SourceName **head, const char *name, SourceNode *node) {
    if (!name || !*name || find_name(ctx, *head, name)) {
        source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0302: this name is declared twice");
        return NULL;
    }
    return source_name_bind(ctx, head, name, node, 0);
}
/* One name stands for one declaration of a module. */
static bool source_module_name_claim(SourceContext *ctx, uint32_t module, const char *name, SourceNode *node, uint32_t *item) {
    XrHirItemSpec spec = {name, module, 0, node ? source_origin(ctx, node) : 0,
        node ? source_span(ctx, node).line : 0, node ? source_span(ctx, node).column : 0, XR_HIR_ITEM_DECLARATION};
    XrCompileResourceStatus status = xr_hir_items_claim(ctx->items, &spec, item);
    if (status != XR_COMPILE_RESOURCE_OK || xr_hir_items_errors(ctx->items)) {
        source_fail(ctx, node, status == XR_COMPILE_RESOURCE_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT :
            status == XR_COMPILE_RESOURCE_OUT_OF_MEMORY ? XR_XIR_OUT_OF_MEMORY :
            status == XR_COMPILE_RESOURCE_OVERFLOW ? XR_XIR_OVERFLOW : XR_XIR_BAD_STRUCTURE,
            "E0302: this name is declared twice");
        return false;
    }
    return true;
}
/* The declaration's owner supplies the module ordinal directly. */
static SourceName *add_module_name(SourceContext *ctx, uint32_t module, const char *name, SourceNode *node) {
    if (!ctx->names || module >= ctx->module_count) {
        source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid declaration owner module");
        return NULL;
    }
    SourceName **head = &ctx->names[module];
    if (!ctx->items || !name || !*name) return add_name(ctx, head, name, node);
    uint32_t item = 0;
    return source_module_name_claim(ctx, module, name, node, &item) ? source_name_bind(ctx, head, name, node, item + 1) : NULL;
}
static bool source_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type);
static bool source_growth_explain(SourceContext *ctx);
static bool source_nominal_type(SourceContext *ctx, const char *name, XrXirType *type);
static SourceName *source_nominal_name(SourceContext *ctx, const char *name);
static bool source_error_type_ref(SourceContext *ctx,SourceTypeRef *ref,XrXirType *output);
static bool source_nominal_arguments(SourceContext *ctx, const char *name, SourceTypeRef **arguments,
    uint32_t count, XrXirType *type);
/* The slot of a type, which is empty if the table does not hold the type. */
static uint32_t *source_type_slot(SourceContext *ctx, const XrXirTypeNode *node) {
    uint32_t mask = ctx->type_slot_count - 1, at = xr_xir_type_node_hash(node) & mask;
    while (ctx->type_slots[at] && !xr_xir_type_node_same(&ctx->types.nodes[ctx->type_slots[at] - 1], node)) at = (at + 1) & mask;
    return &ctx->type_slots[at];
}
/* Enter the types that joined the table since the last question, and leave room
 * for one more. A received table arrives as a whole; a type keeps its number. */
static bool source_type_index(SourceContext *ctx) {
    if (ctx->types.count >= ctx->type_slot_count / 2) {
        uint32_t count = ctx->type_slot_count ? ctx->type_slot_count : 64;
        while (ctx->types.count >= count / 2) count *= 2;
        uint32_t *slots = source_alloc(ctx, count, sizeof(*slots));
        if (!slots) return false;
        source_retire_array(ctx, ctx->type_slots);
        ctx->type_slots = slots; ctx->type_slot_count = count; ctx->types_indexed = 0;
    }
    for (; ctx->types_indexed < ctx->types.count; ++ctx->types_indexed) {
        uint32_t *slot = source_type_slot(ctx, &ctx->types.nodes[ctx->types_indexed]);
        if (!*slot) *slot = ctx->types_indexed + 1;
    }
    return true;
}
static bool source_type_is_view(const SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (node && node->kind == XR_XIR_TYPE_NULLABLE) node = xr_xir_type_node(&ctx->types, node->element);
    return node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
}
static bool source_type_has_view(const SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node || node->kind != XR_XIR_TYPE_TUPLE) return source_type_is_view(ctx, type);
    for (uint32_t p = 0; p < node->parameter_count; ++p)
        if (source_type_is_view(ctx, node->parameters[p].type)) return true;
    return false;
}
static bool source_can_lend_view(const SourceContext *ctx, XrXirCallableParameter parameter) {
    return parameter.mode == XR_PARAM_REF || source_type_has_view(ctx, parameter.type);
}
/* Whether TYPE is or holds a view that can write. */
static bool source_type_writes_view(const SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (node && node->kind == XR_XIR_TYPE_NULLABLE) return source_type_writes_view(ctx, node->element);
    for (uint32_t p = 0; node && node->kind == XR_XIR_TYPE_TUPLE && p < node->parameter_count; ++p)
        if (source_type_writes_view(ctx, node->parameters[p].type)) return true;
    return node && node->kind == XR_XIR_TYPE_MUT_SLICE;
}
/* The result of a function type borrows from one parameter that may lend it,
 * or from the object that the method belongs to. */
static bool source_view_result_has_source(SourceContext *ctx, const XrXirTypeNode *signature) {
    const XrXirCallableParameter *lender = NULL;
    uint32_t sources = 0;
    for (uint32_t p = 0; p < signature->parameter_count; ++p) {
        if (!source_can_lend_view(ctx, signature->parameters[p])) continue;
        lender = &signature->parameters[p]; ++sources;
    }
    const bool receiver = !sources && (signature->flags & XR_XIR_CALLABLE_LENDS_RECEIVER);
    if (sources > 1) return source_fail(ctx, NULL, XR_XIR_BAD_TYPE,
        "E0384: the result is a view, and more than one parameter can be what it borrows from");
    if (!sources && !receiver) return source_fail(ctx, NULL, XR_XIR_BAD_TYPE,
        "E0384: the result is a view, and no parameter is a view or a ref that it can borrow from");
    if (!source_type_writes_view(ctx, signature->result) ||
        (lender && (lender->mode == XR_PARAM_REF || source_type_writes_view(ctx, lender->type)))) return true;
    return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, receiver ?
        "E0384: the result can write, but this method only reads the object that it borrows from; return a `Slice`" :
        "E0384: the result can write, but the parameter that it borrows from can only be read; return a `Slice`, or take the parameter by `ref`");
}
#define SOURCE_VIEW_STORED "E0383: a view cannot be stored in another value, because it only borrows its data"
/* The checker refuses these types without a place. Here the place is known. A
 * view that hides deeper is still left to it. */
static bool source_type_keeps_no_view(SourceContext *ctx, const XrXirTypeNode *node) {
    if (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_SLICE ||
        node->kind == XR_XIR_TYPE_MUT_SLICE) return true;
    if (node->kind != XR_XIR_TYPE_CALLABLE) {
        bool stored = node->kind != XR_XIR_TYPE_NOMINAL &&
            (source_type_has_view(ctx, node->element) || source_type_has_view(ctx, node->result));
        for (uint32_t a = 0; !stored && node->kind == XR_XIR_TYPE_NOMINAL && a < node->nominal.argument_count; ++a)
            stored = source_type_has_view(ctx, node->nominal.arguments[a]);
        return !stored || source_fail(ctx, NULL, XR_XIR_BAD_TYPE,
            SOURCE_VIEW_STORED);
    }
    if (!source_type_has_view(ctx, node->result)) return true;
    return source_view_result_has_source(ctx, node);
}
static bool source_intern_type_raw(SourceContext *ctx, XrXirTypeNode node, XrXirType *type);
/* A function type that is kept inside another one says whether a call waits, and
 * what its callback parameters do. What it leaves open is the plain `fn` there. */
static bool source_settle(SourceContext *ctx, XrXirType *type) {
    if (xr_xir_callable_settled(&ctx->types, *type)) return true;
    const bool nullable = xr_xir_type_is_nullable(&ctx->types, *type);
    XrXirTypeNode settled = *xr_xir_held_signature(&ctx->types, *type);
    if (!(settled.flags & XR_XIR_CALLABLE_WAIT)) settled.flags |= XR_XIR_CALLABLE_NO_SUSPEND;
    if (xr_xir_callable_callback_open(&ctx->types, *type)) {
        XrXirCallableParameter *kept = source_alloc(ctx, settled.parameter_count, sizeof(*kept));
        if (!kept || !source_copy_bytes(ctx, NULL, kept, settled.parameters, settled.parameter_count * sizeof(*kept)))
            return false;
        settled.parameters = kept;
        for (uint32_t p = 0; p < settled.parameter_count; ++p)
            if (!source_settle(ctx, &kept[p].type)) return false;
    }
    return source_intern_type_raw(ctx, settled, type) && (!nullable || source_intern_type_raw(ctx,
        (XrXirTypeNode) {.kind = XR_XIR_TYPE_NULLABLE, .element = *type}, type));
}
/* A nullable function is settled with what holds it, as the function alone would be. */
static bool source_settle_parts(SourceContext *ctx, XrXirTypeNode *node) {
    if ((node->kind != XR_XIR_TYPE_CELL && node->kind != XR_XIR_TYPE_NULLABLE && !source_settle(ctx, &node->element)) || !source_settle(ctx, &node->result))
        return false;
    const bool function = node->kind == XR_XIR_TYPE_CALLABLE;
    const uint32_t slots = xr_xir_type_parameter_slots(node), arguments = node->nominal.argument_count;
    XrXirCallableParameter *kept = NULL;
    for (uint32_t p = 0; p < slots; ++p) {
        if (function ? xr_xir_callable_parameter_settled(&ctx->types, &node->parameters[p]) :
            xr_xir_callable_settled(&ctx->types, node->parameters[p].type)) continue;
        if (!kept) {
            kept = source_alloc(ctx, slots, sizeof(*kept));
            if (!kept || !source_copy_bytes(ctx, NULL, kept, node->parameters, slots * sizeof(*kept))) return false;
            node->parameters = kept;
        }
        if (!source_settle(ctx, &kept[p].type)) return false;
    }
    XrXirType *own = NULL;
    for (uint32_t a = 0; a < arguments; ++a) {
        if (xr_xir_callable_settled(&ctx->types, node->nominal.arguments[a])) continue;
        if (!own) {
            own = source_alloc(ctx, arguments, sizeof(*own));
            if (!own || !source_copy_bytes(ctx, NULL, own, node->nominal.arguments, arguments * sizeof(*own))) return false;
            node->nominal.arguments = own;
        }
        if (!source_settle(ctx, &own[a])) return false;
    }
    return true;
}
static bool source_intern_type_raw(SourceContext *ctx, XrXirTypeNode node, XrXirType *type) {
    if (!source_settle_parts(ctx, &node)) return false;
    uint32_t span = xr_xir_type_span(&ctx->types,
        node.kind == XR_XIR_TYPE_CALLABLE ? node.result : node.element);
    if (node.kind == XR_XIR_TYPE_MAP || node.kind == XR_XIR_TYPE_CALLABLE ||
        node.kind == XR_XIR_TYPE_TASK || node.kind == XR_XIR_TYPE_ITERATOR) {
        uint32_t value_span = xr_xir_type_span(&ctx->types,
            node.kind == XR_XIR_TYPE_CALLABLE ? node.element : node.result);
        if (value_span > span) span = value_span;
    }
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(&node); ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!node.parameters[p].type && node.kind != XR_XIR_TYPE_TUPLE)
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "callable parameter must be a value type");
        uint32_t component = xr_xir_type_span(&ctx->types, node.parameters[p].type);
        if (component > span) span = component;
    }
    node.parameter_span = span;
    if (node.kind == XR_XIR_TYPE_NOMINAL) {
        for (uint32_t a = 0; a < node.nominal.argument_count; ++a) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            uint32_t component = xr_xir_type_span(&ctx->types, node.nominal.arguments[a]);
            if (component > node.parameter_span) node.parameter_span = component;
        }
    }
    if (ctx->diagnostic.status != XR_XIR_OK || !source_type_index(ctx)) return false;
    uint32_t known = *source_type_slot(ctx, &node);
    if (known) { *type = (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + known - 1); return true; }
    if (!source_type_keeps_no_view(ctx, &node)) return false;
    const uint32_t limit = XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (ctx->types.count == limit)
        return !source_growth_explain(ctx) &&
            source_fail(ctx, NULL, XR_XIR_BUDGET, "the program uses more types than the compiler can keep apart");
    if (ctx->types.count == ctx->type_capacity) {
        uint32_t capacity = ctx->type_capacity ? ctx->type_capacity * 2 : 8;
        if (capacity > limit) capacity = limit;
        XrXirTypeNode *table = source_alloc(ctx, capacity, sizeof(*table));
        if (!table) return false;
        if (!source_copy_bytes(ctx, NULL, table, ctx->types.nodes, ctx->types.count * sizeof(*table))) return false;
        source_retire_array(ctx,ctx->types.nodes);
        ctx->types.nodes = table; ctx->type_capacity = capacity;
    }
    XrXirTypeNode *table = (XrXirTypeNode *) ctx->types.nodes;
    table[ctx->types.count] = node;
    *type = (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + ctx->types.count++); return true;
}
static bool source_intern_type(SourceContext *ctx, XrXirTypeNode node, XrXirType *type) {
    if(node.kind==XR_XIR_TYPE_DATA_UNION) {
        if(!node.parameter_count || !node.parameters)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"data union members are missing");
        XrXirType *members=source_alloc(ctx,node.parameter_count,sizeof(*members));
        if(!members)return false;
        for(uint32_t p=0;p<node.parameter_count;++p) {
            if(node.parameters[p].mode || node.parameters[p].escaping) {
                source_retire_array(ctx,members);
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"data union member has a passing mode");
            }
            members[p]=node.parameters[p].type;
        }
        XrXirDataUnion normalized={0};
        XrXirDataUnionRejectionDetail rejection={0};
        XrXirStatus status=xr_xir_compile_data_union_detailed(&ctx->compile,&ctx->types,members,
            node.parameter_count,ctx->request,&normalized,&rejection);
        source_retire_array(ctx,members);
        if(status!=XR_XIR_OK) {
            const char *message;
            switch(rejection.reason) {
            case XR_XIR_DATA_UNION_MEMBER_TYPE_PARAMETER:
                message="E0399: a data union member carries a type parameter; declare a named enum in generic code";
                break;
            case XR_XIR_DATA_UNION_MEMBER_ANCESTOR:
                message="E0352: data union members have an inheritance relation; declare their common ancestor type instead";
                break;
            case XR_XIR_DATA_UNION_MEMBER_NOT_CLOSED:
                message="E0352: a member of a data union must be a stored value; a view, a function value or a handle cannot be one";
                break;
            default:
                message="data union normalization failed";
                break;
            }
            return source_fail(ctx,NULL,status,message);
        }
        if(normalized.count==1) {
            XrXirType scalar=normalized.members[0];
            xr_compile_resources_free(normalized.members);
            *type=scalar;return true;
        }
        XrXirCallableParameter *owned=source_alloc(ctx,normalized.count,sizeof(*owned));
        if(!owned) {xr_compile_resources_free(normalized.members);return false;}
        for(uint32_t p=0;p<normalized.count;++p)owned[p]=(XrXirCallableParameter){normalized.members[p],0,0};
        xr_compile_resources_free(normalized.members);
        return source_intern_type_raw(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_DATA_UNION,
            .parameters=owned,.parameter_count=normalized.count},type);
    }
    if (node.kind != XR_XIR_TYPE_UNION) return source_intern_type_raw(ctx,node,type);
    XrXirType *members = node.parameter_count ? source_alloc(ctx,node.parameter_count,sizeof(*members)) : NULL;
    if (node.parameter_count && (!members || !node.parameters)) return false;
    for (uint32_t p=0;p<node.parameter_count;++p) {
        if (node.parameters[p].mode) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"error union member has a passing mode");
        members[p]=node.parameters[p].type;
    }
    XrXirErrorUnion normalized={0};
    XrXirStatus status=xr_xir_compile_error_union(&ctx->compile,&ctx->types,members,node.parameter_count,&normalized);
    source_retire_array(ctx,members);
    if (status!=XR_XIR_OK) return source_fail(ctx,NULL,status,"error union normalization failed");
    if (!normalized.count) { *type=normalized.scalar;return true; }
    XrXirCallableParameter *owned=source_alloc(ctx,normalized.count,sizeof(*owned));
    if (owned) memcpy(owned,normalized.members,(size_t)normalized.count*sizeof(*owned));
    xr_compile_resources_free(normalized.members);
    if (!owned) return false;
    node=(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,.parameters=owned,.parameter_count=normalized.count};
    return source_intern_type_raw(ctx,node,type);
}
static bool source_signature(SourceContext *ctx, const XrXirCallableParameter *parameters,
    uint32_t count, XrXirType result, XrXirType error_type, XrXirType *type) {
    if (error_type==XR_XIR_UNIT)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"what this function throws is not known here yet");
    return source_intern_type(ctx, (XrXirTypeNode) {XR_XIR_TYPE_CALLABLE, error_type,
        parameters, count, result, 0, 0, {0}}, type);
}
/* The type of a method without the object that it is called on. A view that the
 * method gives borrows from that object if no parameter can lend it. */
static bool source_method_signature(SourceContext *ctx, const XrXirCallableParameter *parameters,
    uint32_t count, XrXirType result, XrXirType error_type, XrXirType *type) {
    bool lends = source_type_has_view(ctx, result);
    for (uint32_t p = 0; p < count && lends; ++p) lends = !source_can_lend_view(ctx, parameters[p]);
    if (!lends || error_type == XR_XIR_UNIT) return source_signature(ctx, parameters, count, result, error_type, type);
    return source_intern_type(ctx, (XrXirTypeNode) {XR_XIR_TYPE_CALLABLE, error_type,
        parameters, count, result, XR_XIR_CALLABLE_LENDS_RECEIVER, 0, {0}}, type);
}
static bool source_signature_rest(SourceContext *ctx,XrXirType *type) {
    const XrXirTypeNode *actual=xr_xir_callable_signature(&ctx->types,*type);
    if(!actual)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"rest value requires its declared callable type");
    XrXirTypeNode signature=*actual;signature.flags|=XR_XIR_CALLABLE_REST;
    return source_intern_type(ctx,signature,type);
}
/* A function that becomes a value has the thread, the sharing and the waiting
 * of the place that takes it. The checks of the thread, of the captures and of
 * the effects hold its body to that. Without a place the value says nothing
 * about waiting, and the calls of it follow the body. What its callback
 * parameters do is settled: a call through the value does not see the body. */
static bool source_reference_flags(SourceContext *ctx, uint32_t thread,
    const XrXirTypeNode *context, XrXirType *type) {
    const uint32_t place = context ?
        context->flags & (XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_WAIT) : thread;
    XrXirTypeNode signature = *xr_xir_callable_signature(&ctx->types, *type);
    signature.flags = (signature.flags & ~(XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_WAIT)) | place;
    XrXirCallableParameter *kept = NULL;
    for (uint32_t p = 0; p < signature.parameter_count; ++p) {
        if (!xr_xir_callable_wait_open(&ctx->types, signature.parameters[p].type)) continue;
        if (!kept) {
            kept = source_alloc(ctx, signature.parameter_count, sizeof(*kept));
            if (!kept || !source_copy_bytes(ctx, NULL, kept, signature.parameters,
                    signature.parameter_count * sizeof(*kept))) return false;
            signature.parameters = kept;
        }
        const XrXirType asked = context && p < context->parameter_count ? context->parameters[p].type : XR_XIR_UNIT;
        if (xr_xir_callable_parameter_takes(&ctx->types, kept[p].type, asked)) kept[p].type = asked;
        else if (!source_settle(ctx, &kept[p].type)) return false;
    }
    return source_intern_type(ctx, signature, type);
}
static bool source_captures_share(SourceContext *ctx, SourceNode *site, uint32_t function, const char *worker,
    bool same_thread);
static bool source_captures_read(SourceContext *ctx);
static bool source_type_once(SourceContext *ctx, XrXirType type);
static XrHirDefId source_captured_given(SourceContext *ctx, uint32_t function, XrHirDefId after);
static const XrHirDefinition *source_captured_binding(const SourceContext *ctx, XrHirDefId binding);
static bool source_binding_is_local(const SourceContext *ctx, uint32_t module, const XrHirNode *node);
static bool source_reference_type(SourceContext *ctx, SourceNode *node,
    uint32_t function, SourceExpectedType expected, XrXirType *type) {
    const XrXirTypeNode *context = expected.present ? xr_xir_callable_signature(&ctx->types, expected.type) : NULL;
    if (context && (context->flags & XR_XIR_CALLABLE_SENDABLE) &&
        !source_captures_share(ctx, node, function, "a `sendable fn`", false)) return false;
    if (context && (context->flags & XR_XIR_CALLABLE_C_ABI)) {
        const XrXirTypeNode *actual = xr_xir_callable_signature(&ctx->types, *type);
        const XrXirFunctionIdentity *identity = &ctx->identities[function];
        if (function >= ctx->first_closure || identity->native_callable || identity->nominal_owner ||
            !ctx->bodies[function].node || source_item(ctx, ctx->bodies[function].node) != XR_HIR_DEF_FUNCTION ||
            source_function_decl_form(ctx, ctx->bodies[function].node).is_extern)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a CFn value is a function that a module declares, so it captures nothing");
        /* Nobody knows when C calls it. */
        const XrHirDefId given = source_captured_given(ctx, function, 0);
        if (given) {
            char message[sizeof(ctx->diagnostic.message)];
            snprintf(message, sizeof(message), "E0382: C can call this function at any time and it uses `%.60s`, whose value is given "
                "away with `move`; give a `copy` away", source_tree_text(ctx, source_captured_binding(ctx, given)->name));
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, message);
        }
        if (!actual || actual->element != XR_XIR_NEVER || actual->result != context->result ||
            actual->parameter_count != context->parameter_count || (actual->flags & XR_XIR_CALLABLE_REST))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a CFn needs a function with its signature that cannot throw");
        for (uint32_t p = 0; p < actual->parameter_count; ++p)
            if (actual->parameters[p].type != context->parameters[p].type ||
                actual->parameters[p].mode != context->parameters[p].mode)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a CFn needs a function with its signature that cannot throw");
        XrXirTypeNode signature = *actual;
        signature.flags = (signature.flags & ~XR_XIR_CALLABLE_THREAD) |
            XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND |
            (context->flags & (XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_SENDABLE));
        return source_intern_type(ctx, signature, type);
    }
    return source_reference_flags(ctx, xir_thread_flags(ctx->identities[function].promises), context, type);
}
static bool source_cell_type(SourceContext *ctx, XrXirType element, XrXirType *type) {
    return source_intern_type(ctx, (XrXirTypeNode) {XR_XIR_TYPE_CELL, element,
        NULL, 0, XR_XIR_UNIT, 0, 0, {0}}, type);
}
static bool source_ref_parameter_type(SourceContext *ctx, const SourceParameter *parameter,
    XrXirType element, XrXirType *physical) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, element);
    if (node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE)) {
        const SourceParameterForm written = source_parameter_form(ctx, parameter);
        return source_fail_position(ctx, (SourceNode *)parameter, written.line, written.column, XR_XIR_BAD_TYPE,
            "a ref parameter cannot be a Slice or a MutSlice");
    }
    return source_cell_type(ctx, element, physical);
}
static bool source_nullable_type(SourceContext *ctx, XrXirType element, XrXirType *type) {
    if (xr_xir_type_is_cell(&ctx->types,element))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"nullable element must be an ordinary value type");
    return source_intern_type(ctx,(XrXirTypeNode){XR_XIR_TYPE_NULLABLE,element,NULL,0,XR_XIR_UNIT,0,0,{0}},type);
}
static SourceGenericParameter **source_type_parameters(SourceContext *ctx, int *count) {
    if (ctx->type_scope.active) {
        *count = (int)ctx->type_scope.count;
        return ctx->type_scope.parameters;
    }
    SourceFunction *body = &ctx->bodies[ctx->function];
    *count = (int)body->type_parameter_count;
    return body->type_parameters;
}
