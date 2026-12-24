/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_cell_proof_body_read.inc.c - One admitted body request for Cell proofs
 *
 * Raw and owned adapters feed the same finite provider. A callback failure
 * retains the first status and cannot publish an output or partial proof.
 */
static XrXirStatus cell_proof_raw_head(const XrXirCompileContext *context,const void *owner,
    uint32_t f,XrXirCellProofBodyHead *output) {
    const XrXirModule *module=owner;
    if (!xir_compile_context_valid(context) || !module || !output || f>=module->function_count || !module->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[f];

    *output=(XrXirCellProofBodyHead){function->parameters,function->parameter_count,function->result,
        function->instruction_count,function->operands,function->operand_count};return XR_XIR_OK;
}
static XrXirStatus cell_proof_raw_instruction(const XrXirCompileContext *context,const void *owner,
    uint32_t f,uint32_t i,XrXirInstruction *storage,const XrXirInstruction **output) {
    const XrXirModule *module=owner;
    if (!xir_compile_context_valid(context) || !module || !storage || !output || f>=module->function_count || !module->functions ||
        i>=module->functions[f].instruction_count || !module->functions[f].instructions) return XR_XIR_BAD_STRUCTURE;

    *output=&module->functions[f].instructions[i];return XR_XIR_OK;
}
static XrXirStatus cell_proof_raw_type(const XrXirCompileContext *context,const void *owner,
    uint32_t f,uint32_t value,XrXirType *output) {
    const XrXirModule *module=owner;
    if (!xir_compile_context_valid(context) || !module || !output || f>=module->function_count || !module->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[f];
    if (value>=(uint64_t)function->parameter_count+function->instruction_count ||
        (value<function->parameter_count ? !function->parameters : !function->instructions)) return XR_XIR_BAD_STRUCTURE;

    *output=xr_xir_operand_type(function,value);return XR_XIR_OK;
}
static XrXirStatus cell_proof_raw_shape(const XrXirCompileContext *context,const void *owner,
    uint32_t f,uint32_t i,XrXirCellProofInstructionShape *output) {
    const XrXirModule *module=owner;
    if (!xir_compile_context_valid(context) || !module || !output || f>=module->function_count || !module->functions ||
        i>=module->functions[f].instruction_count || !module->functions[f].instructions)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *operation=&module->functions[f].instructions[i];

    *output=(XrXirCellProofInstructionShape){operation->op,operation->type};return XR_XIR_OK;
}
static XrXirStatus cell_proof_raw_methods(const XrXirCompileContext *context,const void *owner,
    XirClassMethodIndex *index,uint32_t f,uint32_t i,XirClassMethodVisitor visit,void *data) {
    const XrXirModule *module=owner;
    if(!xir_compile_context_valid(context) || !module || !module->functions ||
        f>=module->function_count || i>=module->functions[f].instruction_count ||
        !module->functions[f].instructions)return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=xir_compile_class_method_index_prepare(context,module,index,NULL);
    return status==XR_XIR_OK?xir_compile_class_method_site_candidates(module,index,f,i,visit,data,NULL):status;
}
static XrXirCellProofBodyRead cell_proof_raw_body(const XrXirCompileContext *context,const XrXirModule *module) {
    return (XrXirCellProofBodyRead){xir_metadata_domain_from_module(module),context->resources,module,
        cell_proof_raw_head,cell_proof_raw_instruction,cell_proof_raw_type,cell_proof_raw_shape,NULL,NULL,NULL,NULL,
        cell_proof_raw_methods};
}
static bool cell_proof_body_valid(const XrXirCompileContext *context,const XrXirCellProofBodyRead *body) {
    return xir_compile_context_valid(context) && body && body->resources==context->resources && body->owner &&
        body->head && body->instruction && body->type && body->shape &&
        (!!body->range==!!body->range_row) && (!!body->range==!!body->range_shape) &&
        (!body->domain.types || !body->domain.types->count || body->domain.types->nodes);
}
/* Canonical callbacks identify storage only. Complete current metadata still
 * matches the raw owner before this one physical inventory is consumed. */
static bool cell_proof_raw_callbacks(const XrXirCellProofBodyRead *body) {
    return body->head==cell_proof_raw_head && body->instruction==cell_proof_raw_instruction &&
        body->type==cell_proof_raw_type && body->shape==cell_proof_raw_shape &&
        !body->span && !body->range && !body->range_row && !body->range_shape &&
        body->method_candidates==cell_proof_raw_methods;
}
static bool cell_proof_raw_current(CellProofBuild *build) {
    const XrXirCellProofBodyRead *body=build->body;const XrXirModule *module=body->owner;
    if (!cell_proof_body_valid(build->context,body) || !module ||
        (module->function_count && !module->functions))
        return cell_proof_error(build,UINT32_MAX,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    if (!((build)->status == XR_XIR_OK)) return false;
    if (body->domain.types!=module->types || body->domain.declarations!=module->declarations ||
        body->domain.generics!=module->generics || body->domain.defaults!=module->defaults ||
        body->domain.function_count!=module->function_count)
        return cell_proof_error(build,UINT32_MAX,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    return true;
}
static bool cell_proof_head(CellProofBuild *build,uint32_t f,XrXirCellProofBodyHead *output) {
    if (build->status!=XR_XIR_OK) return false;
    if (f>=build->body->domain.function_count) return cell_proof_error(build,f,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    XrXirCellProofBodyHead head={0};
    XrXirStatus status=build->body->head(build->context,build->body->owner,f,&head);
    if (status!=XR_XIR_OK) return cell_proof_error(build,f,UINT32_MAX,status);
    if (!((build)->status == XR_XIR_OK)) return false;
    if ((head.parameter_count && !head.parameters) || (head.operand_count && !head.operands) ||
        (uint64_t)head.parameter_count+head.instruction_count>UINT32_MAX)
        return cell_proof_error(build,f,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    *output=head;return true;
}
static const XrXirInstruction *cell_proof_instruction(CellProofBuild *build,uint32_t f,uint32_t i,
    XrXirInstruction *storage) {
    if (build->status!=XR_XIR_OK) return NULL;
    if (!((build)->status == XR_XIR_OK)) return NULL;
    const XrXirInstruction *operation=NULL;
    XrXirStatus status=build->body->instruction(build->context,build->body->owner,f,i,storage,&operation);
    if (status!=XR_XIR_OK) {cell_proof_error(build,f,i,status);return NULL;}
    if (!operation || operation->op<=XR_XIR_INVALID || operation->op>=XR_XIR_OP_COUNT) {
        cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);return NULL;
    }
    return operation;
}

/* One owned walker receives one canonical run at a time. Raw and custom
 * callbacks retain scalar requests to the same semantic row receivers. */
static bool cell_proof_run(CellProofBuild *build,const XrXirCellProofBodyHead *head,
    XrXirCellProofRunCursor *cursor,XrXirCellProofRun *output) {
    if (build->status!=XR_XIR_OK) return false;
    if (!head || !cursor || !output || !build->body->range)
        return cell_proof_error(build,UINT32_MAX,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    uint32_t first=cursor->next,f=cursor->function;
    if (first>=head->instruction_count)
        return cell_proof_error(build,f,first,XR_XIR_BAD_STRUCTURE);
    XrXirStatus status=build->body->range(build->context,build->body,cursor,output);
    if (status!=XR_XIR_OK) return cell_proof_error(build,f,first,status);
    if (!((build)->status == XR_XIR_OK)) return false;
    if (output->first!=first || !output->count || output->count>head->instruction_count-first ||
        cursor->function!=f || cursor->next!=first+output->count || output->varying&~UINT32_C(1023) ||
        output->operation.op<=XR_XIR_INVALID || output->operation.op>=XR_XIR_OP_COUNT)
        return cell_proof_error(build,f,first,XR_XIR_BAD_STRUCTURE);
    return true;
}
/* The actual first row is already owned by this local request. Later rows
 * decode all physical words from the same checked numeric range position. */
static const XrXirInstruction *cell_proof_run_operation(CellProofBuild *build,const XrXirCellProofRunCursor *cursor,
    const XrXirCellProofRun *run,uint32_t i,XrXirInstruction *storage) {
    uint32_t f=cursor?cursor->function:UINT32_MAX;
    if (build->status!=XR_XIR_OK) return NULL;
    if (!cursor || !run || !storage || i<run->first || i-run->first>=run->count ||
        cursor->next!=run->first+run->count || !build->body->range_row) {
        cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);return NULL;
    }
    if (i==run->first) return &run->operation;
    XrXirStatus status=build->body->range_row(build->context,build->body,cursor,run->first,i,storage);
    if (status!=XR_XIR_OK) {cell_proof_error(build,f,i,status);return NULL;}
    if (storage->op<=XR_XIR_INVALID || storage->op>=XR_XIR_OP_COUNT) {
        cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);return NULL;
    }
    return storage;
}

/* A shape contains only actual fields read from this complete owned run. */
static bool cell_proof_run_shape(CellProofBuild *build,const XrXirCellProofRunCursor *cursor,
    const XrXirCellProofRun *run,uint32_t i,XrXirCellProofInstructionShape *output) {
    uint32_t f=cursor?cursor->function:UINT32_MAX;
    if (build->status!=XR_XIR_OK) return false;
    if (!cursor || !run || !output || i<run->first || i-run->first>=run->count ||
        cursor->next!=run->first+run->count || !build->body->range_shape)
        return cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);
    if (!((build)->status == XR_XIR_OK)) return false;
    if (i==run->first) {
        *output=(XrXirCellProofInstructionShape){run->operation.op,run->operation.type};return true;
    }
    XrXirCellProofInstructionShape shape;
    XrXirStatus status=build->body->range_shape(build->context,build->body,cursor,run->first,i,&shape);
    if (status!=XR_XIR_OK) return cell_proof_error(build,f,i,status);
    if (shape.op<=XR_XIR_INVALID || shape.op>=XR_XIR_OP_COUNT)
        return cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);
    *output=shape;return true;
}

static bool cell_proof_shape(CellProofBuild *build,uint32_t f,uint32_t i,
    XrXirCellProofInstructionShape *output) {
    if (build->status!=XR_XIR_OK || !output) return false;
    XrXirCellProofInstructionShape shape={0};
    if (!((build)->status == XR_XIR_OK)) return false;
    XrXirStatus status=build->body->shape(build->context,build->body->owner,f,i,&shape);
    if (status!=XR_XIR_OK) return cell_proof_error(build,f,i,status);
    if (shape.op<=XR_XIR_INVALID || shape.op>=XR_XIR_OP_COUNT)
        return cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);
    if (!((build)->status == XR_XIR_OK)) return false;
    *output=shape;return true;
}
static XrXirType cell_proof_type(CellProofBuild *build,uint32_t f,uint32_t value) {
    XrXirType type=XR_XIR_UNIT;
    if (build->status!=XR_XIR_OK) return type;
    XrXirStatus status=build->body->type(build->context,build->body->owner,f,value,&type);
    if (status!=XR_XIR_OK) {cell_proof_error(build,f,UINT32_MAX,status);return XR_XIR_UNIT;}
    return type;
}
static uint32_t cell_proof_operand_count(CellProofBuild *build,uint32_t f,
    const XrXirCellProofBodyHead *head,const XrXirInstruction *op) {
    XrXirType written=XR_XIR_NEVER;
    if (op->op==XR_XIR_PLACE_WRITE || op->op==XR_XIR_PLACE_INIT) {
        XrXirCellProofInstructionShape place={XR_XIR_INVALID,XR_XIR_UNIT};
        if (op->args[0]<head->parameter_count) place.type=cell_proof_type(build,f,op->args[0]);
        else if (!cell_proof_shape(build,f,op->args[0]-head->parameter_count,&place)) return 0;
        XrXirPlaceKind kind=xr_xir_place_op_kind(place.op);
        if (kind==XR_XIR_PLACE_NONE || xr_xir_place_is_binding(kind))
            written=xr_xir_contents(build->body->domain.types,place.type);
    }
    return operand_count_metadata(build->body->domain.types,head->result,written,
        build->body->domain.declarations &&
        (build->body->domain.declarations->functions[f].promises & XR_XIR_FUNCTION_GENERATOR)!=0,op);
}
static bool cell_proof_compare_bytes(const void *a,const void *b,
    size_t count,size_t stride,XrXirStatus *status) {
    if (!!a!=!!count || !!b!=!!count || (stride && count>SIZE_MAX/stride)) {*status=XR_XIR_BAD_STRUCTURE;return false;}
    size_t bytes=count*stride;

    if (bytes && memcmp(a,b,bytes)) {*status=XR_XIR_BAD_STRUCTURE;return false;}
    return true;
}
/* Counts are matched before any borrowed owned-array slice is read. Every
 * function record is compared by its real fields, never by C padding bytes. */
static XrXirStatus cell_proof_matches(
    const XrXirCellProvenance *stored,const XrXirCellProvenance *fresh) {

    if (stored->function_count!=fresh->function_count || stored->value_count!=fresh->value_count ||
        stored->scope_count!=fresh->scope_count || stored->class_count!=fresh->class_count ||
        stored->project_count!=fresh->project_count || stored->class_dependency_count!=fresh->class_dependency_count ||
        (!!stored->functions!=!!fresh->function_count)) return XR_XIR_BAD_STRUCTURE;
    size_t words=0;
    for (uint32_t f=0;f<fresh->function_count;++f) {

        const CellProofFunction *a=&stored->functions[f],*b=&fresh->functions[f];
        if (a->begin!=b->begin || a->count!=b->count || a->parameters!=b->parameters ||
            a->scope_begin!=b->scope_begin || a->scopes!=b->scopes || a->words!=b->words ||
            a->stored!=b->stored || a->role_calls!=b->role_calls ||
            a->dependency_begin!=b->dependency_begin || a->class_begin!=b->class_begin ||
            a->class_count!=b->class_count || a->class_words!=b->class_words ||
            a->class_dependency_begin!=b->class_dependency_begin) return XR_XIR_BAD_STRUCTURE;
        if (b->words && b->stored>(SIZE_MAX-words)/b->words) return XR_XIR_BAD_STRUCTURE;
        words+=(size_t)b->stored*b->words;
    }
    XrXirStatus status=XR_XIR_OK;
    if (!cell_proof_compare_bytes(stored->origins,fresh->origins,fresh->value_count,1,&status) ||
        !cell_proof_compare_bytes(stored->roles,fresh->roles,fresh->value_count,1,&status) ||
        !cell_proof_compare_bytes(stored->tracked,fresh->tracked,fresh->value_count,1,&status) ||
        !cell_proof_compare_bytes(stored->value_functions,fresh->value_functions,fresh->value_count,sizeof(uint32_t),&status) ||
        !cell_proof_compare_bytes(stored->scope_parameters,fresh->scope_parameters,fresh->scope_count,sizeof(uint32_t),&status) ||
        !cell_proof_compare_bytes(stored->dependencies,fresh->dependencies,words,sizeof(uint64_t),&status) ||
        !cell_proof_compare_bytes(stored->class_dependencies,fresh->class_dependencies,fresh->class_dependency_count,sizeof(uint64_t),&status))
        return status;
    if (!!stored->class_roots!=!!fresh->class_count) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t r=0;r<fresh->class_count;++r) {

        if (stored->class_roots[r].place!=fresh->class_roots[r].place ||
            stored->class_roots[r].value!=fresh->class_roots[r].value) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}

/* The physical borrow ends with this function walk. Only the exact raw
 * adapter family can select it; custom callbacks retain every original read.
 * Each walk binds the current head anew and retains no decoded fact. */
static bool cell_proof_raw_pass(CellProofBuild *build,uint32_t f,
    const XrXirCellProofBodyHead *head,const XrXirInstruction **output) {
    *output=NULL;
    if (!((build)->status == XR_XIR_OK)) return false;
    const XrXirCellProofBodyRead *read=build->body;
    if (read->head!=cell_proof_raw_head || read->instruction!=cell_proof_raw_instruction ||
        read->type!=cell_proof_raw_type || read->shape!=cell_proof_raw_shape || read->span || read->range)
        return true;
    const XrXirModule *module=read->owner;
    if (!module || !head || f>=module->function_count || !module->functions)
        return cell_proof_error(build,f,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    XirMetadataDomain actual=xir_metadata_domain_from_module(module);
    if (!((build)->status == XR_XIR_OK)) return false;
    if (actual.types!=read->domain.types || actual.declarations!=read->domain.declarations ||
        actual.generics!=read->domain.generics || actual.defaults!=read->domain.defaults ||
        actual.function_count!=read->domain.function_count ||
        actual.signature_owner!=read->domain.signature_owner || actual.signature!=read->domain.signature ||
        read->resources!=build->context->resources)
        return cell_proof_error(build,f,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    const XrXirFunction *body=&module->functions[f];
    if (body->parameters!=head->parameters || body->parameter_count!=head->parameter_count ||
        body->result!=head->result || body->instruction_count!=head->instruction_count ||
        body->operands!=head->operands || body->operand_count!=head->operand_count ||
        (body->instruction_count && !body->instructions))
        return cell_proof_error(build,f,UINT32_MAX,XR_XIR_BAD_STRUCTURE);
    *output=body->instructions;return true;
}
/* Callers use only the current head's ascending bounded loop. No allocation
 * or source mutation can grow its physical instruction array in that walk. */
static const XrXirInstruction *cell_proof_pass_instruction(CellProofBuild *build,
    uint32_t f,uint32_t i,const XrXirInstruction *raw,XrXirInstruction *storage) {
    if (!((build)->status == XR_XIR_OK)) return NULL;
    if (!raw) return cell_proof_instruction(build,f,i,storage);
    if (!((build)->status == XR_XIR_OK)) return NULL;
    const XrXirInstruction *op=&raw[i];
    if (op->op<=XR_XIR_INVALID || op->op>=XR_XIR_OP_COUNT) {
        cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);return NULL;
    }
    return op;
}
static bool cell_proof_pass_shape(CellProofBuild *build,uint32_t f,uint32_t i,
    const XrXirInstruction *raw,XrXirCellProofInstructionShape *output) {
    if (!((build)->status == XR_XIR_OK)) return false;
    if (!raw) return cell_proof_shape(build,f,i,output);
    if (!((build)->status == XR_XIR_OK)) return false;
    XrXirOp opcode=raw[i].op;
    if (opcode<=XR_XIR_INVALID || opcode>=XR_XIR_OP_COUNT)
        return cell_proof_error(build,f,i,XR_XIR_BAD_STRUCTURE);
    *output=(XrXirCellProofInstructionShape){opcode,raw[i].type};return true;
}
