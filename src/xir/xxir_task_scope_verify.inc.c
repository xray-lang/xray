/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A group is a real local producer, never an ordinary Task-shaped permission.
 * Backward CFG witnesses reject use after join and stale aliases across a new
 * execution of the producer; scratch is local to this complete verification. */
#include "../types/xty_receive_control.h"
#include "xxir_task_failures.h"
static XrXirStatus task_scope_origin(const XrXirFunction *function,uint32_t value,
    XrCompileRequestControl *control,uint32_t *origin) {
    *origin=UINT32_MAX;uint32_t steps=0;
    while(value>=function->parameter_count) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        uint32_t i=value-function->parameter_count;
        if(i>=function->instruction_count)return XR_XIR_BAD_VALUE;
        const XrXirInstruction *op=function->instructions+i;
        if(op->op==XR_XIR_SCOPE_BEGIN){*origin=i;return XR_XIR_OK;}
        if(op->op!=XR_XIR_COPY&&op->op!=XR_XIR_OWNED_RETAIN)return XR_XIR_OK;
        if(op->args[0]>=value)return XR_XIR_BAD_STRUCTURE;
        value=op->args[0];
    }
    return XR_XIR_OK;
}
static XrXirStatus task_scope_shape(const XrXirFunction *function,const XrXirInstruction *op,
    VerifyContext *context) {
    if(op->op!=XR_XIR_SCOPE_BEGIN&&!xr_xir_op_is_scoped_spawn(op->op)&&op->op!=XR_XIR_SCOPE_JOIN)return XR_XIR_OK;
    const XrXirModule *module=context->module;XrCompileRequestControl *control=context->control;
    uint32_t origin=UINT32_MAX,value=0;
    XrXirType type=op->type;
    if(op->op!=XR_XIR_SCOPE_BEGIN) {
        if(xr_xir_op_is_scoped_spawn(op->op)) {
            if(!op->args[1]||op->args[0]>=function->operand_count)return XR_XIR_BAD_STRUCTURE;
            value=function->operands[op->args[0]];
        } else value=op->args[0];
        XrXirStatus status=task_scope_origin(function,value,control,&origin);
        if(status!=XR_XIR_OK)return status;
        if(origin==UINT32_MAX)return XR_XIR_BAD_TYPE;
        type=xr_xir_operand_type(function,value);
        if(type!=function->instructions[origin].type)return XR_XIR_BAD_TYPE;
    }
    const XrXirTypeNode *group=xr_xir_type_node(module->types,type);
    if(!group||group->kind!=XR_XIR_TYPE_TASK||group->element!=XR_XIR_UNIT)return XR_XIR_BAD_TYPE;
    if(group->result==XR_XIR_UNIT)return XR_XIR_BAD_TYPE;
    const XrXirInstruction *begin=origin==UINT32_MAX?op:function->instructions+origin;
    /* An isolated group passes on the errors of all members that failed. */
    XrXirType thrown=group->result;
    if(begin->immediate==2&&thrown!=XR_XIR_NEVER)thrown=xir_task_failures_error(module->types,thrown);
    if(thrown==XR_XIR_UNIT)return XR_XIR_BAD_TYPE;
    XrXirProofContext proof={module,{XR_XIR_CONTEXT_FUNCTION,context->location.function,0}};
    XrXirStatus error=xr_xir_compile_type_markers_prove(&context->remaining,&proof,group->result,
        XR_XIR_CONSTRAINT_ERROR|XR_XIR_CONSTRAINT_SENDABLE);
    if(error!=XR_XIR_OK)return error;
    if(xr_xir_op_is_scoped_spawn(op->op)) {
        const XrXirTypeNode *child=xr_xir_type_node(module->types,op->type);
        if(!child||child->kind!=XR_XIR_TYPE_TASK||
            !xr_xir_error_bound_accepts(module->types,child->result,thrown))return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_SCOPE_BEGIN&&op->immediate!=0&&op->immediate!=2)return XR_XIR_BAD_STRUCTURE;
    if(op->op==XR_XIR_SCOPE_JOIN&&(op->immediate<0||op->immediate>2))return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
/* A block has two states: its whole code ran, or a cancelled wait in it ended
 * early. A join that is interrupted has not taken its group. */
typedef struct TaskScopeScratch {uint32_t *queue;unsigned char *seen;uint32_t states;} TaskScopeScratch;
static XrXirStatus task_scope_between(const Graph *graph,const XrXirFunction *function,
    const uint32_t points[3],TaskScopeScratch *scratch,XrCompileRequestControl *control) {
    uint32_t root=points[0],stop=points[1],use=points[2],steps=0;
    for(uint32_t i=0;i<scratch->states;++i) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        scratch->seen[i]=0;
    }
    uint32_t front=0,count=1;scratch->queue[0]=scratch->states;bool reached=false;
    while(front<count) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        uint32_t state=scratch->queue[front++],blocks=function->block_count;
        uint32_t block=state==scratch->states?graph->owner[use]:state%blocks;
        const XrXirBlock *range=function->blocks+block;
        uint32_t end=state==scratch->states?use:range->first+range->count-(state>=blocks);
        bool found=false;
        for(uint32_t i=end;i>range->first;) {
            --i;status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            if(i==stop){found=true;reached=true;break;}
            if(i==root)return stop==UINT32_MAX?XR_XIR_BAD_TYPE:XR_XIR_BAD_VALUE;
            const XrXirInstruction *op=function->instructions+i;
            if(op->op==XR_XIR_SCOPE_JOIN) {
                uint32_t joined=UINT32_MAX;status=task_scope_origin(function,op->args[0],control,&joined);
                if(status!=XR_XIR_OK)return status;
                if(joined==root) {
                    if(stop!=UINT32_MAX)return XR_XIR_BAD_VALUE;
                    found=true;reached=true;break;
                }
            }
        }
        if(found)continue;
        bool predecessor=false;
        for(uint32_t edge=graph->head[block];edge!=UINT32_MAX;edge=graph->next[edge]) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            uint32_t incoming=graph->predecessor[edge]+(edge<graph->unwind_edges?0:blocks);predecessor=true;
            if(scratch->seen[incoming])continue;
            scratch->seen[incoming]=1;scratch->queue[count++]=incoming;
        }
        if(!predecessor)return XR_XIR_BAD_VALUE;
    }
    return reached?XR_XIR_OK:XR_XIR_BAD_VALUE;
}
/* A group outlives no exit of its function: every way out of the scope first
 * reaches a join of this group, whichever way that join ends. A wait without
 * an unwind tree is a way out as well. */
static XrXirStatus task_scope_closed(const XrXirFunction *function,uint32_t root,uint32_t block,
    TaskScopeScratch *scratch,VerifyContext *context) {
    uint32_t steps=0,front=0,count=0,from=root+1;
    for(uint32_t i=0;i<scratch->states;++i)scratch->seen[i]=0;
    for(;;) {
        const XrXirBlock *range=function->blocks+block;
        bool joined=false,unwinds=false;
        for(uint32_t i=from;i<range->first+range->count&&!joined;++i) {
            XrXirStatus status=xir_receive_step(context->control,&steps);if(status!=XR_XIR_OK)return status;
            const XrXirInstruction *op=function->instructions+i;
            unwinds|=xr_xir_instruction_unwinds(function,range,i);
            if(i==root||op->op==XR_XIR_RETURN||op->op==XR_XIR_THROW||op->op==XR_XIR_UNWIND||
                (!range->unwind&&xr_xir_instruction_may_cancel(op))) {
                context->location.instruction=i;context->location.block=block;return XR_XIR_BAD_TYPE;
            }
            if(op->op!=XR_XIR_SCOPE_JOIN)continue;
            uint32_t origin=UINT32_MAX;
            status=task_scope_origin(function,op->args[0],context->control,&origin);if(status!=XR_XIR_OK)return status;
            joined=origin==root;
        }
        uint32_t targets[3],edges=xr_xir_block_successors(function,block,targets);
        for(uint32_t e=0;e<edges;++e) {
            bool cancelled=range->unwind&&e==edges-1;
            if(scratch->seen[targets[e]]||(cancelled?!unwinds:joined))continue;
            scratch->seen[targets[e]]=1;scratch->queue[count++]=targets[e];
        }
        if(front==count)return XR_XIR_OK;
        block=scratch->queue[front++];from=function->blocks[block].first;
    }
}
static XrXirStatus task_scope_uses(const Graph *graph,const XrXirFunction *function,VerifyContext *context) {
    bool present=false;uint32_t progress=0;XrCompileRequestControl *control=context->control;
    for(uint32_t i=0;i<function->instruction_count;++i) {
        context->location.instruction=i;context->location.block=graph->owner[i];
        XrXirStatus status=xir_receive_step(control,&progress);if(status!=XR_XIR_OK)return status;
        present|=function->instructions[i].op==XR_XIR_SCOPE_BEGIN;
    }
    if(!present)return XR_XIR_OK;
    if(function->block_count>=UINT32_MAX/2)return XR_XIR_OVERFLOW;
    uint32_t states=function->block_count*2;
    if((uint64_t)states+1>SIZE_MAX/(sizeof(uint32_t)+1))return XR_XIR_OVERFLOW;
    size_t bytes=((size_t)states+1)*(sizeof(uint32_t)+1);
    if(context->graph_capacity>context->remaining.limits.frame_bytes||
        bytes>context->remaining.limits.frame_bytes-context->graph_capacity)return XR_XIR_BUDGET;
    XrXirStatus status=XR_XIR_OK;
    void *memory=xir_compile_alloc(&context->remaining,bytes,&status);
    if(!memory)return status;
    TaskScopeScratch scratch={memory,(unsigned char *)((uint32_t *)memory+states+1),states};
    for(uint32_t i=0;status==XR_XIR_OK&&i<function->instruction_count;++i) {
        const XrXirInstruction *op=function->instructions+i;
        context->location.instruction=i;context->location.block=graph->owner[i];
        status=xir_receive_step(control,&progress);if(status!=XR_XIR_OK)break;
        if(op->op==XR_XIR_SCOPE_BEGIN) {
            status=task_scope_closed(function,i,graph->owner[i],&scratch,context);if(status!=XR_XIR_OK)break;
        }
        uint32_t count=operand_count(function,op,context->module);
        for(uint32_t a=0;status==XR_XIR_OK&&a<count;++a) {
            status=xir_receive_step(control,&progress);if(status!=XR_XIR_OK)break;
            if(op->op==XR_XIR_PHI){++a;if(a>=count){status=XR_XIR_BAD_STRUCTURE;break;}}
            uint32_t value=xr_xir_op_uses_operand_table(op->op)?function->operands[op->args[0]+a]:op->args[a],root;
            status=task_scope_origin(function,value,control,&root);
            if(status!=XR_XIR_OK||root==UINT32_MAX)continue;
            if(a||!(xr_xir_op_is_scoped_spawn(op->op)||op->op==XR_XIR_SCOPE_JOIN||op->op==XR_XIR_COPY||op->op==XR_XIR_OWNED_RETAIN)) {
                status=XR_XIR_BAD_TYPE;break;
            }
            uint32_t use=i;
            for(;;) {
                status=xir_receive_step(control,&progress);if(status!=XR_XIR_OK)break;
                uint32_t stop=value-function->parameter_count;
                status=task_scope_between(graph,function,(uint32_t[]){root,stop,use},&scratch,control);
                if(status!=XR_XIR_OK||stop==root)break;
                use=stop;value=function->instructions[stop].args[0];
            }
        }
    }
    xr_compile_resources_free(memory);return status;
}
