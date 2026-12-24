/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_local_errors.inc.c - Function-local declared error validation
 *
 * KEY CONCEPT:
 *   Every function checks its own escaping values against its declaration.
 *   Calls read signatures only. No function body, error summary or proof is
 *   retained after this synchronous check of the actual current input.
 */
#include "xxir_local_errors.h"
#include "xxir_native_callable.h"
#include "../types/xty_task_result.h"

typedef struct LocalErrorAtom { XrXirType type;uint32_t variant; } LocalErrorAtom;
/* One verification of one module. Only the module enum prefix is invariant.
 * The remaining slots are scratch for the current function's substitutions
 * and type parameters, never facts about a previous function. */
typedef struct LocalErrorAtoms {
    LocalErrorAtom *items;
    uint32_t prefix_count,capacity;
    bool prepared;
} LocalErrorAtoms;
typedef struct LocalErrorCfg {
    const XrXirCompileContext *memory;
    const XrXirModule *input;
    XrXirFunction head;
    EffectTerms terms;
    XrXirInstruction *operations;
    XrXirType *types,*calls;
    const LocalErrorAtom *atoms;
    uint32_t *slots,*tracked,*roots,*queue; /* tracked names the value of each slot. */
    uint8_t *reachable,*queued;
    uint64_t *states,*row,*edge,*snapshot,*temporary;
    uint32_t function,block,instruction,values,active,atom_count,words,pending,front,back;
    size_t stride;
    XrXirType bound;
    XrXirDiagnostic *diagnostic;
} LocalErrorCfg;

static void *local_error_alloc(LocalErrorCfg *cfg,uint64_t count,size_t size,XrXirStatus *status) {
    if (*status!=XR_XIR_OK) return NULL;
    if (!count) return NULL;
    if (!size || count>SIZE_MAX/size) { *status=XR_XIR_OVERFLOW;return NULL; }
    return xir_compile_calloc(cfg->memory,(size_t)count,size,status);
}
static void local_error_free(LocalErrorCfg *cfg) {
    xr_compile_resources_free(cfg->operations);xr_compile_resources_free(cfg->types);
    xr_compile_resources_free(cfg->calls);
    xr_compile_resources_free(cfg->slots);xr_compile_resources_free(cfg->tracked);xr_compile_resources_free(cfg->roots);
    xr_compile_resources_free(cfg->queue);xr_compile_resources_free(cfg->reachable);
    xr_compile_resources_free(cfg->queued);xr_compile_resources_free(cfg->states);
    xr_compile_resources_free(cfg->row);xr_compile_resources_free(cfg->edge);
    xr_compile_resources_free(cfg->snapshot);xr_compile_resources_free(cfg->temporary);
    effect_terms_free(&cfg->terms);
}
static XrXirStatus local_error_failure(LocalErrorCfg *cfg,XrXirStatus status) {
    if (cfg->diagnostic) *cfg->diagnostic=(XrXirDiagnostic){status,cfg->function,
        cfg->block,cfg->instruction,XR_XIR_DIAGNOSTIC_NONE,0};
    return status;
}
static XrXirType local_error_payload(const XrXirTypes *types,XrXirType type) {
    return xr_xir_type_is_cell(types,type)?xr_xir_cell_element(types,type):type;
}
static bool local_error_active(const XrXirTypes *types,XrXirType type) {
    type=local_error_payload(types,type);
    return type==XR_XIR_ERROR || xr_xir_type_is_enum(types,type) ||
        ((uint32_t)type>=XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type<XR_XIR_TYPE_PARAMETER_LIMIT);
}
static bool local_error_copy(XrXirOp op) {
    return op==XR_XIR_COPY || op==XR_XIR_SCALAR_COPY || op==XR_XIR_ERROR_ERASE ||
        op==XR_XIR_ERROR_NARROW || op==XR_XIR_OWNED_RETAIN;
}
static XrXirOp local_error_producer(const LocalErrorCfg *cfg,uint32_t value) {
    uint32_t first=cfg->head.parameter_count;
    return value<first || value-first>=cfg->head.instruction_count ? XR_XIR_INVALID : cfg->operations[value-first].op;
}
/* A reference to a whole binding holds what the binding holds. */
static bool local_error_borrows(const LocalErrorCfg *cfg,const XrXirInstruction *op) {
    return op->op==XR_XIR_PLACE_BORROW &&
        xr_xir_place_is_binding(xr_xir_place_op_kind(local_error_producer(cfg,op->args[0])));
}
static uint64_t *local_error_value(LocalErrorCfg *cfg,uint64_t *row,uint32_t value) {
    return value<cfg->values && cfg->slots[value]!=UINT32_MAX ?
        row+(size_t)cfg->slots[value]*cfg->words:NULL;
}
static const uint64_t *local_error_read(LocalErrorCfg *cfg,const uint64_t *row,uint32_t value) {
    return value<cfg->values && cfg->slots[value]!=UINT32_MAX ?
        row+(size_t)cfg->slots[value]*cfg->words:cfg->temporary+cfg->words;
}
static bool local_error_any(const uint64_t *set,uint32_t words) {
    for (uint32_t w=0;w<words;++w) if (set[w]) return true;
    return false;
}
static bool local_error_join(uint64_t *to,const uint64_t *from,size_t words) {
    bool changed=false;
    for (size_t w=0;w<words;++w) { uint64_t joined=to[w]|from[w];changed|=joined!=to[w];to[w]=joined; }
    return changed;
}
static void local_error_type(LocalErrorCfg *cfg,XrXirType type,uint64_t *set) {
    type=local_error_payload(&cfg->terms.types,type);
    if (type==XR_XIR_ERROR) { set[0]|=1;return; }
    /* The bound relation depends on the enum type, not its variant. */
    for (uint32_t a=0;a<cfg->atom_count;) {
        XrXirType actual=cfg->atoms[a].type;
        bool accepted=xr_xir_error_bound_accepts(&cfg->terms.types,actual,type);
        do {
            if (accepted) set[(a+1)/64]|=UINT64_C(1)<<((a+1)%64);
            ++a;
        } while (a<cfg->atom_count && cfg->atoms[a].type==actual);
    }
}
static XrXirStatus local_error_subset_bound(LocalErrorCfg *cfg,const uint64_t *set,XrXirType bound) {
    if (bound==XR_XIR_ERROR) return XR_XIR_OK;
    if (set[0]&1) return local_error_failure(cfg,XR_XIR_BAD_TYPE);
    for (uint32_t a=0;a<cfg->atom_count;++a)
        if ((set[(a+1)/64]&(UINT64_C(1)<<((a+1)%64))) && !xr_xir_error_bound_accepts(&cfg->terms.types,cfg->atoms[a].type,bound))
            return local_error_failure(cfg,XR_XIR_BAD_TYPE);
    return XR_XIR_OK;
}
static XrXirStatus local_error_subset(LocalErrorCfg *cfg,const uint64_t *set) {
    return local_error_subset_bound(cfg,set,cfg->bound);
}
static XrXirStatus local_error_substitute(LocalErrorCfg *cfg,const XrXirInstruction *op,
    XrXirType type,XrXirType *output) {
    uint32_t first=op->type_arguments[0],count=op->type_arguments[1];
    const XrXirGeneric *caller=cfg->input->generics?&cfg->input->generics[cfg->function]:NULL;
    if ((count && (!caller || !caller->arguments || first>caller->argument_count ||
        count>caller->argument_count-first)) || (!count && first)) return XR_XIR_BAD_STRUCTURE;
    XrXirGeneric arguments={0};arguments.argument_count=count;
    arguments.arguments=count?caller->arguments+first:NULL;
    return effect_terms_substitute(&cfg->terms,type,&arguments,output);
}
static XrXirStatus local_error_call(LocalErrorCfg *cfg,const XrXirInstruction *op,XrXirType *output) {
    *output=XR_XIR_NEVER;uint32_t target=UINT32_MAX;
    if (op->op==XR_XIR_CALL || op->op==XR_XIR_INVOKE) {
        if (op->immediate<0 || (uint64_t)op->immediate>=cfg->input->function_count) return XR_XIR_BAD_STRUCTURE;
        target=(uint32_t)op->immediate;
    } else if (op->op==XR_XIR_INVOKE_JSON_PARSE) {
        /* Structural admission proves both readers have the source bound. */
        *output=cfg->head.error_type;
        return XR_XIR_OK;
    } else if (op->op==XR_XIR_CALL_DEFAULT || op->op==XR_XIR_INVOKE_DEFAULT) {
        const uint32_t *identity=xr_xir_default_identity(op);const XrXirDefaultBinding *binding=NULL;
        XirMetadataDomain domain=xir_metadata_domain_from_module(cfg->input);
        XrXirStatus status=xir_metadata_default_lookup(cfg->memory,&domain,identity[0],identity[1],&binding);
        if (status!=XR_XIR_OK) return status;
        if (!binding) return XR_XIR_BAD_STRUCTURE;
        target=binding->function;
    } else if (op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE_INDIRECT) {
        if (op->immediate<0 || (uint64_t)op->immediate>=cfg->values) return XR_XIR_BAD_STRUCTURE;
        *output=xr_xir_callable_error(cfg->input->types,cfg->types[(uint32_t)op->immediate]);
        return *output==XR_XIR_UNIT?XR_XIR_BAD_TYPE:XR_XIR_OK;
    } else if (op->op==XR_XIR_CALL_REQUIREMENT) {
        const XrXirInterfaceTable *table=cfg->input->types->interfaces;
        if (!table || !table->declarations || op->targets[0]>=table->count) return XR_XIR_BAD_STRUCTURE;
        const XrXirInterfaceDeclaration *owner=&table->declarations[op->targets[0]];
        if (op->targets[1]>=owner->method_count) return XR_XIR_BAD_STRUCTURE;
        XrXirType error=xr_xir_callable_error(cfg->input->types,owner->methods[op->targets[1]].signature);
        if (error==XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
        return local_error_substitute(cfg,op,error,output);
    } else if (op->op==XR_XIR_SCOPE_JOIN) {
        if(op->args[0]>=cfg->values)return XR_XIR_BAD_STRUCTURE;
        const XrXirTypeNode *task=xr_xir_type_node(&cfg->terms.types,cfg->types[op->args[0]]);
        if(!task||task->kind!=XR_XIR_TYPE_TASK||task->element!=XR_XIR_UNIT||task->result==XR_XIR_UNIT)return XR_XIR_BAD_TYPE;
        *output=task->result;return XR_XIR_OK;
    } else if (op->op==XR_XIR_TASK_AWAIT || op->op==XR_XIR_TASK_TIMEOUT) {
        if (op->args[0]>=cfg->values) return XR_XIR_BAD_STRUCTURE;
        const XrXirTypeNode *task=xr_xir_type_node(&cfg->terms.types,cfg->types[op->args[0]]);
        if (!task || task->kind!=XR_XIR_TYPE_TASK || task->result==XR_XIR_UNIT)
            return XR_XIR_BAD_TYPE;
        *output=op->op==XR_XIR_TASK_TIMEOUT ? op->type : task->result;return XR_XIR_OK;
    }
    else if (op->op==XR_XIR_ITERATOR_HAS_NEXT || op->op==XR_XIR_ITERATOR_NEXT || op->op==XR_XIR_ITERATOR_NTH) {
        if (op->args[0]>=cfg->values) return XR_XIR_BAD_STRUCTURE;
        const XrXirTypeNode *type=xr_xir_type_node(cfg->input->types,cfg->types[op->args[0]]);
        if (!type || type->kind!=XR_XIR_TYPE_ITERATOR || type->result==XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
        *output=type->result;return XR_XIR_OK;
    } else return XR_XIR_OK;
    if (target>=cfg->input->function_count) return XR_XIR_BAD_STRUCTURE;
    return local_error_substitute(cfg,op,cfg->input->functions[target].error_type,output);
}
static const XrXirFunctionIdentity *local_error_identity(const XrXirModule *input,uint32_t function) {
    const XrXirDeclarations *d=input->declarations;
    return d && d->functions && function<input->function_count ? &d->functions[function] : NULL;
}
static XrXirStatus local_error_prepare(LocalErrorCfg *cfg) {
    if (cfg->function>=cfg->input->function_count) return XR_XIR_BAD_STRUCTURE;
    cfg->head=cfg->input->functions[cfg->function];
    XrXirStatus status=XR_XIR_OK;
    cfg->bound=cfg->head.error_type;
    const XrXirFunctionIdentity *identity = local_error_identity(cfg->input, cfg->function);
    if (identity && identity->native_callable) return xir_native_callable_verify(cfg->input,cfg->function);
    if (identity && (identity->promises & XR_XIR_FUNCTION_PACKAGE_C))
        return cfg->bound == XR_XIR_NEVER && !cfg->head.block_count ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    if (cfg->input->declarations &&
        (cfg->input->declarations->functions[cfg->function].promises&XR_XIR_FUNCTION_GENERATOR)) {
        const XrXirTypeNode *iterator=xr_xir_type_node(cfg->input->types,cfg->head.result);
        if (!iterator || iterator->kind!=XR_XIR_TYPE_ITERATOR) return XR_XIR_BAD_TYPE;
        cfg->bound=iterator->result;
    }
    if (cfg->bound==XR_XIR_UNIT || !cfg->head.block_count ||
        (uint64_t)cfg->head.parameter_count+cfg->head.instruction_count>UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
    cfg->values=cfg->head.parameter_count+cfg->head.instruction_count;
    cfg->terms=(EffectTerms){.types=*cfg->input->types,.remaining=cfg->memory};
    cfg->operations=local_error_alloc(cfg,cfg->head.instruction_count,sizeof(*cfg->operations),&status);
    cfg->types=local_error_alloc(cfg,cfg->values,sizeof(*cfg->types),&status);
    cfg->calls=local_error_alloc(cfg,cfg->head.instruction_count,sizeof(*cfg->calls),&status);
    cfg->slots=local_error_alloc(cfg,cfg->values,sizeof(*cfg->slots),&status);
    cfg->roots=local_error_alloc(cfg,cfg->values,sizeof(*cfg->roots),&status);
    if (status!=XR_XIR_OK) return status;
    for (uint32_t v=0;v<cfg->head.parameter_count;++v) cfg->types[v]=cfg->head.parameters[v];
    for (uint32_t i=0;i<cfg->head.instruction_count;++i) {
        const XrXirInstruction *actual=&cfg->head.instructions[i];
        if (!actual || actual->op<=XR_XIR_INVALID || actual->op>=XR_XIR_OP_COUNT) return XR_XIR_BAD_STRUCTURE;
        cfg->operations[i]=*actual;cfg->types[cfg->head.parameter_count+i]=actual->type;
    }
    for (uint32_t v=0;v<cfg->values;++v) {
        cfg->slots[v]=local_error_active(&cfg->terms.types,cfg->types[v])?cfg->active++:UINT32_MAX;
        cfg->roots[v]=v;
        if (v>=cfg->head.parameter_count) {
            const XrXirInstruction *op=&cfg->operations[v-cfg->head.parameter_count];
            if ((local_error_copy(op->op) || local_error_borrows(cfg,op)) && op->args[0]<v) cfg->roots[v]=cfg->roots[op->args[0]];
        }
    }
    cfg->tracked=local_error_alloc(cfg,cfg->active,sizeof(*cfg->tracked),&status);
    if (status!=XR_XIR_OK) return status;
    for (uint32_t v=0;v<cfg->values;++v)
        if (cfg->slots[v]!=UINT32_MAX) cfg->tracked[cfg->slots[v]]=v;
    for (uint32_t i=0;i<cfg->head.instruction_count;++i) {
        status=local_error_call(cfg,&cfg->operations[i],&cfg->calls[i]);
        if (status!=XR_XIR_OK) { cfg->instruction=i;return local_error_failure(cfg,status); }
    }
    return XR_XIR_OK;
}
static uint64_t local_error_enum_atoms(const XrXirTypes *types,uint32_t first,LocalErrorAtom *output) {
    uint64_t atoms=0;
    for (uint32_t t=first;t<types->count;++t) {
        XrXirType type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t);
        if (!xr_xir_type_is_enum(types,type)) continue;
        uint32_t n=types->nodes[t].nominal.declaration;
        uint32_t count=types->nominals->declarations?types->nominals->declarations[n].variant_count:types->nominals->identities[n].variant_count;
        if (output) for (uint32_t v=0;v<count;++v) output[atoms+v]=(LocalErrorAtom){type,v};
        atoms+=count;
    }
    return atoms;
}
static XrXirStatus local_error_storage(LocalErrorCfg *cfg,LocalErrorAtoms *scratch) {
    const XrXirTypes *types=&cfg->terms.types,*base=cfg->input->types;
    /* EffectTerms starts with the module types and appends substituted nodes.
     * Its node array can move, so the shared prefix holds numeric IDs only. */
    uint64_t prefix=scratch->prepared?scratch->prefix_count:local_error_enum_atoms(base,0,NULL);
    uint64_t atoms=prefix+local_error_enum_atoms(types,base->count,NULL);
    uint32_t parameters=cfg->input->generics?cfg->input->generics[cfg->function].parameter_count:0;
    if (atoms+parameters>UINT32_MAX-1u) return XR_XIR_OVERFLOW;
    cfg->atom_count=(uint32_t)atoms+parameters;cfg->words=(uint32_t)((atoms+parameters+64)/64);
    if (cfg->atom_count>scratch->capacity) {
        uint64_t bytes=(uint64_t)cfg->atom_count*sizeof(*scratch->items);
        if (bytes>SIZE_MAX) return XR_XIR_OVERFLOW;
        void *items=scratch->items;
        XrCompileResourceStatus grown=xr_compile_resources_resize(cfg->memory->resources,&items,(size_t)bytes);
        if (grown!=XR_COMPILE_RESOURCE_OK) return xir_compile_resource_status(grown);
        scratch->items=items;scratch->capacity=cfg->atom_count;
    }
    if (!scratch->prepared) {
        if (prefix) local_error_enum_atoms(base,0,scratch->items);
        scratch->prefix_count=(uint32_t)prefix;scratch->prepared=true;
    }
    if (atoms>prefix) local_error_enum_atoms(types,base->count,scratch->items+scratch->prefix_count);
    for (uint32_t p=0;p<parameters;++p)
        scratch->items[atoms+p]=(LocalErrorAtom){(XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+p),UINT32_MAX};
    cfg->atoms=scratch->items;
    XrXirStatus status=XR_XIR_OK;
    if ((uint64_t)cfg->active*cfg->words>SIZE_MAX/sizeof(uint64_t)) return XR_XIR_OVERFLOW;
    cfg->stride=(size_t)cfg->active*cfg->words;
    if (cfg->stride && cfg->head.block_count>SIZE_MAX/cfg->stride) return XR_XIR_OVERFLOW;
    cfg->states=local_error_alloc(cfg,(uint64_t)cfg->head.block_count*cfg->stride,sizeof(uint64_t),&status);
    cfg->row=local_error_alloc(cfg,cfg->stride,sizeof(uint64_t),&status);
    cfg->edge=local_error_alloc(cfg,cfg->stride,sizeof(uint64_t),&status);
    cfg->snapshot=local_error_alloc(cfg,cfg->stride,sizeof(uint64_t),&status);
    cfg->temporary=local_error_alloc(cfg,(uint64_t)cfg->words*2,sizeof(uint64_t),&status);
    cfg->queue=local_error_alloc(cfg,cfg->head.block_count,sizeof(uint32_t),&status);
    cfg->reachable=local_error_alloc(cfg,cfg->head.block_count,1,&status);
    cfg->queued=local_error_alloc(cfg,cfg->head.block_count,1,&status);
    return status;
}

#include "xxir_local_errors_transfer.inc.c"
#include "xxir_local_errors_cfg.inc.c"

static XrXirStatus local_errors_request(const XrXirCompileContext *memory,
    const XrXirModule *input,XrXirDiagnostic *diagnostic) {
    LocalErrorAtoms scratch={0};XrXirStatus status=XR_XIR_OK;
    for (uint32_t f=0;status==XR_XIR_OK && f<input->function_count;++f) {
        LocalErrorCfg cfg={.memory=memory,.input=input,.function=f,.block=UINT32_MAX,
            .instruction=UINT32_MAX,.diagnostic=diagnostic};
        status=local_error_prepare(&cfg);
        if (status==XR_XIR_OK && cfg.head.block_count) status=local_error_storage(&cfg,&scratch);
        if (status==XR_XIR_OK && cfg.head.block_count) status=local_error_solve(&cfg);
        local_error_free(&cfg);
    }
    xr_compile_resources_free(scratch.items);
    return status;
}
XR_FUNC XrXirStatus xir_compile_local_errors_verify(const XrXirCompileContext *memory,
    const XrXirModule *module,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(memory) || !module) return XR_XIR_BAD_STRUCTURE;
    XrXirModule input=*module;XrXirTypes empty={0};
    if (!input.types) input.types=&empty;
    return local_errors_request(memory,&input,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_local_error_reachability(const XrXirCompileContext *memory,
    const XrXirModule *input,uint32_t function,uint8_t *reachable,uint32_t count) {
    if (!xir_compile_context_valid(memory) || !input || !input->types || !input->functions ||
        function>=input->function_count || !reachable || !count || count!=input->functions[function].block_count)
        return XR_XIR_BAD_STRUCTURE;
    LocalErrorCfg cfg={.memory=memory,.input=input,.function=function,.block=UINT32_MAX,
        .instruction=UINT32_MAX};
    LocalErrorAtoms scratch={0};
    XrXirStatus status=local_error_prepare(&cfg);
    if (status==XR_XIR_OK) status=local_error_storage(&cfg,&scratch);
    if (status==XR_XIR_OK) status=local_error_solve(&cfg);
    if (status==XR_XIR_OK) memcpy(reachable,cfg.reachable,count);
    local_error_free(&cfg);
    xr_compile_resources_free(scratch.items);
    return status;
}
XR_FUNC XrXirStatus xir_compile_worker_error_verify(const XrXirCompileContext *context,
    const XrXirModule *module,uint32_t function) {
    if (!xir_compile_context_valid(context) || !module || function>=module->function_count) return XR_XIR_BAD_STRUCTURE;
    XrXirType error=module->functions[function].error_type;
    if (error==XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
    if (error==XR_XIR_NEVER) return XR_XIR_OK;
    XrXirProofContext proof={module,{XR_XIR_CONTEXT_FUNCTION,function,0}};
    return xr_xir_compile_type_markers_prove(context,&proof,error,XR_XIR_CONSTRAINT_ERROR|XR_XIR_CONSTRAINT_SENDABLE);
}
