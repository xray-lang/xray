/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_handler_validate.inc.c - One structural boundary for selector observations
 */
#ifndef XXIR_SOURCE_HANDLER_VALIDATE_INC_C
#define XXIR_SOURCE_HANDLER_VALIDATE_INC_C
static bool source_selector_value(const XrXirFunction *body,const XrXirSourceDebugHandler *handler,
    const XrXirSourceDebugSelector *selector,uint32_t instruction,uint32_t value) {
    return value==handler->error || (value>=body->parameter_count &&
        value-body->parameter_count>=selector->first && value-body->parameter_count<instruction);
}
/* The caller has admitted this immutable function in its complete module.
 * These checks classify synthetic cleanup; they grant no storage authority. */
static bool source_handler_cleanup_shape(const XrXirFunction *body,const XrXirInstruction *op) {
    if (op->op!=XR_XIR_VIEW_CLEANUP || op->type!=XR_XIR_UNIT || op->immediate ||
        op->targets[0] || op->targets[1] || op->type_arguments[0] || op->type_arguments[1] ||
        !op->args[1] || !body->operands || op->args[0]>body->operand_count ||
        op->args[1]>body->operand_count-op->args[0]) return false;
    for (uint32_t a=0;a<op->args[1];++a) {
        uint32_t value=body->operands[op->args[0]+a];
        if (value>=(uint64_t)body->parameter_count+body->instruction_count ||
            (a && value<=body->operands[op->args[0]+a-1])) return false;
    }
    return true;
}
static XrXirStatus source_selector_edge(
    const XrXirSourceDebugFunction *function,const XrXirFunction *body,
    const XrXirSourceDebugSelector *selector,uint32_t instruction,uint32_t block) {
    if (!body->blocks || block>=body->block_count || !function->points) return XR_XIR_BAD_STRUCTURE;
    const XrXirBlock *destination=body->blocks+block;
    if (destination->first>body->instruction_count || !destination->count ||
        destination->count>body->instruction_count-destination->first) return XR_XIR_BAD_STRUCTURE;
    uint32_t target=destination->first,end=target+destination->count;
    while (target<end && body->instructions[target].op==XR_XIR_VIEW_CLEANUP) {
        const XrXirInstruction *cleanup=body->instructions+target;
        if (!source_handler_cleanup_shape(body,cleanup) || function->points[target].statement ||
            function->points[target].flags) return XR_XIR_BAD_STRUCTURE;
        ++target;
    }
    return target<end && target>instruction && ((target>=selector->first && target<=selector->accepted) ||
        target==selector->rejected)?XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
}
static XrXirStatus source_selector_validate(
    const XrXirSourceDebugFunction *function,const XrXirFunction *body,
    const XrXirSourceDebugHandler *handler,const XrXirSourceDebugSelector *selector) {
    for (uint32_t i=selector->first;i<selector->accepted;++i) {
        const XrXirInstruction *op=&body->instructions[i];uint32_t values=0;
        switch (op->op) {
        case XR_XIR_VIEW_CLEANUP:
            if (!source_handler_cleanup_shape(body,op) || function->points[i].statement ||
                function->points[i].flags) return XR_XIR_BAD_STRUCTURE;
            break;
        case XR_XIR_CONST_INT:case XR_XIR_CONST_FLOAT:case XR_XIR_CONST_BOOL:
        case XR_XIR_CONST_RUNE:case XR_XIR_CONST_STRING:break;
        case XR_XIR_ERROR_IS:case XR_XIR_ERROR_NARROW:
            if (op->args[0]!=handler->error) return XR_XIR_BAD_STRUCTURE;
            values=1;break;
        case XR_XIR_ENUM_TAG:case XR_XIR_ENUM_GET:values=1;break;
        case XR_XIR_EQ_INT:case XR_XIR_LE_INT:case XR_XIR_GE_INT:case XR_XIR_EQUAL:values=2;break;
        case XR_XIR_BRANCH: {
            XrXirStatus status=source_selector_edge(function,body,selector,i,op->targets[1]);
            if (status!=XR_XIR_OK) return status;
            values=1;
            /* Both outgoing edges must remain in this explicit selector. */
        }
            /* fall through */
        case XR_XIR_JUMP: {
            XrXirStatus status=source_selector_edge(function,body,selector,i,op->targets[0]);
            if (status!=XR_XIR_OK) return status;
            break;
        }
        case XR_XIR_PHI:
            if (!op->args[1] || op->args[1]%2 || !body->operands || !body->blocks ||
                op->args[0]>body->operand_count || op->args[1]>body->operand_count-op->args[0]) return XR_XIR_BAD_STRUCTURE;
            for (uint32_t a=0;a<op->args[1];a+=2) {
                uint32_t block=body->operands[op->args[0]+a],value=body->operands[op->args[0]+a+1];
                if (block>=body->block_count || body->blocks[block].first<selector->first || body->blocks[block].first>=i ||
                    !source_selector_value(body,handler,selector,i,value)) return XR_XIR_BAD_STRUCTURE;
            }
            break;
        default:return XR_XIR_BAD_STRUCTURE;
        }
        for (uint32_t a=0;a<values;++a)
            if (!source_selector_value(body,handler,selector,i,op->args[a])) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
/* A cleanup winner is a new owned value from one dedicated producer edge. */
static bool source_handler_landing(const XrXirFunction *body,uint32_t producer,
    uint32_t *edge,uint32_t *value) {
    if(producer>=body->instruction_count||!body->blocks)return false;
    const XrXirInstruction *op=body->instructions+producer;
    if(op->op!=XR_XIR_CLEANUP_ERROR||op->targets[0]>=body->block_count)return false;
    const XrXirBlock *block=body->blocks+op->targets[0];
    if(block->count<2||block->first>=body->instruction_count||
        block->count>body->instruction_count-block->first)return false;
    const XrXirInstruction *first=body->instructions+block->first;
    if(first->op!=XR_XIR_INVOKE_ERROR||first->type!=XR_XIR_ERROR||first->immediate!=producer)return false;
    *edge=block->first+block->count-1;*value=body->parameter_count+block->first;
    for(uint32_t i=block->first+1;i<*edge;++i)
        if(!source_handler_cleanup_shape(body,body->instructions+i))return false;
    return body->instructions[*edge].op==XR_XIR_JUMP;
}
static bool source_handler_cleanup_route(const XrXirFunction *body,uint32_t from,
    uint32_t *producer,uint32_t *edge,uint32_t *value) {
    *producer=from;
    if(from>=body->instruction_count||!body->blocks)return false;
    const XrXirInstruction *op=body->instructions+from;
    if(op->op==XR_XIR_JUMP) {
        if(op->targets[0]>=body->block_count)return false;
        const XrXirBlock *block=body->blocks+op->targets[0];
        if(!block->count||block->first>=body->instruction_count||
            block->count>body->instruction_count-block->first)return false;
        *producer=block->first+block->count-1;
        for(uint32_t i=block->first;i<*producer;++i)
            if(!source_handler_cleanup_shape(body,body->instructions+i))return false;
    }
    return source_handler_landing(body,*producer,edge,value);
}
static XrXirStatus source_handler_edge_validate(const XrXirFunction *body,
    const XrXirSourceDebugHandler *handler,uint32_t edge,uint32_t error,uint32_t input) {
    if (edge>=body->instruction_count || (uint64_t)error>=(uint64_t)body->parameter_count+body->instruction_count ||
        (error<body->parameter_count && !body->parameters) || xr_xir_operand_type(body,error)!=XR_XIR_ERROR ||
        handler->error<body->parameter_count || handler->error-body->parameter_count>=body->instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t producer=0,next=0,winner=0;
    if(source_handler_cleanup_route(body,edge,&producer,&next,&winner)) {
        if(body->instructions[producer].args[0]!=error)return XR_XIR_BAD_STRUCTURE;
        edge=next;error=winner;
    } else if(body->instructions[edge].op==XR_XIR_JUMP) {
        for(uint32_t b=0;b<body->block_count;++b) {
            const XrXirBlock *block=body->blocks+b;
            if(!block->count||(uint64_t)block->first+block->count-1!=edge)continue;
            const XrXirInstruction *first=body->instructions+block->first;
            if(first->op!=XR_XIR_INVOKE_ERROR||first->immediate<0)break;
            producer=(uint32_t)first->immediate;
            if(source_handler_landing(body,producer,&next,&winner)&&next==edge&&
                body->instructions[producer].args[0]==error)error=winner;
            break;
        }
    }
    const XrXirInstruction *op=&body->instructions[edge],*phi=&body->instructions[handler->error-body->parameter_count];
    if ((op->op!=XR_XIR_JUMP && op->op!=XR_XIR_CLEANUP_ERROR) ||
        (op->op==XR_XIR_CLEANUP_ERROR && op->args[0]!=error) || !body->blocks ||
        op->targets[0]>=body->block_count || body->blocks[op->targets[0]].first!=handler->error-body->parameter_count ||
        phi->op!=XR_XIR_PHI || phi->type!=XR_XIR_ERROR || !phi->args[1] || phi->args[1]%2 ||
        !body->operands || phi->args[0]>body->operand_count || phi->args[1]>body->operand_count-phi->args[0] ||
        input>=phi->args[1]/2) return XR_XIR_BAD_STRUCTURE;
    uint32_t at=phi->args[0]+input*2,block=body->operands[at];
    if (body->operands[at+1]!=error || block>=body->block_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirBlock *predecessor=&body->blocks[block];
    return predecessor->count && (uint64_t)predecessor->first+predecessor->count-1==edge ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
static XrXirStatus source_debug_handler_validate(
    const XrXirSourceDebugFunction *function,const XrXirFunction *body) {
    if (!!function->handler_count!=!!function->handlers || !!function->route_count!=!!function->routes ||
        function->handler_count>body->instruction_count || function->route_count>body->instruction_count ||
        ((function->handler_count || function->route_count) && (!function->points || !body->instructions))) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t h=0;h<function->handler_count;++h) {
        const XrXirSourceDebugHandler *handler=&function->handlers[h];
        if (!handler->selector_count || !handler->selectors || handler->selector_count>body->instruction_count ||
            handler->error<body->parameter_count || handler->error-body->parameter_count>=body->instruction_count ||
            (handler->parent && (handler->parent<=h+1 || handler->parent>function->handler_count))) return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *input=&body->instructions[handler->error-body->parameter_count];
        if (input->op!=XR_XIR_PHI || input->type!=XR_XIR_ERROR) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t s=0;s<handler->selector_count;++s) {
            const XrXirSourceDebugSelector *selector=&handler->selectors[s];
            if (selector->first<=handler->error-body->parameter_count || selector->first>selector->accepted ||
                selector->accepted>=body->instruction_count ||
                !(function->points[selector->accepted].flags&XR_XIR_SOURCE_DEBUG_HANDLER_ACCEPT) ||
                (selector->rejected!=UINT32_MAX && (selector->rejected<=selector->accepted || selector->rejected>=body->instruction_count)) ||
                (s && handler->selectors[s-1].rejected!=selector->first)) return XR_XIR_BAD_STRUCTURE;
            if (selector->rejected==UINT32_MAX) {
                if (s+1!=handler->selector_count || selector->first!=selector->accepted ||
                    handler->parent || handler->propagation!=UINT32_MAX || handler->propagation_input!=UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
            } else {
                const XrXirInstruction *test=&body->instructions[selector->first];
                if (test->op!=XR_XIR_ERROR_IS || test->args[0]!=handler->error) return XR_XIR_BAD_STRUCTURE;
            }
            XrXirStatus status=source_selector_validate(function,body,handler,selector);if (status!=XR_XIR_OK) return status;
        }
        uint32_t rejected=handler->selectors[handler->selector_count-1].rejected;
        if (rejected!=handler->propagation) return XR_XIR_BAD_STRUCTURE;
        if (rejected!=UINT32_MAX) {
            const XrXirInstruction *op=&body->instructions[rejected];
            if (handler->parent) {
                if (op->op!=XR_XIR_JUMP && op->op!=XR_XIR_CLEANUP_ERROR) return XR_XIR_BAD_STRUCTURE;
                XrXirStatus status=source_handler_edge_validate(body,&function->handlers[handler->parent-1],rejected,handler->error,handler->propagation_input);
                if (status!=XR_XIR_OK) return status;
            } else if (op->op!=XR_XIR_THROW || handler->propagation_input!=UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
            if (op->op!=XR_XIR_JUMP && op->args[0]!=handler->error) return XR_XIR_BAD_STRUCTURE;
        }
    }
    for (uint32_t r=0;r<function->route_count;++r) {
        const XrXirSourceDebugRoute *route=&function->routes[r];
        if (route->instruction>=body->instruction_count || !route->handler || route->handler>function->handler_count ||
            (r && function->routes[r-1].instruction>=route->instruction)) return XR_XIR_BAD_STRUCTURE;
        XrXirOp op=body->instructions[route->instruction].op;
        bool invocation=op==XR_XIR_INVOKE || op==XR_XIR_INVOKE_INDIRECT || op==XR_XIR_INVOKE_DEFAULT || op==XR_XIR_INVOKE_JSON_NUMBER ||
            op==XR_XIR_TASK_AWAIT || op==XR_XIR_TASK_TIMEOUT || op==XR_XIR_SCOPE_JOIN;
        bool thrown=false;uint32_t low=0,high=function->throw_count;
        while (!invocation && low<high) {
            uint32_t middle=low+(high-low)/2,position=function->throw_sites[middle].instruction;
            if (position<route->instruction) low=middle+1;
            else if (position>route->instruction) high=middle;
            else { thrown=function->throw_sites[middle].operand==route->error;break; }
        }
        if (!invocation && !thrown) return XR_XIR_BAD_STRUCTURE;
        if (invocation) {
            const XrXirInstruction *call=&body->instructions[route->instruction];
            if (!body->blocks || call->targets[1]>=body->block_count || route->error<body->parameter_count ||
                route->error-body->parameter_count>=body->instruction_count) return XR_XIR_BAD_STRUCTURE;
            const XrXirBlock *error=&body->blocks[call->targets[1]];
            const XrXirInstruction *value=&body->instructions[route->error-body->parameter_count];
            if(error->count<2||error->first>=body->instruction_count||
                error->count>body->instruction_count-error->first)return XR_XIR_BAD_STRUCTURE;
            uint32_t final=error->first+error->count-1,edge=final,winner=0,producer=0;
            if(source_handler_cleanup_route(body,final,&producer,&edge,&winner)&&
                body->instructions[producer].args[0]!=route->error)return XR_XIR_BAD_STRUCTURE;
            if (error->first!=route->error-body->parameter_count ||
                edge!=route->edge || value->op!=XR_XIR_INVOKE_ERROR ||
                value->immediate!=route->instruction) return XR_XIR_BAD_STRUCTURE;
            for (uint32_t i=error->first+1;i<final;++i) {
                const XrXirInstruction *cleanup=body->instructions+i;
                if (!source_handler_cleanup_shape(body,cleanup) || function->points[i].statement ||
                    function->points[i].flags) return XR_XIR_BAD_STRUCTURE;
            }
        } else if (route->edge!=route->instruction) {
            uint32_t edge=0,winner=0,producer=0;
            if(!source_handler_cleanup_route(body,route->instruction,&producer,&edge,&winner)||edge!=route->edge)
                return XR_XIR_BAD_STRUCTURE;
        }
        XrXirStatus status=source_handler_edge_validate(body,&function->handlers[route->handler-1],route->edge,route->error,route->input);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

#endif // XXIR_SOURCE_HANDLER_VALIDATE_INC_C
