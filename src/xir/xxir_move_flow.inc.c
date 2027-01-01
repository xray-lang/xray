/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_move_flow.inc.c - Availability of actual consumed owners across the CFG
 *
 * KEY CONCEPT:
 *   Successful takes clear one owner. Committed child arguments stay consumed
 *   on panic edges; whole-Cell writes restore only that Cell's own generation.
 *   A slot of the script is one owner at all of its places, and every function
 *   that uses it is a capture of it.
 */
/* A released binding is empty until the next whole write, as after a take. */
static bool move_releases_binding(const XrXirModule *module,const XrXirFunction *function,const XrXirInstruction *op) {
    return op->op==XR_XIR_RELEASE&&xr_xir_is_root(module->types,function,op->args[0]);
}
/* What a value of this type owns. The answers last as long as the context. */
static XrXirStatus move_kinds(VerifyContext *context) {
    XrXirStatus status=XR_XIR_OK;uint32_t count=context->module->types?context->module->types->count:0;
    /* Three words of work and one answer for each type. */
    if(count&&!context->owner_work)context->owner_work=xir_compile_calloc(&context->remaining,count,
        3*sizeof(*context->owner_work)+1,&status);
    return status;
}
/* A new binding takes the owner that it starts with. A scalar has none, and a
 * view leaves it where it is. */
static bool move_binds(VerifyContext *context,const XrXirFunction *function,const XrXirInstruction *op,uint32_t argument) {
    if(!xr_xir_op_starts_binding(op->op)||argument!=(op->op==XR_XIR_PLACE_INIT?1u:0u))return false;
    const XrXirTypes *types=context->module->types;XrXirOwnerKind kind;
    XrXirType type=xr_xir_operand_type(function,op->args[argument]);
    if(!xr_xir_type_node(types,type))kind=xr_xir_type_owner_kind(types,type,context->owner_work);
    else {
        XR_DCHECK(context->owner_work,"the kinds of owners are not prepared");
        uint8_t *known=(uint8_t *)(context->owner_work+(size_t)3*types->count)+
            ((uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE);
        if(!*known)*known=(uint8_t)(1+xr_xir_type_owner_kind(types,type,context->owner_work));
        kind=(XrXirOwnerKind)(*known-1);
    }
    return kind==XR_XIR_OWNER_STORAGE||kind==XR_XIR_OWNER_IDENTITY;
}
/* The rules of loans decide who holds a view and until when. */
static bool move_consumes(VerifyContext *context,const XrXirFunction *function,
    const XrXirInstruction *op,uint32_t argument) {
    return (!argument&&(op->op==XR_XIR_PLACE_TAKE||
            (op->op==XR_XIR_VALUE_TAKE&&!xr_xir_type_is_view(context->module->types,op->type))||
            move_releases_binding(context->module,function,op)))||move_binds(context,function,op,argument)||
        xr_xir_call_consumes(context->module,function,op,argument);
}
/* The slot of the script under test, or none. It has its value when the flow
 * starts: another rule refuses a use in front of its declaration. */
typedef struct MoveSlot {
    uint32_t id; /* UINT32_MAX: a Cell or a value of the function. */
    XrXirSlotNeeds needs;
} MoveSlot;
static bool move_slot_place(const MoveSlot *slot,const XrXirInstruction *op) {
    return op->op==XR_XIR_SLOT_PLACE&&(uint64_t)op->immediate==slot->id;
}
/* Whether OP names a function that uses the slot. */
static bool move_slot_used(const MoveSlot *slot,const XrXirInstruction *op,const XrXirModule *module) {
    const uint32_t function=slot->id==UINT32_MAX?UINT32_MAX:xr_xir_op_function(module,op);
    return function!=UINT32_MAX&&xr_xir_slot_needed(&slot->needs,function,slot->id);
}
static XrXirStatus move_slot_open(const XrXirFunction *function,uint32_t value,MoveSlot *slot,VerifyContext *context) {
    const XrXirDeclarations *d=context->module->declarations;
    slot->id=xr_xir_place_kind(function,value)==XR_XIR_PLACE_SLOT?
        (uint32_t)function->instructions[value-function->parameter_count].immediate:UINT32_MAX;
    if(slot->id==UINT32_MAX||slot->needs.bits)return XR_XIR_OK;
    XrXirStatus status=XR_XIR_OK;
    bool *wanted=xir_compile_calloc(&context->remaining,d->slot_count,sizeof(*wanted),&status);
    for(uint32_t s=0;wanted&&s<d->slot_count;++s)wanted[s]=d->slots[s].scoped!=0;
    if(status==XR_XIR_OK)status=xr_xir_compile_slot_needs(&context->remaining,context->module,wanted,&slot->needs);
    xr_compile_resources_free(wanted);
    return status;
}
static uint8_t move_after(const InitializationNode *node,uint32_t value,const uint8_t *aliases,VerifyContext *context) {
    uint8_t state=node->state;const XrXirInstruction *op=node->op;
    if(!op)return state;
    if(node->function->parameter_count+node->instruction==value)
        state=(uint8_t)(1u|(state&4u)|((state&2u)?4u:0u));
    if(xr_xir_op_writes_binding(node->function,op)&&(aliases[op->args[0]]&1))state=(uint8_t)(1u|(state&4u));
    uint32_t count=operand_count(node->function,op,context->module);
    for(uint32_t a=0;a<count;++a) {
        uint32_t id=xr_xir_op_uses_operand_table(op->op)?node->function->operands[op->args[0]+a]:op->args[a];
        if(!move_consumes(context,node->function,op,a)||!(aliases[id]&1))continue;
        /* A closure keeps what the end of a scope gives up. */
        state=move_releases_binding(context->module,node->function,op)?(uint8_t)(state&6u):(uint8_t)(2u|(state&4u));
    }
    return state;
}
/* A child can panic after argument commit. No handler may depend on the caller
 * retaining a consumed call argument, even if another preparation can fail. */
static uint8_t move_failed(const InitializationNode *node,const uint8_t *aliases,const XrXirModule *module) {
    if(!node->op)return node->state;
    const XrXirInstruction *op=node->op;uint8_t state=node->state;
    for(uint32_t a=0;a<operand_count(node->function,op,module);++a) {
        if(!xr_xir_call_consumes(module,node->function,op,a))continue;
        if(aliases[node->function->operands[op->args[0]+a]]&1)state=(uint8_t)(2u|(state&4u));
    }
    return state;
}
/* What a value has to do with the owner under test, a Cell or a value without
 * one. Reading a Cell takes a logical value snapshot, while a closure inside
 * that value can still capture the Cell itself. The constructor of the Cell
 * comes before every value made from it, so a value that only operations made
 * names the newest Cell. What came out of a place or past a PHI can be older.
 * A value without a Cell reaches other values through a closure alone. Monotone
 * bits describe references, never NoAlias permission. */
enum {MOVE_ALIAS_OWNER=1,MOVE_ALIAS_CAPTURE=2,MOVE_ALIAS_OLDER=4};
static void move_aliases(const XrXirModule *module,const XrXirFunction *function,
    uint32_t owner,bool cell,const MoveSlot *slot,uint8_t *aliases) {
    aliases[owner]=MOVE_ALIAS_OWNER;
    for(uint32_t i=0;slot->id!=UINT32_MAX&&i<function->instruction_count;++i)
        if(move_slot_place(slot,&function->instructions[i]))aliases[function->parameter_count+i]=MOVE_ALIAS_OWNER;
    /* Only what a function takes along leads from a value to another one. */
    bool changed=cell;
    for(uint32_t i=0;!changed&&i<function->instruction_count;++i) {
        const XrXirInstruction *op=&function->instructions[i];
        for(uint32_t p=0;op->op==XR_XIR_FUNCTION_REF&&p<op->args[1];++p)
            changed|=function->operands[op->args[0]+p]==owner;
    }
    while(changed) {
        changed=false;
        for(uint32_t i=0;i<function->instruction_count;++i) {
            const XrXirInstruction *op=&function->instructions[i];
            uint32_t destination=function->parameter_count+i;
            uint8_t bits=op->op==XR_XIR_FUNCTION_REF&&move_slot_used(slot,op,module)?MOVE_ALIAS_CAPTURE:0u;
            const uint8_t carried=cell||op->op==XR_XIR_FUNCTION_REF?UINT8_MAX:(uint8_t)~MOVE_ALIAS_OWNER;
            uint32_t count=operand_count(function,op,module);
            if(op->op==XR_XIR_PHI) {
                for(uint32_t p=0;p<count;p+=2)bits|=aliases[function->operands[op->args[0]+p+1]];
            } else for(uint32_t p=0;p<count;++p) {
                uint32_t id=xr_xir_op_uses_operand_table(op->op)?function->operands[op->args[0]+p]:op->args[p];
                bits|=aliases[id]&carried;
            }
            if(xr_xir_op_writes_binding(function,op)) {
                uint8_t stored=count>1&&aliases[op->args[1]]&carried?(uint8_t)(MOVE_ALIAS_CAPTURE|MOVE_ALIAS_OLDER):0u;
                uint32_t place=op->args[0];
                if((aliases[place]|stored)!=aliases[place]){aliases[place]|=stored;changed=true;}
            }
            XrXirPlaceKind place=xr_xir_place_kind(function,destination);
            if(place!=XR_XIR_PLACE_NONE&&!xr_xir_place_is_binding(place))bits=bits?MOVE_ALIAS_OWNER:0u;
            else if(op->type==XR_XIR_UNIT||op->type==XR_XIR_STRING||scalar(op->type))bits=0;
            else if(xr_xir_op_reads_binding(function,op)||op->op==XR_XIR_PLACE_TAKE)
                bits=bits&MOVE_ALIAS_CAPTURE?(uint8_t)(MOVE_ALIAS_CAPTURE|MOVE_ALIAS_OLDER):0u;
            else if(op->op==XR_XIR_PHI)bits|=bits&MOVE_ALIAS_CAPTURE?MOVE_ALIAS_OLDER:0u;
            else if(!xr_xir_op_borrows_binding(function,op)&&op->op!=XR_XIR_COPY&&op->op!=XR_XIR_OWNED_RETAIN&&op->op!=XR_XIR_VALUE_TAKE&&
                bits)bits=xr_xir_type_holds_function(module->types,op->type)?(uint8_t)(MOVE_ALIAS_CAPTURE|(bits&MOVE_ALIAS_OLDER)):0u;
            if((aliases[destination]|bits)!=aliases[destination]){aliases[destination]|=bits;changed=true;}
        }
    }
}
static XrXirStatus move_source(const XrXirFunction *function,uint32_t value,bool cell,
    VerifyContext *context) {
    XrXirType type=xr_xir_operand_type(function,value);uint32_t flags=0;
    if(cell) {
        if(value<function->parameter_count)return XR_XIR_BAD_VALUE;
        XrXirOp producer=function->instructions[value-function->parameter_count].op;
        if(producer!=XR_XIR_LOCAL_NEW&&producer!=XR_XIR_SLOT_PLACE)return XR_XIR_BAD_VALUE;
    } else {
        if(xr_xir_type_is_cell(context->module->types,type)||xr_xir_place_kind(function,value)!=XR_XIR_PLACE_NONE)
            return XR_XIR_BAD_VALUE;
        if(value<function->parameter_count&&xr_xir_declared_parameter_mode(context->module->types,type,
            function->consume_parameters,function->consume_parameter_count,value)!=XR_PARAM_MOVE)return XR_XIR_BAD_VALUE;
    }
    XrXirStatus status=xr_xir_compile_view_type_flags(&context->remaining,context->module->types,type,&flags);
    return status!=XR_XIR_OK?status:flags?XR_XIR_BAD_TYPE:XR_XIR_OK;
}
/* Whether a node's own step takes the owner away on this edge. */
static bool move_takes(const InitializationNode *node,bool transfer,const uint8_t *aliases,VerifyContext *context) {
    if(!node->op||node->op->op==XR_XIR_RELEASE)return false;
    for(uint32_t a=0;a<operand_count(node->function,node->op,context->module);++a) {
        if(transfer?!move_consumes(context,node->function,node->op,a):
            !xr_xir_call_consumes(context->module,node->function,node->op,a))continue;
        uint32_t id=xr_xir_op_uses_operand_table(node->op->op)?
            node->function->operands[node->op->args[0]+a]:node->op->args[a];
        if(aliases[id]&1)return true;
    }
    return false;
}
/* The move that empties the owner a use meets, for its diagnostic. A whole
 * write restores the owner, so a move before that write is not the one that
 * counts. Walk back from the use through the steps that leave the owner empty
 * until one of them takes it. A CAPTURED owner can be one that the write left
 * empty. The marks join the solved states, which nothing reads after a failure.
 * FIRST stands when the walk finds no other. */
enum {MOVE_WALK_DUE=8,MOVE_WALK_DONE=16};
static uint32_t move_reaching(InitializationGraph *graph,uint32_t use,uint32_t value,bool captured,
    const uint8_t *aliases,uint32_t first,VerifyContext *context) {
    graph->nodes[use].state=(uint8_t)(graph->nodes[use].state|MOVE_WALK_DUE);
    for(bool changed=true;changed;) {
        changed=false;
        for(uint32_t n=graph->node_count;n--;) {
            InitializationNode *node=&graph->nodes[n];
            if((node->state&(MOVE_WALK_DUE|MOVE_WALK_DONE))!=MOVE_WALK_DUE)continue;
            node->state=(uint8_t)(node->state|MOVE_WALK_DONE);changed=true;
            for(uint32_t e=node->head;e!=UINT32_MAX;e=graph->edges[e].next) {
                const InitializationEdge *edge=&graph->edges[e];
                InitializationNode *source=&graph->nodes[edge->source];
                uint8_t after=edge->transfer?move_after(source,value,aliases,context):move_failed(source,aliases,context->module);
                if((after&1u)&&!(captured&&(after&6u)))continue;
                if(move_takes(source,edge->transfer,aliases,context))return source->instruction;
                source->state=(uint8_t)(source->state|MOVE_WALK_DUE);
            }
        }
    }
    return first;
}
/* Something that needs the moved variable is used after the move: a closure
 * that captured it, or a name that was given a `ref` to it. The diagnostic
 * names the move, and the use as the related instruction. */
static XrXirStatus move_needed(const InitializationGraph *graph,uint32_t move,
    const InitializationNode *use,XrXirDiagnosticReason reason,VerifyContext *context) {
    context->location.reason=reason;
    context->location.instruction=move;context->location.block=graph->nodes[move].block;
    context->location.related=use->instruction+1;
    return XR_XIR_BAD_VALUE;
}
static XrXirStatus move_availability(InitializationGraph *graph,uint32_t value,
    const MoveSlot *slot,const uint8_t *aliases,uint32_t move,VerifyContext *context) {
    const XrXirFunction *function=graph->views[0].function;
    const bool held=slot->id!=UINT32_MAX;
    uint8_t entry=held||value<function->parameter_count;
    /* No instruction makes a slot, so none of its places is a new one. */
    if(held)value=UINT32_MAX;
    for(uint32_t n=0;n<graph->node_count;++n)graph->nodes[n].state=1;
    bool changed=true;
    while(changed) {
        changed=false;
        for(uint32_t n=0;n<graph->node_count;++n) {
            uint8_t state=n?1u:entry;
            for(uint32_t e=graph->nodes[n].head;e!=UINT32_MAX;e=graph->edges[e].next) {
                const InitializationEdge *edge=&graph->edges[e];
                const InitializationNode *source=&graph->nodes[edge->source];
                uint8_t predecessor=edge->transfer?move_after(source,value,aliases,context):
                    move_failed(source,aliases,context->module);
                /* Bit zero is must-live. May-empty captures of the current and
                 * earlier generations join separately, so a loop's fresh Cell
                 * cannot revive a closure that retained its empty predecessor. */
                state=(uint8_t)((state&predecessor&1u)|((state|predecessor)&6u));
            }
            if(state!=graph->nodes[n].state){graph->nodes[n].state=state;changed=true;}
        }
    }
    for(uint32_t n=0;n<graph->node_count;++n) {
        const InitializationNode *node=&graph->nodes[n];const XrXirInstruction *op=node->op;
        /* A release of what is perhaps held asks nothing of the ways to it. */
        if(!op||(op->op==XR_XIR_RELEASE&&op->immediate)||xr_xir_op_borrows_binding(function,op))continue;
        context->location.instruction=node->instruction;context->location.block=node->block;
        bool write=xr_xir_op_writes_binding(function,op)&&(aliases[op->args[0]]&1);
        bool available=(node->state&1u)!=0,captured_unavailable=!available||(node->state&2u)!=0,
            older_unavailable=captured_unavailable||(node->state&4u)!=0;
        context->location.reason=XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE;
        context->location.related=move+1;
        bool indirect=op->op==XR_XIR_CALL_INDIRECT||op->op==XR_XIR_INVOKE_INDIRECT,
            executing=indirect||xr_xir_op_passes_arguments(op->op);
        /* A call or a start of a function that uses the slot. */
        if(op->op!=XR_XIR_FUNCTION_REF&&move_slot_used(slot,op,context->module)&&captured_unavailable)
            return move_needed(graph,move_reaching(graph,n,value,true,aliases,move,context),node,
                XR_XIR_DIAGNOSTIC_MOVE_CAPTURED,context);
        /* What an indirect call runs is not among its operands. */
        const uint8_t runs=indirect&&(uint32_t)op->immediate!=value?aliases[(uint32_t)op->immediate]:0u;
        if(runs&&(runs&MOVE_ALIAS_OLDER?older_unavailable:captured_unavailable))
            return move_needed(graph,move_reaching(graph,n,value,true,aliases,move,context),node,
                XR_XIR_DIAGNOSTIC_MOVE_CAPTURED,context);
        if(!available&&indirect&&(uint32_t)op->immediate==value) {
            context->location.related=move_reaching(graph,n,value,false,aliases,move,context)+1;
            return XR_XIR_BAD_VALUE;
        }
        uint32_t count=operand_count(function,op,context->module);
        for(uint32_t a=0;a<count;++a) {
            if(op->op==XR_XIR_PHI) {
                uint32_t predecessor=function->operands[op->args[0]+a],id=function->operands[op->args[0]+a+1];++a;
                if(!(aliases[id]&1))continue;
                uint32_t last=function->blocks[predecessor].first+function->blocks[predecessor].count-1;
                if(move_after(&graph->nodes[last],value,aliases,context)&1u)continue;
                context->location.related=1u+(move_takes(&graph->nodes[last],true,aliases,context)?
                    last:move_reaching(graph,last,value,false,aliases,move,context));
                return XR_XIR_BAD_VALUE;
            }
            uint32_t id=xr_xir_op_uses_operand_table(op->op)?function->operands[op->args[0]+a]:op->args[a];
            if(write&&!a)continue;
            if(executing&&(aliases[id]&MOVE_ALIAS_CAPTURE)&&!((aliases[id]&MOVE_ALIAS_OWNER)&&!available)&&
                (aliases[id]&MOVE_ALIAS_OLDER?older_unavailable:captured_unavailable))
                return move_needed(graph,move_reaching(graph,n,value,true,aliases,move,context),node,
                    XR_XIR_DIAGNOSTIC_MOVE_CAPTURED,context);
            if((aliases[id]&1)&&!available) {
                uint32_t taken=move_reaching(graph,n,value,false,aliases,move,context);
                if(op->op==XR_XIR_LOAN_PLACE||op->op==XR_XIR_LOAN_OWNER)
                    return move_needed(graph,taken,node,XR_XIR_DIAGNOSTIC_MOVE_LENT,context);
                context->location.related=taken+1;
                return XR_XIR_BAD_VALUE;
            }
            if(move_consumes(context,function,op,a))
                for(uint32_t b=0;b<a;++b) {
                    uint32_t other=xr_xir_op_uses_operand_table(op->op)?function->operands[op->args[0]+b]:op->args[b];
                    if(move_consumes(context,function,op,b)&&id==other) {
                        context->location.reason=XR_XIR_DIAGNOSTIC_MOVE_TWICE;
                        context->location.related=0;
                        return XR_XIR_BAD_VALUE;
                    }
                }
        }
    }
    context->location.reason=XR_XIR_DIAGNOSTIC_NONE;
    context->location.related=0;
    return XR_XIR_OK;
}
/* How often each value is used, with two for every larger number. */
static uint8_t *move_uses(const XrXirFunction *function,VerifyContext *context,XrXirStatus *status) {
    uint8_t *uses=xir_compile_calloc(&context->remaining,(size_t)function->parameter_count+function->instruction_count,
        sizeof(*uses),status);
    for(uint32_t i=0;uses&&i<function->instruction_count;++i) {
        const XrXirInstruction *op=&function->instructions[i];
        bool table=xr_xir_op_uses_operand_table(op->op),phi=op->op==XR_XIR_PHI;
        for(uint32_t a=phi,count=operand_count(function,op,context->module);a<count;a+=phi?2:1) {
            uint8_t *used=&uses[table?function->operands[op->args[0]+a]:op->args[a]];
            *used=(uint8_t)(*used?2:1);
        }
        if(op->op==XR_XIR_CALL_INDIRECT||op->op==XR_XIR_INVOKE_INDIRECT)uses[(uint32_t)op->immediate]=2;
    }
    return uses;
}
static XrXirStatus move_check(const XrXirFunction *function,const uint8_t *waits,VerifyContext *context) {
    InitializationGraph graph={.waits=waits};uint8_t *aliases=NULL,*uses=NULL;XrXirStatus status=XR_XIR_OK;
    MoveSlot slot={.id=UINT32_MAX};
    uint32_t values=function->parameter_count+function->instruction_count,block=0;
    for(uint32_t i=0;i<function->instruction_count&&status==XR_XIR_OK;++i) {
        while(i-function->blocks[block].first>=function->blocks[block].count)++block;
        const XrXirInstruction *op=&function->instructions[i];uint32_t count=operand_count(function,op,context->module);
        for(uint32_t a=0;a<count&&status==XR_XIR_OK;++a) {
            if(xr_xir_op_starts_binding(op->op)&&(status=move_kinds(context))!=XR_XIR_OK)break;
            if(!move_consumes(context,function,op,a)||op->op==XR_XIR_RELEASE)continue;
            uint32_t value=xr_xir_op_uses_operand_table(op->op)?function->operands[op->args[0]+a]:op->args[a];
            bool cell=op->op==XR_XIR_PLACE_TAKE;
            status=move_source(function,value,cell,context);
            if(status==XR_XIR_OK)status=move_slot_open(function,value,&slot,context);
            if(status==XR_XIR_OK&&!uses)uses=move_uses(function,context,&status);
            if(status!=XR_XIR_OK)break;
            /* Each run of the block makes this value anew, and nothing else uses it. */
            if(!cell&&value>=function->parameter_count+function->blocks[block].first&&uses[value]==1)continue;
            if(!graph.nodes) {
                /* The flow also passes the bindings that this scan has yet to reach. */
                status=move_kinds(context);
                if(status==XR_XIR_OK)status=initialization_allocate(&graph,function,NULL,&context->remaining);
                if(status==XR_XIR_OK)status=initialization_connect(&graph);
                if(status==XR_XIR_OK)aliases=xir_compile_calloc(&context->remaining,values,sizeof(*aliases),&status);
            }
            if(status==XR_XIR_OK) {
                memset(aliases,0,values);move_aliases(context->module,function,value,cell,&slot,aliases);
                status=move_availability(&graph,value,&slot,aliases,i,context);
            }
        }
    }
    xr_xir_slot_needs_free(&slot.needs);
    xr_compile_resources_free(uses);xr_compile_resources_free(aliases);initialization_free(&graph);return status;
}
XR_FUNC XrXirStatus xir_compile_unwind_values_check(const XrXirCompileContext *compile_context, const XrXirModule *module,
    uint32_t function, const uint8_t *waits, XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(compile_context) || !module || function>=module->function_count || !waits)
        return XR_XIR_BAD_STRUCTURE;
    VerifyContext context={.remaining=*compile_context,.location={XR_XIR_OK,function,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0},
        .module=module,.scratch={compile_context->resources,NULL},.pending={compile_context->resources,NULL,0}};
    XrXirStatus status=move_check(&module->functions[function],waits,&context);
    if (status==XR_XIR_OK) status=initialization_check(&module->functions[function],NULL,waits,&context);
    if (status!=XR_XIR_OK && diagnostic) { *diagnostic=context.location;diagnostic->status=status; }
    xir_type_scratch_free(&context.pending);
    xr_xir_constraint_scratch_free(&context.scratch);
    xir_compile_class_method_index_free(&context.class_methods);
    xr_compile_resources_free(context.owner_work);
    return status;
}
