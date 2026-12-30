/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Actual Source declarations and emissions receive owned typed handles. */
#include "xxir_source_call_names.inc.c"
#include "xxir_source_parameter_names.inc.c"
static XrXirStatus source_hir_declared_call_names(void *data,const XrXirTypedSignatureInput *signature,
    XrXirTypedCallDeclarationNames *output) {
    SourceContext *ctx=data;
    if(!signature->declaration_binding.owner)return source_hir_call_names(data,signature,output);
    uint32_t function=0,captures=0;
    if(signature->family!=XR_XIR_TYPED_CALL_INDIRECT||
        !xr_xir_typed_body_binding_function_info(ctx->typed_body,signature->declaration_binding,&function,&captures))
        return XR_XIR_BAD_STRUCTURE;
    XrXirTypedSignatureInput physical=*signature;physical.family=XR_XIR_TYPED_CALL_FUNCTION;
    physical.function=function;physical.count=ctx->functions[function].parameter_count;
    physical.parameter_offset=captures;physical.declaration_binding=(XrXirTypedBodyBinding){0};
    if(physical.count<captures||physical.count-captures!=signature->count)return XR_XIR_BAD_STRUCTURE;
    XrXirTypedCallDeclarationNames names={0};
    XrXirStatus status=source_hir_call_names(data,&physical,&names);
    if(status!=XR_XIR_OK)return status;
    *output=(XrXirTypedCallDeclarationNames){names.parameters?names.parameters+captures:NULL,names.count-captures};
    return XR_XIR_OK;
}
static bool source_hir_body_begin(SourceContext *ctx) {
    XrXirStatus status=xr_xir_typed_body_new(ctx->compile.resources,&ctx->types,&ctx->typed_body);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"typed body allocation failed");
    XrXirTypedBodyDeclarations declarations={&ctx->functions,&ctx->identities,&ctx->function_count,
        &ctx->module_count,&ctx->defaults,&ctx->interfaces,&ctx->slots,&ctx->slot_count,
        source_hir_declared_call_names,ctx,&ctx->items};
    status=xr_xir_typed_body_declarations(ctx->typed_body,&declarations);
    if(status!=XR_XIR_OK){xr_xir_typed_body_end(ctx->typed_body);return source_fail(ctx,NULL,status,"typed declaration owner is missing");}
    status=xr_xir_typed_body_nominal_modules(ctx->typed_body,&ctx->modules,&ctx->generics);
    if(status!=XR_XIR_OK){xr_xir_typed_body_end(ctx->typed_body);return source_fail(ctx,NULL,status,"nominal declaration owner is missing");}
    return true;
}
static XrXirTypedBodyOrigin source_hir_origin(SourceContext *ctx,SourceNode *node,uint32_t binding) {
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    /* Typed scopes follow the function's physical owner. Source queries
     * keep the module of the written body, including a generated reader. */
    return (XrXirTypedBodyOrigin){ctx->function,ctx->identities[ctx->function].module,node?source_origin(ctx, node):0,binding,
        range.line,range.column,range.end_line,range.end_column};
}
static bool source_hir_scope_root(SourceContext *ctx) {
    SourceFunction *function=&ctx->bodies[ctx->function];
    if (function->typed_scope.owner) return true;
    XrXirTypedBodyScope root={0};
    XrXirStatus status=xr_xir_typed_body_scope(ctx->typed_body,(XrXirTypedBodyScope){0},
        source_hir_origin(ctx,function->node,0),ctx->request,&root);
    if (status!=XR_XIR_OK)return source_fail(ctx,function->node,status,"typed function scope receive failed");
    function->typed_scope=root;
    return source_nesting(ctx,SOURCE_NESTING_SCOPE,root.index,UINT32_MAX);
}
static bool source_hir_scope_declare(SourceContext *ctx, SourceNode *node,
    XrXirTypedBodyScope *previous, XrXirTypedBodyScope *scope) {
    if (!source_hir_scope_root(ctx)) return false;
    *previous = ctx->bodies[ctx->function].typed_scope;
    XrXirStatus status = xr_xir_typed_body_scope(ctx->typed_body, *previous,
        source_hir_origin(ctx,node,0), ctx->request, scope);
    return status == XR_XIR_OK || source_fail(ctx,node,status,"typed scope receive failed");
}
static bool source_hir_scope_activate(SourceContext *ctx, XrXirTypedBodyScope scope,
    XrXirTypedBodyScope previous) {
    ctx->bodies[ctx->function].typed_scope = scope;
    return source_nesting(ctx, SOURCE_NESTING_SCOPE, scope.index, previous.owner ? previous.index : UINT32_MAX);
}
static bool source_hir_scope_enter(SourceContext *ctx,SourceNode *node,XrXirTypedBodyScope *previous) {
    XrXirTypedBodyScope scope = {0};
    return source_hir_scope_declare(ctx,node,previous,&scope) &&
        source_hir_scope_activate(ctx,scope,*previous);
}
static void source_hir_scope_leave(SourceContext *ctx,XrXirTypedBodyScope previous) {
    ctx->bodies[ctx->function].typed_scope=previous;
}
/* Leave a scope for the code after it. The cleanups that were registered above
 * FRONTIER run on that exit. */
static bool source_scope_end(SourceContext *ctx,XrXirTypedBodyScope previous,uint32_t frontier) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (ctx->diagnostic.status==XR_XIR_OK && !ctx->returned && body->frontier!=frontier) {
        if (!source_leave(ctx,body->block_count,frontier)) return false;
        body->typed_scope=previous;body->frontier=frontier;
        return begin_block(ctx);
    }
    source_hir_scope_leave(ctx,previous);body->frontier=frontier;
    return true;
}
static bool source_hir_current_scope(SourceContext *ctx,XrXirTypedBodyScope *output) {
    SourceFunction *function=&ctx->bodies[ctx->function];
    if(!source_hir_scope_root(ctx))return false;
    *output=function->typed_scope;return true;
}
static bool source_history_binding_lookup(SourceContext *,const SourceName *,SourceBindingAccessor,uint32_t *);
static bool source_hir_binding_register(SourceContext *ctx,SourceName *symbol,XrXirTypedBodyBinding *out) {
    if(!symbol||!ctx->bodies||ctx->function>=ctx->function_count)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding has no declaration owner");
    uint32_t parent=symbol->declaration&&symbol->declaration<=ctx->query.declaration_count?
        ctx->query.declarations[symbol->declaration-1].parent:0;
    uint32_t binding_function=symbol->kind==SOURCE_SLOT||symbol->kind==SOURCE_UNIT_SLOT?UINT32_MAX:ctx->function;
    /* Local parameters/captures historically left this unused field zero.
     * Their real producer now records its actual physical declaration module. */
    if(binding_function!=UINT32_MAX)symbol->module=ctx->identities[binding_function].module;
    XrXirTypedBindingKey key={symbol->module,symbol->declaration,symbol->node?source_origin(ctx, symbol->node):0,parent,binding_function,binding_function==UINT32_MAX?symbol->index:UINT32_MAX};
    bool found=false;XrXirStatus lookup=xr_xir_typed_body_binding_find(ctx->typed_body,key,ctx->request,out,&found);
    if(lookup!=XR_XIR_OK)return source_fail(ctx,symbol->node,lookup,"typed declaration lookup interrupted");
    if(found){symbol->binding_function=binding_function;symbol->typed_binding=*out;return true;}
    SourceFunction *function=&ctx->bodies[ctx->function];
    if(binding_function!=UINT32_MAX&&!source_hir_scope_root(ctx))return false;
    XrXirType physical=symbol->type;
    bool refers=symbol->captured||(symbol->is_parameter&&symbol->declared_mode==XR_PARAM_REF);
    if(refers&&symbol->mutable&&!symbol->direct_borrowed&&!source_cell_type(ctx,symbol->type,&physical))return false;
    if(symbol->lent&&!source_intern_type(ctx,(XrXirTypeNode){.kind=symbol->mutable?XR_XIR_TYPE_MUT_SLICE:XR_XIR_TYPE_SLICE,
        .element=symbol->type},&physical))return false;
    size_t length=source_text_size(ctx,symbol->name);if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    XrXirTypedBodyOrigin definition=source_hir_origin(ctx,symbol->node,symbol->declaration);definition.module=symbol->module;
    if(symbol->declaration&&symbol->declaration<=ctx->query.declaration_count) {
        XrXirSourceRange range=ctx->query.declarations[symbol->declaration-1].range;
        definition.line=range.line;definition.column=range.column;definition.end_line=range.end_line;definition.end_column=range.end_column;
    }
    XrXirTypedBodyScope declaration_scope=function->typed_scope;
    if(symbol->kind==SOURCE_SLOT||symbol->kind==SOURCE_UNIT_SLOT) {
        definition.function=UINT32_MAX;
        XrXirTypedBodyOrigin module={.function=UINT32_MAX,.module=symbol->module};
        XrXirStatus status=xr_xir_typed_body_scope(ctx->typed_body,(XrXirTypedBodyScope){0},module,ctx->request,&declaration_scope);
        if(status!=XR_XIR_OK)return source_fail(ctx,symbol->node,status,"typed module scope has no declaration owner");
    }
    XrXirTypedBindingInput input={.types=&ctx->types,.key=key,.scope=declaration_scope,
        .origin=definition,.name=symbol->name,.name_length=length,
        .logical=symbol->type,.physical=physical,.annotation=symbol->annotation,.has_annotation=symbol->has_annotation,
        .storage=source_hir_storage(symbol),.mode=symbol->declared_mode,
        .fixed_storage=symbol->kind==SOURCE_LOCAL && symbol->declared_const && !symbol->captured &&
            !symbol->lent && !symbol->borrowed && !symbol->is_parameter && xr_xir_type_is_fixed_array(&ctx->types, symbol->type),
        .rebindable=symbol->mutable,.construction=symbol->construction,.direct_borrowed=symbol->direct_borrowed,
        .borrowed=symbol->borrowed,.lent=symbol->lent,.is_parameter=symbol->is_parameter,.parameter=symbol->index,.location=symbol->index};
    input.history=ctx->history!=NULL;
    if(binding_function==UINT32_MAX&&ctx->history) {
        uint32_t accessor=0;
        if(source_history_binding_lookup(ctx,symbol,SOURCE_ACCESS_READ,&accessor))input.reader=accessor+1;
        if(symbol->mutable&&source_history_binding_lookup(ctx,symbol,SOURCE_ACCESS_WRITE,&accessor))input.writer=accessor+1;
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    }
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_body_binding_declare(ctx->typed_body,&input,ctx->request,out,&reason);
    if(status==XR_XIR_OK){symbol->binding_function=binding_function;symbol->typed_binding=*out;}
    return status==XR_XIR_OK||source_fail(ctx,symbol->node,status,reason?reason:"typed binding receive failed");
}
static bool source_hir_binding_receive(SourceContext *ctx,SourceNode *node,const SourceName *symbol,XrXirTypedBodyBinding *out) {
    if(!symbol)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed binding has no declaration");
    if(symbol->typed_binding.owner!=ctx->typed_body)
        return symbol->kind==SOURCE_CONSTANT?source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0353: only a `var` can be assigned to"):
            source_fail(ctx,node?node:symbol->node,XR_XIR_BAD_STRUCTURE,"E0353: this name is not a variable");
    *out=symbol->typed_binding;return true;
}
static bool source_hir_binding_use(SourceContext *ctx,SourceNode *node,const SourceName *symbol,
    XrXirTypedBindingUseKind kind,SourceValue value,XrXirTypedBindingAction *out) {
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_receive(ctx,node,symbol,&binding))return false;
    XrXirTypedBodyScope use_scope={0};if(!source_hir_current_scope(ctx,&use_scope))return false;
    XrXirTypedBindingUseInput input={.types=&ctx->types,.scope=use_scope,.origin=source_hir_origin(ctx,node,symbol->declaration),.kind=kind,.value=value.type,.value_id=value.id};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_binding_use(ctx->typed_body,binding,&input,ctx->request,out,&reason);
    return status==XR_XIR_OK||source_fail(ctx,node,status,reason?reason:"typed binding use failed");
}
static bool source_hir_binding_emitted(SourceContext *,const XrXirTypedBindingAction *,const SourceValue *,uint32_t);
static bool source_hir_reference(SourceContext *ctx,SourceNode *node,SourceName *symbol,bool projected,const char *failure) {
    if(!symbol||symbol->kind==SOURCE_CONSTANT)return source_fail(ctx,node,XR_XIR_BAD_TYPE,failure);
    /* The fields of an object under construction are lent from storage of their own. */
    if(symbol->construction&&projected)return true;
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_receive(ctx,node,symbol,&binding))return false;
    XrXirTypedBodyScope use_scope={0};if(!source_hir_current_scope(ctx,&use_scope))return false;
    XrXirTypedBindingUseInput input={.types=&ctx->types,.scope=use_scope,.origin=source_hir_origin(ctx,node,symbol->declaration),
        .kind=XR_XIR_TYPED_BINDING_REFERENCE,.type_failure=failure};
    XrXirTypedBindingAction action;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_binding_use(ctx->typed_body,binding,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:failure);
    return source_hir_binding_emitted(ctx,&action,NULL,ctx->bodies[ctx->function].count);
}
static bool source_hir_binding_emitted(SourceContext *ctx,const XrXirTypedBindingAction *action,
    const SourceValue *value,uint32_t before) {
    XrXirTypedBodyAction checked;
    XrXirStatus status=xr_xir_typed_body_consume(ctx->typed_body,action->use,&checked);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"typed binding emitter has no current use");
    XrXirType type=checked.target;
    if(value&&xr_xir_typed_body_emit(ctx->typed_body,action->use,value->type,value->id)!=XR_XIR_OK)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"typed emission changed its actual storage or place owner");
    if(value&&value->type!=type)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"typed binding emission changed its type");
    SourceFunction *function=&ctx->bodies[ctx->function];
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    SourceHirProjection *head=function->typed_projections,*projection;
    uint8_t spare;
    if(head&&head->spare) {
        projection=head+1;
        spare=(uint8_t)(head->spare-1);
    } else {
        /* Keep small functions small. Later blocks amortize owner headers
         * without moving earlier records or borrowing another body's tail. */
        uint32_t count=head?16u:4u;
        projection=source_recipe_storage(ctx,count,sizeof(*projection));
        if(!projection)return false;
        spare=(uint8_t)(count-1);
    }
    bool instruction=function->count>before;
    uint32_t id=instruction&&(!value||value->type==XR_XIR_UNIT)?function->recipes[function->count-1].value:
        value?value->id:UINT32_MAX;
    *projection=(SourceHirProjection){head,action->use,id,instruction?id:UINT32_MAX,
        function->block_count?function->current_block.identity:UINT32_MAX,checked.formal,checked.argument,type,
        instruction,value&&value->type!=XR_XIR_UNIT&&value->id!=UINT32_MAX,false,spare};
    function->typed_projections=projection;
    return source_nesting_binding(ctx, action->use, value);
}
static bool source_hir_discard_to(SourceContext *ctx,const SourceHirProjection *stop) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    while(body->typed_projections!=stop) {
        SourceHirProjection *use=body->typed_projections;
        if(!use||xr_xir_typed_body_retire(ctx->typed_body,use->use)!=XR_XIR_OK)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"discarded region has no actual typed use");
        body->typed_projections=use->next;
        *use=(SourceHirProjection){0};
    }
    return true;
}
static bool source_hir_place_check(SourceContext *ctx,SourceNode *node,XrXirTypedPlaceInput input,XrXirTypedPlaceAction *action) {
    SourceFunction *function=&ctx->bodies[ctx->function];
    if(!source_hir_scope_root(ctx))return false;
    input.types=&ctx->types;input.scope=function->typed_scope;input.origin=source_hir_origin(ctx,node,0);
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_body_place(ctx->typed_body,&input,ctx->request,action,&reason);
    return status==XR_XIR_OK||source_fail(ctx,node,status,reason?reason:"typed place has no current owner");
}
static bool source_hir_place_emitted(SourceContext *ctx,const XrXirTypedPlaceAction *action,const SourceValue *value,uint32_t before) {
    XrXirTypedBindingAction use={.use=action->use};return source_hir_binding_emitted(ctx,&use,value,before);
}
static bool source_hir_parameter_declared(SourceContext *ctx,SourceName *symbol) {
    symbol->is_parameter=true;XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,symbol->node,symbol,XR_XIR_TYPED_BINDING_PARAMETER,(SourceValue){.id=symbol->index,.type=symbol->type,.place={0}},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    SourceValue parameter={.id=symbol->index,.type=action.physical,.place={0}};
    if(action.operation!=XR_XIR_INVALID) {
        if(!source_recipe_record(ctx,(XrXirInstruction){action.operation,action.physical,
            {symbol->index,0},{0},0,{0}},&parameter))return false;
        symbol->index=parameter.id;
    } else ctx->bodies[ctx->function].parameters[symbol->index]=action.physical;
    return source_hir_binding_emitted(ctx,&action,&parameter,before);
}
static bool source_hir_value_declared(SourceContext *ctx,SourceNode *node,SourceName *symbol,SourceValue value) {
    XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_INITIALIZE,value,&action))return false;
    return source_hir_binding_emitted(ctx,&action,&value,ctx->bodies[ctx->function].count);
}
#include "xxir_source_default_projection.inc.c"

static bool source_hir_declared_function(SourceContext *ctx,SourceNode *node,SourceName *symbol,SourceValue value) {
    if(!node||source_item(ctx, node) != XR_HIR_DEF_FUNCTION)return true;
    SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t parameters=ctx->functions[ctx->function].parameter_count;
    if(value.id<parameters||value.id-parameters>=body->count||!body->typed_projections)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nested declaration has no actual closure producer");
    XrXirInstruction recipe=body->recipes[value.id-parameters].instruction;
    if(recipe.op!=XR_XIR_FUNCTION_REF||recipe.immediate<0||(uint64_t)recipe.immediate>=ctx->function_count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nested declaration has no actual function reference");
    XrXirStatus status=xr_xir_typed_body_binding_function(ctx->typed_body,symbol->typed_binding,
        body->typed_projections->use,(uint32_t)recipe.immediate,ctx->request);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"nested function declaration binding receive failed");
    const SourceFunction *target_body=&ctx->bodies[(uint32_t)recipe.immediate];
    uint32_t owner=target_body->call_declaration?target_body->call_declaration:target_body->declaration;
    if(symbol->declaration&&symbol->declaration<=ctx->query.declaration_count&&
        ctx->query.declarations[symbol->declaration-1].kind==XR_XIR_SOURCE_BINDING) {
        if(!owner||owner>ctx->query.declaration_count||ctx->query.declarations[owner-1].kind!=XR_XIR_SOURCE_FUNCTION)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nested declaration display target has no function owner");
        ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration-1].target=owner;
    }
    body->typed_projections->instruction=true;body->typed_projections->recipe=value.id;
    return true;
}

static bool source_hir_function_reference(SourceContext *ctx,SourceNode *node,uint32_t target,SourceValue value) {
    XrXirTypedFunctionReferenceInput input={.types=&ctx->types,.origin=source_hir_origin(ctx,node,0),
        .callable=value.type,.function=target,.value=value.id};
    if(!source_hir_current_scope(ctx,&input.scope))return false;
    XrXirTypedBodyUse use={0};
    XrXirStatus status=xr_xir_typed_body_function_reference(ctx->typed_body,&input,ctx->request,&use);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"closure reference has no owned environment proof");
    uint32_t count=ctx->bodies[ctx->function].count;
    if(!count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"closure reference has no actual producer");
    return source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},&value,count-1);
}
