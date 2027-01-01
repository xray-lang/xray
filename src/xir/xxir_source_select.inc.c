/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_select.inc.c - Once-evaluated channels and typed arm bindings
 *
 * KEY CONCEPT:
 *   The winner tag selects one lexical branch. Every payload keeps its actual
 *   Channel element type, including an additional outer Nullable layer. Arms
 *   that write the same channel share the one value that it had. A message
 *   written `move data` stays in its variable until its arm runs.
 */
/* A channel that arms name, as they wrote it and as it was read once. */
typedef struct SourceSelectEndpoint {
    SourceNode *written;
    SourceValue value;
    bool sends, closes;
} SourceSelectEndpoint;
typedef struct SourceSelectArm {SourceNode *node;uint32_t tag;} SourceSelectArm;
typedef struct SourceSelectPlan {
    SourceSelectArm *arms;
    SourceValue *operands;
    SourceSelectEndpoint *endpoints;
    uint32_t count,channels,mode,endpoint_count;
    XrXirType result;
} SourceSelectPlan;
/* Whether two expressions name one variable, or one field reached from it by
 * the same path. Nothing else is known to be the same channel. */
static bool source_same_channel(SourceContext *ctx,const SourceNode *a,const SourceNode *b) {
    for(;;) {
        if(source_kind(a)!=source_kind(b))return false;
        if(source_is(a,XR_HIR_NODE_THIS))return true;
        if(source_is(a,XR_HIR_NODE_REFERENCE))return a->row.data && a->row.data==b->row.data;
        if(!source_is_member(ctx,a) || !source_is_member(ctx,b))return false;
        const char *first=source_written_member(ctx,a),*second=source_written_member(ctx,b);
        if(!first || !second || strcmp(first,second))return false;
        a=source_child(ctx,a,0);b=source_child(ctx,b,0);
        if(!a || !b)return false;
    }
}
/* The channel as the program writes it, or false when it is no such name. */
static bool source_channel_text(SourceContext *ctx,const SourceNode *node,char *text,size_t capacity) {
    if(source_is(node,XR_HIR_NODE_THIS))return source_format(ctx,text,capacity,"this")==XR_DIAG_OK;
    if(source_is_member(ctx,node)) {
        const char *member=source_written_member(ctx,node);
        const SourceNode *object=source_child(ctx,node,0);
        if(!member || !object || !source_channel_text(ctx,object,text,capacity))return false;
        const size_t length=strlen(text);
        return source_format(ctx,text+length,capacity-length,".%s",member)==XR_DIAG_OK;
    }
    const char *name=source_is_name(node) ? source_written_name(ctx,node) : NULL;
    return name && source_format(ctx,text,capacity,"%s",name)==XR_DIAG_OK;
}
/* Every channel that takes a message can close instead, and only an arm of its
 * own can say what happens then. */
static bool source_select_closes(SourceContext *ctx,const SourceSelectPlan *plan) {
    for(uint32_t e=0;e<plan->endpoint_count;++e) {
        const SourceSelectEndpoint *end=plan->endpoints+e;
        if(!end->sends || end->closes)continue;
        char text[96],message[256];
        if(!source_channel_text(ctx,end->written,text,sizeof(text)) || source_format(ctx,message,sizeof(message),
            "E0707: `%s` can close before it takes the message, and this `select` does not say what happens then; "
            "add an arm `closed %s => { ... }`",text,text)!=XR_DIAG_OK)
            return source_fail(ctx,end->written,XR_XIR_BAD_TYPE,"E0707: no `closed` arm can name this channel; "
                "store it in a `const` first, and add an arm `closed` for that name");
        return source_fail(ctx,end->written,XR_XIR_BAD_TYPE,message);
    }
    return true;
}
/* Reads a channel at the first arm that names it. */
static bool source_select_endpoint(SourceContext *ctx,SourceSelectPlan *plan,SourceNode *written,uint32_t kind,
    SourceValue *value) {
    SourceSelectEndpoint *end=NULL;
    for(uint32_t e=0;!end && e<plan->endpoint_count;++e)
        if(source_same_channel(ctx,plan->endpoints[e].written,written))end=plan->endpoints+e;
    if(!end) {
        end=plan->endpoints+plan->endpoint_count;
        *end=(SourceSelectEndpoint){.written=written};
        if(!expression(ctx,written,&end->value))return false;
        ++plan->endpoint_count;
    }
    const bool sender=xr_xir_type_is_sender(&ctx->types,end->value.type);
    if(kind==XR_SELECT_SEND && !sender)
        return source_fail(ctx,written,XR_XIR_BAD_TYPE,"a sending arm of `select` needs a Sender");
    if(kind==XR_SELECT_RECV && !xr_xir_type_is_receiver(&ctx->types,end->value.type))
        return source_fail(ctx,written,XR_XIR_BAD_TYPE,"a receiving arm of `select` needs a Receiver");
    if(kind==XR_SELECT_CLOSED && !xr_xir_type_is_channel(&ctx->types,end->value.type))
        return source_fail(ctx,written,XR_XIR_BAD_TYPE,"`closed` in a `select` needs a Sender or a Receiver");
    end->sends|=kind==XR_SELECT_SEND;
    end->closes|=kind==XR_SELECT_CLOSED;
    *value=end->value;return true;
}
static bool source_select_prepare(SourceContext *ctx,SourceNode *node,SourceSelectPlan *plan) {
    SourceSelectStmtForm syntax = source_select_stmt_form(ctx, node);
    if(syntax.case_count<=0||syntax.case_count>65536||!syntax.cases)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"select requires its actual arms");
    *plan=(SourceSelectPlan){.count=(uint32_t)syntax.case_count};
    plan->arms=source_alloc(ctx,plan->count,sizeof(*plan->arms));if(!plan->arms)return false;
    for(uint32_t a=0;a<plan->count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        SourceNode *arm_node=syntax.cases[a];
        if(!arm_node||!source_is(arm_node, XR_HIR_NODE_SELECT_ARM))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"select arm has no syntax owner");
        SourceSelectCaseForm arm = source_select_case_form(ctx, arm_node);
        if(!arm.body||!source_is_block(arm.body))
            return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"select arm requires a real block");
        if(arm.kind == XR_SELECT_DEFAULT || arm.kind == XR_SELECT_TIMEOUT) {
            if(plan->mode||arm.channel||arm.var_name||((arm.value != NULL) != (arm.kind == XR_SELECT_TIMEOUT)))
                return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"a `select` takes at most one default arm");
            plan->mode=arm.kind == XR_SELECT_TIMEOUT?2u:1u;
        } else {
            if (!arm.channel || (arm.kind != XR_SELECT_SEND && arm.kind != XR_SELECT_RECV &&
                arm.kind != XR_SELECT_CLOSED) || (arm.value != NULL) != (arm.kind == XR_SELECT_SEND) ||
                (arm.var_name != NULL) != (arm.kind == XR_SELECT_RECV))
                return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"this form of select arm is not supported");
            ++plan->channels;
        }
        plan->arms[a].node=arm_node;
    }
    if(!plan->channels||plan->channels>=65536u)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"select requires at least one channel arm");
    plan->operands=source_alloc(ctx,plan->channels+1,sizeof(*plan->operands));
    plan->endpoints=source_alloc(ctx,plan->channels,sizeof(*plan->endpoints));
    XrXirCallableParameter *fields=source_alloc(ctx,plan->channels+1,sizeof(*fields));
    if(!plan->operands||!plan->endpoints||!fields)return false;
    fields[0]=(XrXirCallableParameter){XR_XIR_I64,XR_PARAM_READ,0};
    uint32_t channel=0;
    for(uint32_t a=0;a<plan->count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        SourceSelectCaseForm arm = source_select_case_form(ctx, plan->arms[a].node);
        if(arm.kind == XR_SELECT_DEFAULT||arm.kind == XR_SELECT_TIMEOUT) {
            plan->arms[a].tag=plan->channels;
            if(arm.kind == XR_SELECT_TIMEOUT&&!source_expression(ctx,arm.value,
                (SourceExpectedType){true,XR_XIR_I64,false},plan->operands+plan->channels))return false;
            if(arm.kind == XR_SELECT_TIMEOUT&&plan->operands[plan->channels].type!=XR_XIR_I64)
                return source_fail(ctx,arm.value,XR_XIR_BAD_TYPE,"select timeout requires i64 milliseconds");
        } else {
            SourceValue *value=plan->operands+channel;
            if(!source_select_endpoint(ctx,plan,arm.channel,arm.kind,value))return false;
            XrXirType element=xr_xir_channel_element(&ctx->types,value->type),nullable;
            if(!source_nullable_type(ctx,element,&nullable))return false;
            if (arm.kind != XR_SELECT_RECV) {
                SourceValue payload[2] = {*value};
                XrXirCallableParameter members[2] = {
                    {value->type, XR_PARAM_READ, 0}, {element, XR_PARAM_READ, 0}
                };
                uint32_t count = arm.kind == XR_SELECT_SEND ? 2u : 1u;
                SourceNode *message=arm.value;
                if (message && source_is(message,XR_HIR_NODE_MOVE)) message=source_only(ctx,message);
                if (arm.kind == XR_SELECT_SEND && (!source_expression(ctx,message,
                    (SourceExpectedType){true,element,false},payload+1) ||
                    (message==arm.value && !source_handed_over(ctx,message,element)))) return false;
                XrXirType tuple;
                if (!source_hir_tuple_type(ctx,members,count,&tuple) ||
                    !source_tuple_construct(ctx,plan->arms[a].node,tuple,payload,count,NULL,value)) return false;
            }
            fields[channel+1]=(XrXirCallableParameter){nullable,XR_PARAM_READ,0};
            plan->arms[a].tag=channel++;
        }
    }
    return source_select_closes(ctx,plan) && source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,
        .parameters=fields,.parameter_count=plan->channels+1},&plan->result);
}
static bool source_select_arm(SourceContext *ctx,const SourceSelectArm *planned,SourceValue result) {
    SourceNode *node=planned->node;SourceSelectCaseForm arm = source_select_case_form(ctx, node);
    SourceName *saved=ctx->locals,*saved_scope=ctx->scope;XrXirTypedBodyScope typed={0};
    if(!source_hir_scope_enter(ctx,node,&typed))return false;
    ctx->scope=saved;bool ok=true;
    if(arm.kind == XR_SELECT_RECV) {
        SourceValue nullable={0},value={0};
        ok=source_tuple_projection(ctx,node,result,planned->tag+1,&nullable)&&
            source_unwrap_value(ctx,node,nullable,&value);
        SourceName *binding=ok?source_alloc(ctx,1,sizeof(*binding)):NULL;
        if(ok&&!binding)ok=false;
        if(ok) {
            *binding=(SourceName){.name=arm.var_name,.node=node,.module=ctx->module,.type=value.type,
                .kind=value.type==XR_XIR_UNIT?SOURCE_UNIT_LOCAL:SOURCE_LOCAL,
                .index=value.type==XR_XIR_UNIT?UINT32_MAX:value.id};
            ok=source_query_declare(ctx,binding,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,
                source_query_name_span(ctx,arm.var_span,binding->name))&&source_hir_value_declared(ctx,node,binding,value);
            if(ok){binding->next=ctx->locals;ctx->locals=binding;source_query_binding_type(ctx,binding);}
        }
    }
    if(ok && arm.kind==XR_SELECT_SEND && source_is(arm.value,XR_HIR_NODE_MOVE))ok=source_step(ctx,arm.value);
    if(ok)ok=statement(ctx,arm.body,false);
    ctx->locals=saved;ctx->scope=saved_scope;source_hir_scope_leave(ctx,typed);return ok;
}
static bool source_select(SourceContext *ctx,SourceNode *node) {
    SourceSelectPlan plan;SourceValue result,tag;
    if (!source_select_prepare(ctx,node,&plan)) return false;
    if(!source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_SELECT,.type=plan.result,
            .immediate=plan.mode},plan.operands,plan.channels+(plan.mode==2?1u:0u),&result)||
        !source_tuple_projection(ctx,node,result,0,&tag))return false;
    SourceFunction *body=ctx->bodies+ctx->function;
    SourcePatch *jumps=NULL;uint32_t continuing=0,frontier=body->frontier;
    for(uint32_t a=0;a<plan.count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        body->frontier=frontier;
        uint32_t branch=UINT32_MAX;
        if(a+1<plan.count) {
            SourceValue ordinal,condition;
            if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
                .immediate=plan.arms[a].tag},&ordinal)||
                !source_binary_apply(ctx,node,XR_HIR_EQUAL,tag,ordinal,&condition))return false;
            branch=body->count;
            if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
                .args={condition.id},.targets={body->block_count,0}},NULL)||!begin_block(ctx))return false;
        }
        if(!source_select_arm(ctx,plan.arms+a,result))return false;
        if(!ctx->returned) {
            SourcePatch *jump=source_alloc(ctx,1,sizeof(*jump));if(!jump)return false;
            *jump=(SourcePatch){jumps,body->count};jumps=jump;++continuing;
            if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT},NULL))return false;
        }
        if(branch!=UINT32_MAX) {
            body->recipes[branch].instruction.targets[1]=body->block_count;
            if(!begin_block(ctx))return false;
        }
    }
    body->frontier=frontier;ctx->returned=continuing==0;
    if(!continuing)return true;
    uint32_t join=body->block_count;
    return begin_block(ctx)&&patch_exits(ctx,jumps,join);
}
