/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_liveness.inc.c - Finite backward borrowed demand and PHI edges
 *
 * KEY CONCEPT:
 *   Each PHI input is live on the corresponding predecessor edge.
 */
#include "xxir_view_liveness_internal.h"
#include "xxir_view_loan_internal.h"
#include "../types/xty_receive_control.h"
#include "../base/xchecks.h"
#include "xxir_view_loan_transport.inc.c"

typedef struct ViewChoice {
    uint32_t loan; /* The loan of a read through a PHI, plus one. */
    uint32_t next; /* One queue entry per value, shared by the reachable arms. */
} ViewChoice;

typedef struct ViewLive {
    const XrXirCompileContext *context;
    const XrXirModule *module;
    const XrXirFunction *function;
    const uint8_t *types;
    XrXirViewLiveVisitor visitor;
    void *user;
    XrCompileRequestControl *control;
    uint32_t progress;
    XrXirDiagnostic location,pending_location;
    ViewChoice *choices;
    uint32_t *indices,*values,*graph,*queue,*heads,*predecessors,*next;
    uint8_t *reachable,*queued;
    uint64_t *storage,*inputs,*outputs,*current,*edge,*after;
    uint32_t count,words,total,head,tail,pending,edges;
    const XirViewLoanFacts *loans;
    XirViewLoanTransport *loan_transport;
    uint64_t frame_bytes;
    bool pending_loans;
} ViewLive;
static bool view_live_type(const ViewLive *a,XrXirType type) {
    return xr_xir_type_node(a->module->types,type) &&
        (a->types[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE]&3u)!=0;
}
static bool view_live_owner(const ViewLive *a,uint32_t value) {
    if (value>=a->function->parameter_count) {
        XrXirOp op=a->function->instructions[value-a->function->parameter_count].op;
        if (xr_xir_op_is_call_invoke(op)) return false;
    }
    return view_live_type(a,xr_xir_operand_type(a->function,value));
}
static void view_live_free(ViewLive *a) {
    xr_compile_resources_free(a->choices);
    xr_compile_resources_free(a->indices);xr_compile_resources_free(a->values);
    xr_compile_resources_free(a->graph);xr_compile_resources_free(a->reachable);
    xr_compile_resources_free(a->queued);xr_compile_resources_free(a->storage);
}
static XrXirStatus view_live_allocate(ViewLive *a) {
    const XrXirFunction *f=a->function;uint64_t total=(uint64_t)f->parameter_count+f->instruction_count;
    if (!f->block_count || !f->blocks || !f->instructions || total>UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
    a->total=(uint32_t)total;
    bool choices=false;
    for (uint32_t v=0;v<a->total;++v) {
        XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        a->count+=view_live_owner(a,v);
        if (v>=f->parameter_count) {
            const XrXirInstruction *op=&f->instructions[v-f->parameter_count];
            if (op->op==XR_XIR_PLACE_LOAN && op->immediate) choices=true;
        }
    }
    if (!a->count) return XR_XIR_OK;
    a->words=a->count/64u+(a->count%64u!=0);
    uint64_t cells=((uint64_t)f->block_count*2u+3u)*a->words;
    uint64_t bytes=(total+a->count)*sizeof(uint32_t)+(uint64_t)f->block_count*(8u*sizeof(uint32_t)+2u);
    if (choices) bytes+=total*sizeof(*a->choices);
    if (bytes>SIZE_MAX || bytes>a->context->limits.frame_bytes ||
        cells>(a->context->limits.frame_bytes-bytes)/sizeof(uint64_t) || cells>SIZE_MAX/sizeof(uint64_t))
        return XR_XIR_BUDGET;
    a->frame_bytes=bytes+cells*sizeof(uint64_t);
    uint64_t loan_bytes=xir_view_loan_transport_frame_bytes(a->loan_transport);
    if (loan_bytes>a->context->limits.frame_bytes-a->frame_bytes) return XR_XIR_BUDGET;
    XrXirStatus status=XR_XIR_OK;
    if (choices) a->choices=xir_type_copy_zero(a->context,(size_t)total,sizeof(*a->choices),&status,a->control);
    a->indices=xir_compile_alloc(a->context,(size_t)total*sizeof(*a->indices),&status);
    a->values=xir_compile_alloc(a->context,(size_t)a->count*sizeof(*a->values),&status);
    a->graph=xir_type_copy_zero(a->context,f->block_count,8u*sizeof(*a->graph),&status,a->control);
    a->reachable=xir_type_copy_zero(a->context,f->block_count,1,&status,a->control);
    a->queued=xir_type_copy_zero(a->context,f->block_count,1,&status,a->control);
    a->storage=xir_type_copy_zero(a->context,(size_t)cells,sizeof(*a->storage),&status,a->control);
    if (status!=XR_XIR_OK) return status;
    uint32_t count=0;
    for (uint32_t v=0;v<a->total;++v) {
        status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        if (choices && v>=f->parameter_count) {
            const XrXirInstruction *op=&f->instructions[v-f->parameter_count];
            if (op->op==XR_XIR_PLACE_LOAN && op->immediate) {
                if (op->immediate<=v || op->immediate>=a->total) return XR_XIR_BAD_STRUCTURE;
                a->choices[op->immediate].loan=v+1;
            }
        }
        a->indices[v]=UINT32_MAX;
        if (view_live_owner(a,v)) {a->indices[v]=count;a->values[count++]=v;}
    }
    XR_CHECK(count==a->count,"borrowed demand inventory is immutable during analysis");
    a->queue=a->graph;a->heads=a->queue+f->block_count;
    a->predecessors=a->heads+f->block_count;a->next=a->predecessors+(size_t)f->block_count*3u;
    a->inputs=a->storage;a->outputs=a->inputs+(size_t)f->block_count*a->words;
    a->current=a->outputs+(size_t)f->block_count*a->words;a->edge=a->current+a->words;a->after=a->edge+a->words;
    return XR_XIR_OK;
}
static XrXirStatus view_live_row(ViewLive *a,uint64_t *to,const uint64_t *from,bool merge) {
    for (uint32_t w=0;w<a->words;++w) {
        XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        to[w]=!from?0:merge ? to[w]|from[w] : from[w];
    }
    return XR_XIR_OK;
}
static XrXirStatus view_live_value(ViewLive *a,uint64_t *bits,uint32_t value,bool use) {
    XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
    if (value>=a->total) return XR_XIR_BAD_STRUCTURE;
    uint32_t id=a->indices[value];if (id==UINT32_MAX) return XR_XIR_OK;
    uint64_t mask=UINT64_C(1)<<(id%64u);
    if (use) bits[id/64u]|=mask;else bits[id/64u]&=~mask;
    return XR_XIR_OK;
}
static XrXirStatus view_live_loan_physical(void *context,uint32_t value) {
    ViewLive *a=context;
    return view_live_value(a,a->current,value,true);
}
static XrXirStatus view_live_callable_loans(ViewLive *a,uint32_t instruction,uint32_t value) {
    const XrXirTypes *types=a->module->types;
    XrXirType type=xr_xir_operand_type(a->function,value);
    if (!a->loans || !xr_xir_type_holds_function(types,type))
        return XR_XIR_OK;
    XirViewLoanUse use={.function=a->location.function,.instruction=instruction,.value=value,
        .frame_bytes=a->frame_bytes,.physical=view_live_loan_physical,.context=a};
    XrXirStatus status=xir_view_loan_transport_use(a->loan_transport,&use);
    if (status==XR_XIR_UNRESOLVED) {
        if (!a->pending_loans) {
            a->pending_location=a->location;
            a->pending_location.instruction=instruction;
            a->pending_location.status=status;
        }
        a->pending_loans=true;return XR_XIR_OK;
    }
    return status;
}
static void view_live_enqueue(ViewLive *a,uint32_t block) {
    if (a->queued[block]) return;
    XR_CHECK(a->pending<a->function->block_count,"each liveness block has at most one pending queue entry");
    a->queue[a->tail++]=block;if (a->tail==a->function->block_count) a->tail=0;
    a->queued[block]=1;++a->pending;
}
static XrXirStatus view_live_graph(ViewLive *a) {
    const XrXirFunction *f=a->function;
    for (uint32_t b=0;b<f->block_count;++b) {
        XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        a->heads[b]=UINT32_MAX;
    }
    a->reachable[0]=1;view_live_enqueue(a,0);
    while (a->pending) {
        XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        uint32_t b=a->queue[a->head++];if (a->head==f->block_count) a->head=0;
        --a->pending;a->queued[b]=0;
        uint32_t targets[3],count=xr_xir_block_successors(f,b,targets);
        for (uint32_t e=0;e<count;++e) {
            uint32_t target=targets[e];
            if (target>=f->block_count) return XR_XIR_BAD_STRUCTURE;
            uint32_t edge=a->edges++;a->predecessors[edge]=b;a->next[edge]=a->heads[target];a->heads[target]=edge;
            if (!a->reachable[target]) {a->reachable[target]=1;view_live_enqueue(a,target);}
        }
    }
    for (uint32_t b=f->block_count;b>0;--b) {
        XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
        if (!a->reachable[b-1u]) {a->location.block=b-1u;return XR_XIR_BAD_STRUCTURE;}
        view_live_enqueue(a,b-1u);
    }
    return XR_XIR_OK;
}
/* Follow only the choices and injections that can carry a read to a use.
 * One visit per value also bounds the work when two arms use the same PHI. */
static XrXirStatus view_live_choice(ViewLive *a,uint64_t *bits,uint32_t value,bool use) {
    const XrXirFunction *f=a->function;
    if (value>=a->total) return XR_XIR_BAD_STRUCTURE;
    uint32_t last=value;
    a->choices[last].next=UINT32_MAX;
    for (uint32_t v=value;v!=UINT32_MAX;v=a->choices[v].next) {
        if (a->choices[v].loan) {
            XrXirStatus status=view_live_value(a,bits,a->choices[v].loan-1,use);
            if (status!=XR_XIR_OK) return status;
            continue;
        }
        if (v<f->parameter_count) continue;
        const XrXirInstruction *op=&f->instructions[v-f->parameter_count];
        const bool phi=op->op==XR_XIR_PHI;
        if (!phi && op->op!=XR_XIR_NULLABLE_SOME && op->op!=XR_XIR_DATA_UNION_INJECT &&
            op->op!=XR_XIR_STRUCT_GET && op->op!=XR_XIR_NULLABLE_UNWRAP) continue;
        for (uint32_t p=1;p<(phi?op->args[1]:2);p+=2) {
            XrXirStatus status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
            const uint32_t input=phi?f->operands[op->args[0]+p]:op->args[0];
            if (input<f->parameter_count || input>=v || !input || a->choices[input].next) continue;
            a->choices[last].next=input;
            a->choices[input].next=UINT32_MAX;
            last=input;
        }
    }
    for (uint32_t v=value;v!=UINT32_MAX;) {
        uint32_t next=a->choices[v].next;
        a->choices[v].next=0;
        v=next;
    }
    return XR_XIR_OK;
}
static XrXirStatus view_live_edge(ViewLive *a,uint32_t from,uint32_t target) {
    XrXirStatus status=view_live_row(a,a->edge,a->inputs+(size_t)target*a->words,false);
    if (status!=XR_XIR_OK) return status;
    const XrXirFunction *f=a->function;const XrXirBlock *block=&f->blocks[target];
    for (uint32_t i=block->first;i<block->first+block->count;++i) {

        const XrXirInstruction *op=&f->instructions[i];if (op->op!=XR_XIR_PHI) break;
        for (uint32_t p=0;p<op->args[1];p+=2) {
            status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
            if (f->operands[op->args[0]+p]!=from) continue;
            uint32_t input=f->operands[op->args[0]+p+1u];
            status=view_live_value(a,a->edge,input,true);
            if (status==XR_XIR_OK && a->choices) status=view_live_choice(a,a->edge,input,true);
            if (status!=XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
static uint32_t view_live_operands(const ViewLive *a,const XrXirInstruction *op) {
    if (op->op==XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(a->module->types,op->type)) return 0;
    if (xr_xir_op_answers(op->op)) return xr_xir_answer_operands(a->module,a->function,op->op);
    if (xr_xir_op_stores_contents(op->op)) return xr_xir_stored_contents_operands(a->module->types,a->function,op);
    return xr_xir_op_uses_operand_table(op->op) ? op->args[1] : xr_xir_op_shapes[op->op].operands;
}
static XrXirStatus view_live_instruction(ViewLive *a,uint32_t i) {
    const XrXirInstruction *op=&a->function->instructions[i];a->location.instruction=i;
    XrXirStatus status=view_live_value(a,a->current,a->function->parameter_count+i,false);
    /* A read through a choice needs all possible loans after the join,
     * never a loan from a different arm before it. */
    if (status==XR_XIR_OK && a->choices && (op->op==XR_XIR_LOAN_OWNER || op->op==XR_XIR_PHI)) {
        const bool use=op->op==XR_XIR_LOAN_OWNER;
        status=view_live_choice(a,a->current,use?op->args[0]:a->function->parameter_count+i,use);
    }
    if (status!=XR_XIR_OK || op->op==XR_XIR_PHI) return status;
    if (op->op==XR_XIR_BORROW_END) {
        for (uint32_t p=0;p<op->args[1] && status==XR_XIR_OK;++p)
            status=view_live_value(a,a->current,a->function->operands[op->args[0]+p],false);
        return status;
    }
    for (uint32_t p=0;p<view_live_operands(a,op);++p) {
        uint32_t value=xr_xir_op_uses_operand_table(op->op) ? a->function->operands[op->args[0]+p] : op->args[p];
        status=view_live_value(a,a->current,value,true);if (status!=XR_XIR_OK) return status;
        uint32_t loan=xr_xir_place_loan(a->function,value);
        if (loan!=UINT32_MAX) status=view_live_value(a,a->current,loan,true);
        if (status!=XR_XIR_OK) return status;
    }
    bool call=xr_xir_op_references_function(op->op) || xr_xir_op_is_requirement(op->op) ||
        op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE_INDIRECT;
    if (a->loans && call) for (uint32_t p=0;p<view_live_operands(a,op);++p) {
        uint32_t value=xr_xir_op_uses_operand_table(op->op)?a->function->operands[op->args[0]+p]:op->args[p];
        status=view_live_callable_loans(a,i,value);if (status!=XR_XIR_OK) return status;
    }
    if (a->loans && (op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE_INDIRECT))
        return view_live_callable_loans(a,i,(uint32_t)op->immediate);
    return XR_XIR_OK;
}
static XrXirStatus view_live_output(ViewLive *a,uint32_t b) {
    const XrXirBlock *block=&a->function->blocks[b];
    const XrXirInstruction *term=&a->function->instructions[block->first+block->count-1u];

    XrXirStatus cleared=view_live_row(a,a->current,NULL,false);if (cleared!=XR_XIR_OK) return cleared;
    for (uint32_t e=0;e<xr_xir_op_shapes[term->op].edges;++e) {
        uint32_t target=term->targets[e];
        XrXirStatus status=view_live_edge(a,b,target);
        if (status==XR_XIR_OK) status=view_live_row(a,a->current,a->edge,true);
        if (status!=XR_XIR_OK) return status;
    }
    return view_live_row(a,a->outputs+(size_t)b*a->words,a->current,false);
}
/* Steps backwards over one instruction. What the unwind tree of the block
 * reads is live in front of every point that can enter it. */
static XrXirStatus view_live_point(ViewLive *a,const XrXirBlock *block,uint32_t i) {
    XrXirStatus status=view_live_instruction(a,i);
    if (status!=XR_XIR_OK || !xr_xir_instruction_unwinds(a->function,block,i)) return status;
    return view_live_row(a,a->current,a->inputs+(size_t)(block->unwind-1u)*a->words,true);
}
static XrXirStatus view_live_solve(ViewLive *a) {
    const XrXirFunction *f=a->function;
    while (a->pending) {
        XrXirStatus poll=xir_receive_step(a->control,&a->progress);if (poll!=XR_XIR_OK) return poll;
        uint32_t b=a->queue[a->head++];if (a->head==f->block_count) a->head=0;
        --a->pending;a->queued[b]=0;a->location.block=b;
        XrXirStatus status=view_live_output(a,b);if (status!=XR_XIR_OK) return status;
        const XrXirBlock *block=&f->blocks[b];
        for (uint32_t i=block->first+block->count;i>block->first;--i) {
            status=view_live_point(a,block,i-1u);if (status!=XR_XIR_OK) return status;
        }
        bool changed=false;
        for (uint32_t w=0;w<a->words;++w) {
            status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
            uint64_t *input=&a->inputs[(size_t)b*a->words+w];changed|=*input!=a->current[w];*input=a->current[w];
        }
        if (!changed) continue;
        for (uint32_t edge=a->heads[b];edge!=UINT32_MAX;edge=a->next[edge]) {
            status=xir_receive_step(a->control,&a->progress);if (status!=XR_XIR_OK) return status;
            view_live_enqueue(a,a->predecessors[edge]);
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus view_live_emit(ViewLive *a,XrXirViewLiveEvent *event) {

    event->function=a->location.function;event->block=a->location.block;
    event->before.values=event->after.values=a->values;event->before.count=event->after.count=a->count;
    event->before.words=event->after.words=a->words;
    return a->visitor(a->user,a->context,event);
}
static XrXirStatus view_live_visit(ViewLive *a) {
    if (!a->visitor) return XR_XIR_OK;
    const XrXirFunction *f=a->function;
    for (uint32_t b=0;b<f->block_count;++b) {

        if (!a->reachable[b]) continue;
        a->location.block=b;a->location.instruction=UINT32_MAX;
        XrXirViewLiveEvent event={.kind=XR_XIR_VIEW_LIVE_ENTRY,.instruction=UINT32_MAX,.target=UINT32_MAX,
            .before={.bits=a->inputs+(size_t)b*a->words},.after={.bits=a->inputs+(size_t)b*a->words}};
        XrXirStatus status=view_live_emit(a,&event);if (status!=XR_XIR_OK) return status;
        status=view_live_row(a,a->current,a->outputs+(size_t)b*a->words,false);if (status!=XR_XIR_OK) return status;
        const XrXirBlock *block=&f->blocks[b];
        for (uint32_t i=block->first+block->count;i>block->first;--i) {
            status=view_live_row(a,a->after,a->current,false);
            if (status==XR_XIR_OK) status=view_live_point(a,block,i-1u);
            if (status!=XR_XIR_OK) return status;
            event=(XrXirViewLiveEvent){.kind=XR_XIR_VIEW_LIVE_INSTRUCTION,.instruction=i-1u,.target=UINT32_MAX,
                .before={.bits=a->current},.after={.bits=a->after}};
            status=view_live_emit(a,&event);if (status!=XR_XIR_OK) return status;
        }
        const XrXirInstruction *term=&f->instructions[block->first+block->count-1u];
        for (uint32_t e=0;e<xr_xir_op_shapes[term->op].edges;++e) {
            uint32_t target=term->targets[e];
            status=view_live_edge(a,b,target);if (status!=XR_XIR_OK) return status;
            a->location.instruction=block->first+block->count-1u;
            event=(XrXirViewLiveEvent){.kind=XR_XIR_VIEW_LIVE_EDGE,.instruction=a->location.instruction,.target=target,
                .before={.bits=a->outputs+(size_t)b*a->words},.after={.bits=a->edge}};
            status=view_live_emit(a,&event);if (status!=XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus view_liveness_run(const XrXirCompileContext *context,
    const XrXirModule *module,const XirViewLoanFacts *loans,const XirViewLiveRequest *request) {
    if (!xir_compile_context_valid(context) || !module || !module->function_count || !module->functions)
        return XR_XIR_BAD_STRUCTURE;
    uint8_t *flags=NULL;XrXirStatus status=xir_receive_poll(request->control);
    if (status==XR_XIR_OK) status=xir_compile_view_static_flags_new(context,module->types,&flags);
    if (status!=XR_XIR_OK || !flags) return status;
    XirViewLoanTransport *transport=NULL;
    if (loans) status=xir_view_loan_transport_new(context,module,loans,flags,request->control,&transport);
    bool pending=false;
    XrXirDiagnostic pending_location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    for (uint32_t f=0;f<module->function_count && status==XR_XIR_OK;++f) {

        if (xir_bodyless_callable(module,f)) {
            status=xir_bodyless_callable_verify(module,f);continue;
        }
        ViewLive a={.context=context,.module=module,.function=&module->functions[f],.types=flags,
            .visitor=request->visitor,.user=request->user,.loans=loans,.loan_transport=transport,.control=request->control,
            .location={XR_XIR_OK,f,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0}};
        status=view_live_allocate(&a);
        if (status==XR_XIR_OK && a.count) status=view_live_graph(&a);
        if (status==XR_XIR_OK && a.count) status=view_live_solve(&a);
        if (status==XR_XIR_OK && a.count) status=view_live_visit(&a);
        if (!pending && a.pending_loans) pending_location=a.pending_location;
        pending|=a.pending_loans;
        if (request->diagnostic && status!=XR_XIR_OK) {
            *request->diagnostic=a.location;request->diagnostic->status=status;
        }
        view_live_free(&a);
    }
    xir_view_loan_transport_free(transport);xr_compile_resources_free(flags);
    if (status==XR_XIR_OK && pending) {
        if (request->diagnostic) *request->diagnostic=pending_location;
        return XR_XIR_UNRESOLVED;
    }
    return status;
}
XR_FUNC XrXirStatus xir_compile_view_liveness_verified(const XrXirCompileContext *context,
    const XrXirModule *module,XrXirViewLiveVisitor visitor,void *user,XrXirDiagnostic *diagnostic) {
    XirViewLiveRequest request={visitor,user,diagnostic,NULL};
    return view_liveness_run(context,module,NULL,&request);
}
XR_FUNC XrXirStatus xir_compile_view_liveness_loans_verified(const XrXirCompileContext *context,
    const XrXirModule *module,const struct XrXirEffects *effects,const XirViewLiveRequest *request) {
    XirViewLoanFacts loans={0};
    XrXirStatus status=xir_effects_view_loan_facts(context,effects,&loans);
    if (status!=XR_XIR_OK) return status;
    if (!module || loans.restrictions.function_count!=module->function_count) return XR_XIR_BAD_STRUCTURE;
    XirViewLiveRequest callbacks=request?*request:(XirViewLiveRequest){0};
    return view_liveness_run(context,module,&loans,&callbacks);
}
XR_FUNC XrXirStatus xir_compile_view_liveness_function_verified(const XrXirCompileContext *context,
    const XrXirModule *module,uint32_t function,XrXirViewLiveVisitor visitor,void *user,XrXirDiagnostic *diagnostic,
    XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || !module || !module->functions || function>=module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    if (xir_bodyless_callable(module,function)) return xir_bodyless_callable_verify(module,function);
    uint64_t fixed=sizeof(ViewLive)+(module->types?module->types->count:0u);
    if (fixed>context->limits.frame_bytes) return XR_XIR_BUDGET;
    XrXirCompileContext remaining=*context;remaining.limits.frame_bytes-=fixed;
    uint8_t *flags=NULL;XrXirStatus status=xir_receive_poll(control);if (status!=XR_XIR_OK) return status;
    status=xir_compile_view_static_flags_new(&remaining,module->types,&flags);
    if (status!=XR_XIR_OK || !flags) return status;
    ViewLive a={.context=&remaining,.module=module,.function=module->functions+function,.types=flags,.visitor=visitor,.user=user,.control=control,
        .location={XR_XIR_OK,function,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0}};
    status=view_live_allocate(&a);
    if (status==XR_XIR_OK && a.count) status=view_live_graph(&a);
    if (status==XR_XIR_OK && a.count) status=view_live_solve(&a);
    if (status==XR_XIR_OK && a.count) status=view_live_visit(&a);
    if (status!=XR_XIR_OK && diagnostic) {*diagnostic=a.location;diagnostic->status=status;}
    view_live_free(&a);xr_compile_resources_free(flags);return status;
}
