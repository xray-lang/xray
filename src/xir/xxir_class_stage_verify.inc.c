/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_stage_verify.inc.c - Constructor-owned field transaction boundaries
 *
 * KEY CONCEPT:
 *   Only an exact wrapper or its direct child's transaction may call a field
 *   helper. An inherited class cannot omit the parent transaction entirely.
 */
#include "xxir_operand_roles.h"
#include "xxir_instruction_flow.h"

typedef struct ClassStagePair {uint32_t helper,constructor,owner;} ClassStagePair;
static uint32_t class_stage_parent(const XrXirNominalTable *table,uint32_t owner) {
    return table->declarations?table->declarations[owner].parent:table->identities[owner].parent;
}
static XrXirStatus class_stage_find(const XrXirModule *module,const uint32_t *members,uint32_t owner,uint32_t *output) {
    if(!members[owner])return XR_XIR_BAD_TYPE;
    if(members[owner]>module->function_count)return XR_XIR_BAD_STRUCTURE;
    *output=members[owner]-1;return XR_XIR_OK;
}
static XrXirStatus class_stage_pair(const XrXirModule *module,const XirClassMethodIndex *index,uint32_t helper,
    ClassStagePair *output,XrCompileRequestControl *control) {
    XrXirStatus status=xir_compile_class_stage_signature(module,index,helper,control);
    if(status!=XR_XIR_OK)return status;
    const XrXirDeclarations *d=module->declarations;
    uint32_t owner=d->functions[helper].nominal_owner-1,found=0,constructor=0;
    status=class_stage_find(module,index->field_helpers,owner,&found);
    if(status!=XR_XIR_OK)return status;
    if(found!=helper)return XR_XIR_BAD_STRUCTURE;
    status=class_stage_find(module,index->constructors,owner,&constructor);
    if(status!=XR_XIR_OK)return status;
    const XrXirFunctionIdentity *identity=&d->functions[constructor];
    const XrXirNominalTable *table=module->types->nominals;
    if(!!table->declarations==!!table->identities)return XR_XIR_BAD_STRUCTURE;
    XrXirLiteral name=table->declarations?table->declarations[owner].module:table->identities[owner].module;
    uint32_t exported=table->declarations?table->declarations[owner].exported:table->identities[owner].exported;
    if(identity->module>=d->module_count || !d->modules || identity->test_role ||
        identity->native_callable || identity->promises!=XR_XIR_FUNCTION_NO_SUSPEND ||
        identity->exported!=exported || !name.bytes ||
        d->modules[identity->module].name_length!=name.length || !d->modules[identity->module].name ||
        memcmp(name.bytes,d->modules[identity->module].name,name.length))return XR_XIR_BAD_TYPE;
    *output=(ClassStagePair){helper,constructor,owner};return XR_XIR_OK;
}
static bool class_stage_plain(const XrXirInstruction *op) {
    return !op->targets[0] && !op->targets[1] && !op->type_arguments[0] && !op->type_arguments[1];
}
static XrXirStatus class_stage_wrapper(const XrXirModule *module,ClassStagePair pair,
    XrCompileRequestControl *control) {
    const XrXirFunction *body=&module->functions[pair.constructor],*helper=&module->functions[pair.helper];
    const XrXirTypeNode *subject=xr_xir_type_node(module->types,body->result);
    uint32_t fields=subject->nominal.field_count,parameters=body->parameter_count,steps=0;
    uint64_t instructions=(uint64_t)fields+3,operands=(uint64_t)parameters+fields;
    if(instructions>UINT32_MAX || operands>UINT32_MAX || instructions+parameters>UINT32_MAX)return XR_XIR_BUDGET;
    if(helper->error_type!=XR_XIR_NEVER)return XR_XIR_UNSUPPORTED;
    if(body->block_count!=1 || !body->blocks || body->blocks[0].first ||
        body->blocks[0].count!=body->instruction_count || body->blocks[0].unwind || body->instruction_count<instructions ||
        !body->instructions || body->operand_count!=operands || (operands && !body->operands))return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *call=body->instructions;
    if(call->op!=XR_XIR_CALL || call->type!=helper->result || call->immediate!=pair.helper ||
        call->args[0] || call->args[1]!=parameters || !class_stage_plain(call))return XR_XIR_BAD_STRUCTURE;
    for(uint32_t p=0;p<parameters;++p) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(body->operands[p]!=p)return XR_XIR_BAD_STRUCTURE;
    }
    /* Only the owners of the unpacked fields may end in between. */
    uint32_t at=0,last=body->instruction_count-1;
    for(uint32_t f=0;f<fields;++f) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if((at=xr_xir_next_operation(body,at+1))>=last)return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *field=&body->instructions[at];
        if(field->op!=XR_XIR_TUPLE_FIELD || field->type!=subject->nominal.fields[f] ||
            field->args[0]!=parameters || field->args[1] || field->immediate!=f || !class_stage_plain(field) ||
            body->operands[parameters+f]!=(uint64_t)parameters+at)return XR_XIR_BAD_STRUCTURE;
    }
    if((at=xr_xir_next_operation(body,at+1))>=last || xr_xir_next_operation(body,at+1)!=last)return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *construct=&body->instructions[at],*end=&body->instructions[last];
    if(construct->op!=XR_XIR_CLASS_NEW || construct->type!=body->result || construct->args[0]!=(fields?parameters:0) ||
        construct->args[1]!=fields || construct->immediate || !class_stage_plain(construct) ||
        end->op!=XR_XIR_RETURN || end->type!=XR_XIR_UNIT || end->args[0]!=(uint64_t)parameters+at ||
        end->args[1] || end->immediate || !class_stage_plain(end))return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
/* The places of the child's fields are the first bindings of the entry block,
 * which every other block can see. END is the operation behind the last one. */
static XrXirStatus class_stage_places(const XrXirModule *module,ClassStagePair child,uint32_t call,
    uint32_t *end,XrCompileRequestControl *control) {
    const XrXirFunction *body=&module->functions[child.helper];
    const XrXirTypeNode *derived=xr_xir_type_node(module->types,module->functions[child.constructor].result);
    const XrXirNominalTable *table=module->types->nominals;
    uint32_t declared=table->declarations?table->declarations[child.owner].field_count:
        table->identities[child.owner].field_count;
    if(declared!=derived->nominal.field_count || (declared && !(table->declarations?
        (const void *)table->declarations[child.owner].fields:(const void *)table->identities[child.owner].fields)))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t at=0,steps=0;
    for(uint32_t slots=0;slots<declared;++at) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(at==call || at>=body->blocks[0].count || at>=body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *op=&body->instructions[at];
        if(op->op!=XR_XIR_LOCAL_UNINIT)continue;
        uint32_t flags=table->declarations?table->declarations[child.owner].fields[slots].flags:
            table->identities[child.owner].fields[slots].flags;
        if(op->type!=derived->nominal.fields[slots] || op->immediate!=((flags&XR_XIR_FIELD_MUTABLE)?0:1))
            return XR_XIR_BAD_STRUCTURE;
        ++slots;
    }
    *end=at;return XR_XIR_OK;
}
/* A constructor can carry a field of an unexported type without making
 * that type visible to its source body. Mark only the exact edges proved by
 * the parent call, its ordered projections and the final field tuple. */
enum {
    FIELD_PRODUCER = 2, FIELD_CONSUMER = 4, FIELD_PLACE = 8
};

/* No terminator stands between the call and the last of these writes, so they
 * all run in the block of the call, whichever block that is. */
static XrXirStatus class_stage_prefix(const XrXirModule *module,ClassStagePair child,
    ClassStagePair parent,uint32_t call,uint32_t places,XirClassStageCheck check) {
    XrCompileRequestControl *control = check.control;
    uint8_t *uses = check.transfers;
    const XrXirFunction *body=&module->functions[child.helper];
    const XrXirTypeNode *derived=xr_xir_type_node(module->types,module->functions[child.constructor].result);
    const XrXirTypeNode *base=xr_xir_type_node(module->types,module->functions[parent.constructor].result);
    uint32_t fields=base->nominal.field_count,steps=0;
    if(fields>derived->nominal.field_count || (uint64_t)call+1+2*(uint64_t)fields>=body->instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t place=0,at=call;
    for(uint32_t f=0;f<fields;++f) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        while(place<places && body->instructions[place].op!=XR_XIR_LOCAL_UNINIT) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            ++place;
        }
        if(place>=places || base->nominal.fields[f]!=derived->nominal.fields[f])return XR_XIR_BAD_TYPE;
        uint32_t projection=xr_xir_next_operation(body,at+1);
        if((at=xr_xir_next_operation(body,projection+1))>=body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *field=&body->instructions[projection],*write=&body->instructions[at];
        if(field->op!=XR_XIR_TUPLE_FIELD || field->type!=base->nominal.fields[f] ||
            field->args[0]!=(uint64_t)body->parameter_count+call || field->args[1] ||
            field->immediate!=f || !class_stage_plain(field) || write->op!=XR_XIR_PLACE_WRITE ||
            write->type!=XR_XIR_UNIT || write->args[0]!=(uint64_t)body->parameter_count+place ||
            write->args[1]!=(uint64_t)body->parameter_count+projection || write->immediate ||
            !class_stage_plain(write))return XR_XIR_BAD_STRUCTURE;
        if (uses) {
            uses[place] |= FIELD_PLACE | FIELD_PRODUCER;
            uses[projection] |= FIELD_PRODUCER | FIELD_CONSUMER;
            uses[at] |= FIELD_CONSUMER;
        }
        ++place;
    }
    if (uses) uses[call] |= FIELD_PRODUCER;
    return XR_XIR_OK;
}
typedef struct ClassStageWalk {
    const XrXirFunction *body;XrCompileRequestControl *control;
    uint32_t *pending;uint8_t *seen;
    uint32_t count,steps;
} ClassStageWalk;
static XrXirStatus class_stage_edge(void *opaque,const XirInstructionFlowEdge *edge) {
    ClassStageWalk *walk=opaque;
    const XrXirBlock *block=&walk->body->blocks[edge->target_block];
    if(edge->kind==XIR_INSTRUCTION_FLOW_NEXT)
        return edge->target-block->first<block->count?XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
    if(!walk->seen[edge->target_block]) {
        walk->seen[edge->target_block]=1;walk->pending[walk->count++]=edge->target_block;
    }
    return XR_XIR_OK;
}
/* Walk one block from AT to its end, or to STOP, and note the blocks behind it.
 * STOP is the parent call. A wait that is cancelled inside of it has not given
 * the child its fields, so the unwind tree of the call is reached before it. */
static XrXirStatus class_stage_block(ClassStageWalk *walk,uint32_t block,uint32_t at,uint32_t stop,uint32_t places) {
    const XrXirFunction *body=walk->body;const XrXirBlock *range=&body->blocks[block];
    if(!range->count)return XR_XIR_BAD_STRUCTURE;
    for(;at-range->first<range->count;++at) {
        XrXirStatus status=xir_receive_step(walk->control,&walk->steps);
        if(status==XR_XIR_OK)status=xr_xir_instruction_flow_visit(body,at,block,
            at==stop?XIR_INSTRUCTION_FLOW_UNWIND:XIR_INSTRUCTION_FLOW_ANY,class_stage_edge,walk);
        if(status!=XR_XIR_OK || at==stop)return status;
        if(stop==UINT32_MAX)continue;
        const XrXirInstruction *op=&body->instructions[at];
        if(op->op==XR_XIR_RETURN)return XR_XIR_BAD_TYPE;
        uint32_t place=op->args[0]-body->parameter_count;
        if(xr_xir_op_writes_local(body,op) && place<places && body->instructions[place].op==XR_XIR_LOCAL_UNINIT)
            return XR_XIR_UNSUPPORTED;
    }
    return XR_XIR_OK;
}
/* Every way that returns makes the parent call exactly once, and no way writes
 * a field of the child in front of it. The first walk follows what can run
 * before the call: it finds neither a return nor such a write. The second one
 * follows what runs behind the call: it never comes back to it. */
static XrXirStatus class_stage_paths(const XrXirCompileContext *context,const XrXirFunction *body,
    uint32_t call,uint32_t places,XrCompileRequestControl *control) {
    uint32_t calling=0;
    while(calling<body->block_count && call-body->blocks[calling].first>=body->blocks[calling].count)++calling;
    if(calling==body->block_count)return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=XR_XIR_OK;
    ClassStageWalk walk={.body=body,.control=control};
    walk.pending=(uint64_t)body->block_count*sizeof(*walk.pending)>SIZE_MAX?NULL:
        xir_compile_alloc(context,(size_t)body->block_count*sizeof(*walk.pending),&status);
    walk.seen=walk.pending?xir_compile_calloc(context,body->block_count,sizeof(*walk.seen),&status):NULL;
    if(!walk.seen) {
        xr_compile_resources_free(walk.pending);
        return status==XR_XIR_OK?XR_XIR_BUDGET:status;
    }
    walk.seen[0]=1;walk.pending[walk.count++]=0;
    while(status==XR_XIR_OK && walk.count) {
        uint32_t block=walk.pending[--walk.count];
        status=class_stage_block(&walk,block,body->blocks[block].first,call,places);
    }
    if(status==XR_XIR_OK) {
        memset(walk.seen,0,body->block_count);
        status=class_stage_block(&walk,calling,call,UINT32_MAX,places);
    }
    while(status==XR_XIR_OK && walk.count) {
        uint32_t block=walk.pending[--walk.count];
        status=block==calling?XR_XIR_BAD_TYPE:
            class_stage_block(&walk,block,body->blocks[block].first,UINT32_MAX,places);
    }
    xr_compile_resources_free(walk.seen);xr_compile_resources_free(walk.pending);
    return status;
}
static XrXirStatus class_stage_parent_body(const XrXirCompileContext *context,const XrXirModule *module,
    ClassStagePair pair,ClassStagePair parent,XirClassStageCheck check) {
    XrCompileRequestControl *control = check.control;
    const XrXirFunction *body=&module->functions[pair.helper];
    if(!body->block_count || !body->blocks || body->blocks[0].first ||
        !body->instruction_count || !body->instructions)return XR_XIR_BAD_STRUCTURE;
    if((uint64_t)body->parameter_count+body->instruction_count>UINT32_MAX)return XR_XIR_BUDGET;
    uint32_t calls=0,call=0,places=0,steps=0;
    for(uint32_t i=0;i<body->instruction_count;++i) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        const XrXirInstruction *op=&body->instructions[i];
        if(!xr_xir_op_references_function(op->op) || op->immediate!=parent.helper)continue;
        if(op->op!=XR_XIR_CALL || ++calls!=1)return XR_XIR_BAD_TYPE;
        call=i;
    }
    if(calls!=1)return XR_XIR_BAD_TYPE;
    XrXirStatus status=class_stage_places(module,pair,call,&places,control);
    if(status==XR_XIR_OK)status=class_stage_paths(context,body,call,places,control);
    return status==XR_XIR_OK?class_stage_prefix(module,pair,parent,call,places,check):status;
}
static XrXirStatus class_stage_return_fields(const XrXirFunction *body, uint32_t at,
    uint32_t inherited, uint8_t *uses, XrCompileRequestControl *control) {
    const XrXirInstruction *end = &body->instructions[at];
    uint32_t tuple = end->args[0] - body->parameter_count;
    if (tuple >= body->instruction_count) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *result = &body->instructions[tuple];
    if (result->op != XR_XIR_TUPLE_NEW || result->type != body->result ||
        !xr_xir_operand_table_range_valid(body, result) || result->args[1] < inherited)
        return XR_XIR_BAD_TYPE;
    uses[at] |= FIELD_CONSUMER;
    if (uses[tuple] & FIELD_PRODUCER) return XR_XIR_OK;
    uses[tuple] |= FIELD_PRODUCER | FIELD_CONSUMER;
    uint32_t place = 0, steps = 0;
    for (uint32_t f = 0; f < inherited; ++f, ++place) {
        XrXirStatus status = xir_receive_step(control,&steps);
        if (status != XR_XIR_OK) return status;
        while (place < body->instruction_count && !(uses[place] & FIELD_PLACE)) {
            status = xir_receive_step(control,&steps);
            if (status != XR_XIR_OK) return status;
            ++place;
        }
        if (place == body->instruction_count) return XR_XIR_BAD_STRUCTURE;
        if (!(uses[place] & XIR_FIELD_NAME_REQUIRED)) continue;
        uint32_t source = body->operands[result->args[0]+f] - body->parameter_count;
        if (source >= body->instruction_count) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *read = &body->instructions[source];
        if (read->op != XR_XIR_PLACE_READ || read->args[0] != body->parameter_count + place ||
            read->type != body->instructions[place].type) return XR_XIR_BAD_TYPE;
        uses[source] |= FIELD_PRODUCER | FIELD_CONSUMER;
    }
    return XR_XIR_OK;
}

static bool class_stage_private_operand(const XrXirFunction *body,const uint8_t *uses,uint32_t value) {
    uint32_t at = value - body->parameter_count;
    return at < body->instruction_count && (uses[at] & XIR_FIELD_NAME_REQUIRED);
}

/* Ordinary source operations may still use all public values. In particular
 * this proof never grants an extra read or a second write to a hidden slot. */
static XrXirStatus class_stage_check_transfers(const XrXirModule *module, const XrXirFunction *body,
    uint32_t inherited, uint8_t *uses, XrCompileRequestControl *control) {
    uint32_t steps = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control,&steps);
        if (status != XR_XIR_OK) return status;
        if (body->instructions[i].op != XR_XIR_RETURN) continue;
        status = class_stage_return_fields(body,i,inherited,uses,control);
        if (status != XR_XIR_OK) return status;
    }
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control,&steps);
        if (status != XR_XIR_OK) return status;
        if ((uses[i] & XIR_FIELD_NAME_REQUIRED) && !(uses[i] & FIELD_PRODUCER))
            return XR_XIR_BAD_TYPE;
        if (uses[i] & FIELD_CONSUMER) continue;
        const XrXirInstruction *op = &body->instructions[i];
        /* Ownership verification has already checked the exact release.
         * Ending the owner gives the constructor no access to its payload. */
        if (op->op == XR_XIR_RELEASE) continue;
        if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) &&
            class_stage_private_operand(body,uses,(uint32_t)op->immediate)) return XR_XIR_BAD_TYPE;
        bool phi = op->op == XR_XIR_PHI, table = xr_xir_op_uses_operand_table(op->op);
        uint32_t count = xir_instruction_operand_count(body,op,module);
        for (uint32_t p = phi; p < count; p += phi ? 2u : 1u) {
            status = xir_receive_step(control,&steps);
            if (status != XR_XIR_OK) return status;
            uint32_t value = table ? body->operands[op->args[0]+p] : op->args[p];
            if (class_stage_private_operand(body,uses,value)) return XR_XIR_BAD_TYPE;
        }
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_compile_class_field_transfers(const XrXirCompileContext *context,
    const XrXirModule *module,const XirClassMethodIndex *index,uint32_t function,
    uint8_t *uses,XrCompileRequestControl *control) {
    if (!module || !module->declarations || !module->declarations->functions || !module->functions ||
        function >= module->function_count || !uses || !class_method_index_covers(index,module))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    if (!table || !identity->nominal_owner || identity->nominal_owner > table->count ||
        !index->field_helpers || !index->constructors) return XR_XIR_BAD_TYPE;
    uint32_t owner = identity->nominal_owner - 1, parent = class_stage_parent(table,owner);
    if (!parent || parent > table->count) return XR_XIR_BAD_TYPE;
    uint32_t helper = 0, previous = 0;
    XrXirStatus status = class_stage_find(module,index->field_helpers,owner,&helper);
    if (status == XR_XIR_OK) status = class_stage_find(module,index->field_helpers,parent-1,&previous);
    ClassStagePair child = {0}, base = {0};
    if (status == XR_XIR_OK) status = class_stage_pair(module,index,helper,&child,control);
    if (status == XR_XIR_OK) status = class_stage_pair(module,index,previous,&base,control);
    if (status == XR_XIR_OK) status = class_stage_wrapper(module,child,control);
    if (status != XR_XIR_OK) return status;
    if (child.owner != owner || base.owner != parent-1) return XR_XIR_BAD_TYPE;
    const XrXirTypeNode *subject = xr_xir_type_node(module->types,module->functions[base.constructor].result);
    const XrXirTypeNode *derived = xr_xir_type_node(module->types,module->functions[child.constructor].result);
    uint32_t inherited = subject->nominal.field_count, steps = 0;
    if (!inherited || inherited > derived->nominal.field_count) return XR_XIR_BAD_TYPE;
    /* A received identity carries its field types in the applied type.
     * Only the inherited prefix can refer to another module's hidden type. */
    if (table->identities) {
        for (uint32_t f = inherited; f < derived->nominal.field_count; ++f) {
            status = xir_receive_step(control,&steps);
            if (status != XR_XIR_OK) return status;
            status = xr_xir_compile_type_access(context,module,function,derived->nominal.fields[f]);
            if (status != XR_XIR_OK) return status;
        }
    }
    /* The wrapper's exact body was proved above. The child's helper, unlike
     * that wrapper, also contains arbitrary user-written expressions. */
    if (function == child.constructor) return XR_XIR_OK;
    if (function != child.helper) return XR_XIR_BAD_TYPE;
    /* The call verifier already marked the exact parent projections and
     * places when it proved the control-flow paths through the parent call. */
    return class_stage_check_transfers(module,&module->functions[function],inherited,uses,control);
}

/* Another block may define an argument, before or behind the call in the list
 * of instructions. The body verifier proves that the definition dominates it. */
static XrXirStatus class_stage_arguments(const XrXirModule *module,uint32_t caller,
    uint32_t instruction,uint32_t helper,XrCompileRequestControl *control) {
    const XrXirFunction *body=&module->functions[caller],*target=&module->functions[helper];
    const XrXirInstruction *op=&body->instructions[instruction];uint32_t steps=0;
    if(op->type!=target->result || op->type_arguments[0] || op->type_arguments[1] ||
        op->args[1]!=target->parameter_count || op->args[0]>body->operand_count ||
        op->args[1]>body->operand_count-op->args[0] || (op->args[1] && !body->operands) ||
        (body->parameter_count && !body->parameters))return XR_XIR_BAD_STRUCTURE;
    for(uint32_t p=0;p<op->args[1];++p) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        uint32_t value=body->operands[op->args[0]+p];
        if(value>=(uint64_t)body->parameter_count+body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        if(xr_xir_operand_type(body,value)!=target->parameters[p])return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}
static XrXirStatus class_stage_use(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XirClassStageCheck check) {
    XrCompileRequestControl *control = check.control;
    if(!module || !module->declarations || !module->declarations->functions || !module->functions ||
        caller>=module->function_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *body=&module->functions[caller];
    if(!body->instructions || instruction>=body->instruction_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *op=&body->instructions[instruction];
    if(op->immediate<0 || (uint64_t)op->immediate>=module->function_count)return XR_XIR_BAD_STRUCTURE;
    if(op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE)return XR_XIR_BAD_TYPE;
    ClassStagePair target={0};
    XrXirStatus status=class_stage_pair(module,index,(uint32_t)op->immediate,&target,control);
    if(status==XR_XIR_OK)status=class_stage_wrapper(module,target,control);
    if(status==XR_XIR_OK)status=class_stage_arguments(module,caller,instruction,target.helper,control);
    if(status!=XR_XIR_OK)return status;
    if(caller==target.constructor)return instruction==0?XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *identity=&module->declarations->functions[caller];
    if(identity->method_kind!=XR_XIR_CONSTRUCTOR_FIELDS)return XR_XIR_BAD_TYPE;
    ClassStagePair child={0};status=class_stage_pair(module,index,caller,&child,control);
    if(status==XR_XIR_OK)status=class_stage_wrapper(module,child,control);
    if(status!=XR_XIR_OK)return status;
    const XrXirNominalTable *table=module->types->nominals;
    if(class_stage_parent(table,child.owner)!=target.owner+1)return XR_XIR_BAD_TYPE;
    const XrXirDeclarations *d=module->declarations;
    uint32_t from=identity->module,to=d->functions[target.constructor].module;
    if(!xr_xir_imports_type(d,from,to,XR_XIR_BIND_NOMINAL,target.owner) || (!xr_xir_module_same_scope(d,from,to) &&
        !d->functions[target.constructor].exported))return XR_XIR_BAD_TYPE;
    return class_stage_parent_body(context,module,child,target,check);
}
static XrXirStatus class_stage_exposed(const XrXirModule *module,uint32_t helper,
    XrCompileRequestControl *control) {
    const XrXirDeclarations *d=module->declarations;uint32_t steps=0;
    if(module->linkage_kind==XR_XIR_PROGRAM && d->entry_function==helper)return XR_XIR_BAD_TYPE;
    for(uint32_t m=0;m<d->module_count;++m) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(d->modules[m].initializer==helper)return XR_XIR_BAD_TYPE;
    }
    if(module->defaults) {
        if(module->defaults->count && !module->defaults->records)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t r=0;r<module->defaults->count;++r) {
            XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            if(module->defaults->records[r].function==helper || module->defaults->records[r].owner==helper)
                return XR_XIR_BAD_TYPE;
        }
    }
    if(d->implementations) {
        if(d->implementations->count && !d->implementations->records)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t r=0;r<d->implementations->count;++r) {
            const XrXirImplementation *record=&d->implementations->records[r];
            if(record->binding_count && !record->bindings)return XR_XIR_BAD_STRUCTURE;
            for(uint32_t b=0;b<record->binding_count;++b) {
                XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
                if(record->bindings[b].function==helper)return XR_XIR_BAD_TYPE;
            }
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus class_stage_derived(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t owner,XrCompileRequestControl *control) {
    const XrXirNominalTable *table=module->types->nominals;uint32_t parent=class_stage_parent(table,owner),steps=0;
    for(uint32_t depth=0,ancestor=parent;ancestor;++depth) {
        XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(depth>=table->count || ancestor>table->count || ancestor==owner+1)return XR_XIR_BAD_STRUCTURE;
        ancestor=class_stage_parent(table,ancestor-1);
    }
    uint32_t helper=0,parent_helper=0;
    XrXirStatus status=class_stage_find(module,index->field_helpers,owner,&helper);
    if(status==XR_XIR_OK)status=class_stage_find(module,index->field_helpers,parent-1,&parent_helper);
    ClassStagePair pair={0},base={0};
    if(status==XR_XIR_OK)status=class_stage_pair(module,index,helper,&pair,control);
    if(status==XR_XIR_OK)status=class_stage_pair(module,index,parent_helper,&base,control);
    if(status==XR_XIR_OK)status=class_stage_parent_body(context,module,pair,base,(XirClassStageCheck){control,NULL});
    return status;
}
static bool class_stage_open(const XrXirNominalTable *table, uint32_t declaration) {
    const uint32_t kind = table->declarations ? table->declarations[declaration].kind : table->identities[declaration].kind;
    const uint32_t flags = table->declarations ? table->declarations[declaration].flags : table->identities[declaration].flags;
    return kind == XR_XIR_NOMINAL_CLASS && (flags & XR_XIR_NOMINAL_OPEN);
}
XR_FUNC XrXirStatus xir_compile_class_stage_verify(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,XrCompileRequestControl *control) {
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    if(!class_method_index_covers(index,module))return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table=module->types?module->types->nominals:NULL;
    if(table && table->count && (!!table->declarations==!!table->identities))return XR_XIR_BAD_STRUCTURE;
    uint32_t steps=0;
    for(uint32_t n=0;table && n<table->count;++n) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(class_stage_parent(table,n)) {
            status=class_stage_derived(context,module,index,n,control);if(status!=XR_XIR_OK)return status;
        } else if (module->linkage_kind == XR_XIR_LIBRARY && class_stage_open(table, n)) {
            /* No child needs to be present yet. Require the helper here,
             * then verify its constructor pair with all other helpers below. */
            if (!index->field_helpers) return XR_XIR_BAD_STRUCTURE;
            uint32_t helper = 0;
            status = class_stage_find(module, index->field_helpers, n, &helper);
            if (status != XR_XIR_OK) return status;
        }
    }
    const XrXirDeclarations *d=module->declarations;
    if(!d || !d->functions)return XR_XIR_OK;
    if(module->function_count && !module->functions)return XR_XIR_BAD_STRUCTURE;
    for(uint32_t f=0;f<module->function_count;++f) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(d->functions[f].method_kind==XR_XIR_CONSTRUCTOR_FIELDS) {
            ClassStagePair pair={0};status=class_stage_pair(module,index,f,&pair,control);
            if(status==XR_XIR_OK)status=class_stage_wrapper(module,pair,control);
            if(status==XR_XIR_OK)status=class_stage_exposed(module,f,control);
            if(status!=XR_XIR_OK)return status;
        }
        const XrXirFunction *body=&module->functions[f];
        if(body->instruction_count && !body->instructions)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t i=0;i<body->instruction_count;++i) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            const XrXirInstruction *op=&body->instructions[i];
            if(!xr_xir_op_references_function(op->op) && op->op!=XR_XIR_CLASS_METHOD_REF)continue;
            if(op->immediate<0 || (uint64_t)op->immediate>=module->function_count)return XR_XIR_BAD_STRUCTURE;
            if(d->functions[op->immediate].method_kind!=XR_XIR_CONSTRUCTOR_FIELDS)continue;
            status=class_stage_use(context,module,index,f,i,(XirClassStageCheck){control,NULL});
            if(status!=XR_XIR_OK)return status;
        }
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_stage_call(const XrXirCompileContext *context,const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XirClassStageCheck check) {
    XrXirStatus status=xir_receive_poll(check.control);
    return status==XR_XIR_OK?class_stage_use(context,module,index,caller,instruction,check):status;
}
