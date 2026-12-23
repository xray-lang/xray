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
 *   Channel element type, including an additional outer Nullable layer.
 */
typedef struct SourceSelectArm {SourceNode *node;uint32_t tag;} SourceSelectArm;
typedef struct SourceSelectPlan {
    SourceSelectArm *arms;
    SourceValue *operands;
    bool single_send;
    uint32_t count,channels,mode;
    XrXirType result;
} SourceSelectPlan;
static bool source_select_prepare(SourceContext *ctx,SourceNode *node,SourceSelectPlan *plan) {
    SourceSelectStmtForm syntax = source_select_stmt_form(ctx, node);
    if(syntax.case_count<=0||syntax.case_count>65536||!syntax.cases)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"select requires its actual arms");
    *plan=(SourceSelectPlan){.count=(uint32_t)syntax.case_count};
    plan->arms=source_alloc(ctx,plan->count,sizeof(*plan->arms));if(!plan->arms)return false;
    for(uint32_t a=0;a<plan->count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        SourceNode *arm_node=syntax.cases[a];
        if(!arm_node||source_form(ctx, arm_node)!=AST_SELECT_CASE)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"select arm has no syntax owner");
        SourceSelectCaseForm arm = source_select_case_form(ctx, arm_node);
        if(!arm.body||source_form(ctx, arm.body)!=AST_BLOCK)
            return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"select arm requires a real block");
        if(arm.kind == XR_SELECT_DEFAULT || arm.kind == XR_SELECT_TIMEOUT) {
            if(plan->mode||arm.channel||arm.var_name||((arm.value != NULL) != (arm.kind == XR_SELECT_TIMEOUT)))
                return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"select requires at most one exact fallback");
            plan->mode=arm.kind == XR_SELECT_TIMEOUT?2u:1u;
        } else {
            if (!arm.channel || (arm.kind != XR_SELECT_SEND && arm.kind != XR_SELECT_RECV &&
                arm.kind != XR_SELECT_CLOSED) || (arm.value != NULL) != (arm.kind == XR_SELECT_SEND) ||
                (arm.var_name != NULL) != (arm.kind == XR_SELECT_RECV))
                return source_fail(ctx,arm_node,XR_XIR_BAD_STRUCTURE,"select arm requires its channel and exact payload syntax");
            ++plan->channels;
        }
        plan->arms[a].node=arm_node;
    }
    if(!plan->channels||plan->channels>=65536u)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"select requires at least one channel arm");
    plan->operands=source_alloc(ctx,plan->channels+1,sizeof(*plan->operands));
    XrXirCallableParameter *fields=source_alloc(ctx,plan->channels+1,sizeof(*fields));
    if(!plan->operands||!fields)return false;
    fields[0]=(XrXirCallableParameter){XR_XIR_I64,XR_PARAM_READ,0};
    uint32_t channel=0;
    for(uint32_t a=0;a<plan->count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        SourceSelectCaseForm arm = source_select_case_form(ctx, plan->arms[a].node);
        if(arm.kind == XR_SELECT_DEFAULT||arm.kind == XR_SELECT_TIMEOUT) {
            plan->arms[a].tag=plan->channels;
            if(arm.kind == XR_SELECT_TIMEOUT&&!source_plan_expression(ctx,arm.value,
                (SourceExpectedType){true,XR_XIR_I64,false,false},plan->operands+plan->channels))return false;
            if(arm.kind == XR_SELECT_TIMEOUT&&plan->operands[plan->channels].type!=XR_XIR_I64)
                return source_fail(ctx,arm.value,XR_XIR_BAD_TYPE,"select timeout requires i64 milliseconds");
        } else {
            SourceValue *value=plan->operands+channel;
            if(!expression(ctx,arm.channel,value))return false;
            if (arm.kind == XR_SELECT_SEND) {
                if (!xr_xir_type_is_sender(&ctx->types, value->type))
                    return source_fail(ctx,arm.channel,XR_XIR_BAD_TYPE,"select send requires Sender<T>");
            } else if (!xr_xir_type_is_receiver(&ctx->types, value->type)) {
                return source_fail(ctx,arm.channel,XR_XIR_BAD_TYPE,arm.kind == XR_SELECT_CLOSED ?
                    "select closed requires Receiver<T>" : "select receive requires Receiver<T>");
            }
            XrXirType element=xr_xir_channel_element(&ctx->types,value->type),nullable;
            if(!source_nullable_type(ctx,element,&nullable))return false;
            if (arm.kind != XR_SELECT_RECV) {
                SourceValue payload[2] = {*value};
                XrXirCallableParameter members[2] = {
                    {value->type, XR_PARAM_READ, 0}, {element, XR_PARAM_READ, 0}
                };
                uint32_t count = arm.kind == XR_SELECT_SEND ? 2u : 1u;
                if (arm.kind == XR_SELECT_SEND && !source_plan_expression(ctx,arm.value,
                    (SourceExpectedType){true,element,false,false},payload+1)) return false;
                if (plan->count == 1 && arm.kind == XR_SELECT_SEND &&
                    (element == XR_XIR_I64 || element == XR_XIR_STRING)) {
                    if (payload[1].type != element)
                        return source_fail(ctx, arm.value, XR_XIR_BAD_TYPE, "select send payload differs from its channel element");
                    plan->single_send = true;
                    plan->operands[1] = payload[1];
                    return true;
                }
                XrXirType tuple;
                if (!source_hir_tuple_type(ctx,members,count,&tuple) ||
                    !source_tuple_construct(ctx,plan->arms[a].node,tuple,payload,count,NULL,value)) return false;
            }
            fields[channel+1]=(XrXirCallableParameter){nullable,XR_PARAM_READ,0};
            plan->arms[a].tag=channel++;
        }
    }
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,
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
                source_query_range(ctx,node,binding->name))&&source_hir_value_declared(ctx,node,binding,value);
            if(ok){binding->next=ctx->locals;ctx->locals=binding;source_query_binding_type(ctx,binding);}
        }
    }
    if(ok)ok=statement(ctx,arm.body,false);
    ctx->locals=saved;ctx->scope=saved_scope;source_hir_scope_leave(ctx,typed);return ok;
}
static bool source_select(SourceContext *ctx,SourceNode *node) {
    SourceSelectPlan plan;SourceValue result,tag;
    if (!source_select_prepare(ctx,node,&plan)) return false;
    if (plan.single_send) {
        /* One send with no fallback has no alternate winner. The send must
         * complete before the arm runs, including when it parks or unwinds. */
        XrXirInstruction send = {.op=XR_XIR_CHANNEL_SEND, .type=XR_XIR_I64};
        return source_recipe_group(ctx,send,plan.operands,2,NULL) &&
            source_select_arm(ctx,plan.arms,(SourceValue){0});
    }
    if(!source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_SELECT,.type=plan.result,
            .immediate=plan.mode},plan.operands,plan.channels+(plan.mode==2?1u:0u),&result)||
        !source_tuple_projection(ctx,node,result,0,&tag))return false;
    SourceFunction *body=ctx->bodies+ctx->function;
    SourceFact *entry=ctx->facts,*joined=NULL;SourceEpoch *epochs=ctx->epochs,*joined_epochs=NULL;
    SourcePatch *jumps=NULL;uint32_t continuing=0,frontier=body->frontier;
    for(uint32_t a=0;a<plan.count;++a) {
        if(!(a%64u)&&!source_request_poll(ctx,node))return false;
        ctx->facts=entry;ctx->epochs=epochs;body->frontier=frontier;
        uint32_t branch=UINT32_MAX;
        if(a+1<plan.count) {
            SourceValue ordinal,condition;
            if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
                .immediate=plan.arms[a].tag},&ordinal)||
                !source_binary_apply(ctx,node,AST_BINARY_EQ,tag,ordinal,&condition))return false;
            branch=body->count;
            if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
                .args={condition.id},.targets={body->block_count,0}},NULL)||!begin_block(ctx))return false;
        }
        if(!source_select_arm(ctx,plan.arms+a,result))return false;
        if(!ctx->returned) {
            if(!continuing){joined=ctx->facts;joined_epochs=ctx->epochs;}
            else {
                if(!source_facts_join(ctx,joined,joined_epochs,ctx->facts,ctx->epochs,&joined))return false;
                joined_epochs=ctx->epochs;
            }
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
    ctx->facts=continuing?joined:entry;ctx->epochs=continuing?joined_epochs:epochs;
    if(!continuing)return true;
    uint32_t join=body->block_count;
    return begin_block(ctx)&&patch_exits(ctx,jumps,join);
}
