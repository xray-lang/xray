/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_sleep_lower.inc.c - Preserve scalar wrapper control flow around a guarded wait
 */
static bool lower_lexical_defer_frontier(const XrXirFunction *fn,uint32_t frontier) {
    return frontier && fn->instructions[frontier-1].op==XR_XIR_CLEANUP_REGISTER &&
        (frontier==fn->instruction_count || fn->instructions[frontier].op!=XR_XIR_SCOPE_BEGIN);
}
static bool lower_sleep_compare(XrXirOp op) {
    return op==XR_XIR_EQ_INT || op==XR_XIR_NE_INT || op==XR_XIR_LT_INT || op==XR_XIR_LE_INT ||
        op==XR_XIR_GT_INT || op==XR_XIR_GE_INT;
}

/* A small, forward-only wrapper passes only scalars to its terminal waits.
 * Copy its actual comparisons and incoming phi edges so early returns, bounds
 * and user-defined wrappers keep their ordinary behavior under cleanup. */
XR_FUNC const XrXirFunction *xr_lir_checked_sleep_wrapper(const XrXirModule *m, const XrXirInstruction *call) {
    if (call->op!=XR_XIR_CALL || call->immediate<0 || (uint64_t)call->immediate>=m->function_count ||
        call->args[1]!=1 || call->type!=XR_XIR_UNIT) return NULL;
    const XrXirFunction *fn=&m->functions[call->immediate];
    if (fn->parameter_count!=1 || fn->parameters[0]!=XR_XIR_I64 || fn->result!=XR_XIR_UNIT ||
        !lower_empty_error(fn->error_type) || !fn->block_count || fn->block_count>32 || fn->instruction_count>96) return NULL;
    bool wait=false;
    for (uint32_t b=0;b<fn->block_count;++b) {
        const XrXirBlock block=fn->blocks[b];
        if (block.frontier) return NULL;
        for (uint32_t n=0;n<block.count;++n) {
            const XrXirInstruction *op=&fn->instructions[block.first+n];
            if ((op->op==XR_XIR_CONST_INT && op->type==XR_XIR_I64) || lower_sleep_compare(op->op) || op->op==XR_XIR_RETURN) continue;
            if (op->op==XR_XIR_PHI && !n && b && op->type==XR_XIR_I64) continue;
            if ((op->op==XR_XIR_BRANCH || op->op==XR_XIR_JUMP) && op->targets[0]>b &&
                (op->op==XR_XIR_JUMP || op->targets[1]>b)) continue;
            if (op->op==XR_XIR_TIMER_AFTER_MS && n+2==block.count && fn->instructions[block.first+n+1].op==XR_XIR_RETURN) {
                wait=true;
                continue;
            }
            return NULL;
        }
    }
    return wait ? fn : NULL;
}

static bool lower_guarded_sleep_wait(LowerFunction *f, uint32_t b, XrLirValue ms, bool checkpoint,
    XrLirSource source, bool forward) {
    LowerGuardOwners owners = lower_class_cleanup_owners(f, b);
    XrLirInstruction probe={.op=XR_LIR_SLEEP_GUARD,.type=XR_LIR_I1,
        .operands=ms.id ? &ms : NULL,.operand_count=ms.id != 0,.bits=checkpoint,.source=source};
    bool ok=lower_guard_owners(f,f->blocks[b],&owners) && lower_guard_split(f,b,&probe,XR_LIR_SLEEP_RAISE,&owners,forward);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return ok;
}

typedef struct LowerSleepRegion {
    const XrXirFunction *callee;
    XrLirBlock blocks[33];
    XrLirValue values[97];
    LowerGuardOwners owners;
    XrLirType *types;
    XrLirValue *arguments;
} LowerSleepRegion;

static bool lower_sleep_phi(const LowerSleepRegion *region,uint32_t block) {
    return block<region->callee->block_count &&
        region->callee->instructions[region->callee->blocks[block].first].op==XR_XIR_PHI;
}

static bool lower_sleep_edge(LowerFunction *f,LowerSleepRegion *region,uint32_t from,uint32_t to,
    XrLirValue *args,XrLirEdge *edge) {
    uint32_t first=lower_sleep_phi(region,to);
    if (first) {
        const XrXirInstruction *phi=&region->callee->instructions[region->callee->blocks[to].first];
        const uint32_t *incoming=region->callee->operands+phi->args[0];
        uint32_t p=0;
        while (p<phi->args[1] && incoming[p]!=from) p+=2;
        if (p==phi->args[1]) return lower_unsupported(f->owner,"missing scalar wait predecessor");
        args[0]=region->values[incoming[p+1]];
    }
    for (uint32_t n=0;n<region->owners.count;++n) {
        if (!from) args[first+n]=region->owners.values[n];
        else if (!lower_build(f->owner,xr_lir_block_parameter(f->owner->module,region->blocks[from],
            lower_sleep_phi(region,from)+n,&args[first+n]))) return false;
    }
    *edge=(XrLirEdge){.target=region->blocks[to],.arguments=args,.argument_count=first+region->owners.count};
    return true;
}

static bool lower_sleep_blocks(LowerFunction *f,uint32_t b,LowerSleepRegion *r,XrLirSource source) {
    Lower *c=f->owner;
    const XrXirFunction *fn=r->callee;
    uint32_t role=lower_cleanup_role(f,f->source->blocks[b].frontier);
    for (uint32_t i=1;i<=fn->block_count;++i) {
        bool phi=lower_sleep_phi(r,i);
        if (!lower_build(c,xr_lir_add_block(c->module,f->function,r->types+!phi,r->owners.count+phi,&r->blocks[i]))) return false;
        if (phi && !lower_build(c,xr_lir_block_parameter(c->module,r->blocks[i],0,&r->values[1+fn->blocks[i].first]))) return false;
    }
    for (uint32_t i=0;i<fn->block_count;++i) {
        XrLirBlock block=r->blocks[i];
        const XrXirBlock *body=&fn->blocks[i];
        for (uint32_t n=0;n<body->count;++n) {
            uint32_t position=body->first+n;
            const XrXirInstruction *op=&fn->instructions[position];
            if (op->op==XR_XIR_PHI) continue;
            XrLirInstruction physical={.type=XR_LIR_UNIT,.source=source};
            XrLirValue inputs[2]={0};
            if (op->op==XR_XIR_CONST_INT || lower_sleep_compare(op->op)) {
                if (op->op==XR_XIR_CONST_INT) {
                    physical.op=XR_LIR_CONST; physical.type=XR_LIR_I64; physical.bits=(uint64_t)op->immediate;
                } else {
                    inputs[0]=r->values[op->args[0]]; inputs[1]=r->values[op->args[1]];
                    physical.op=XR_LIR_ICMP; physical.type=XR_LIR_I1; physical.predicate=lower_predicate(op);
                    physical.operands=inputs; physical.operand_count=2;
                }
                if (!lower_build(c,xr_lir_emit_value(c->module,block,&physical,&r->values[position+1]))) return false;
                continue;
            }
            if (op->op==XR_XIR_TIMER_AFTER_MS) {
                f->blocks[b]=block;
                uint32_t function=c->function,instruction=c->instruction;
                c->function=(uint32_t)(fn-c->source->functions);
                c->instruction=position;
                XrLirSource leaf=lower_source(c);
                c->function=function;
                c->instruction=instruction;
                if (!lower_guarded_sleep_wait(f, b, r->values[op->args[0]], false, leaf, false)) return false;
                block=f->blocks[b];
                continue;
            }
            uint32_t to=op->op==XR_XIR_RETURN ? fn->block_count : op->targets[0];
            physical.op=op->op==XR_XIR_BRANCH ? XR_LIR_CONDBR : XR_LIR_BR;
            physical.edge_count=physical.op==XR_LIR_CONDBR ? 2 : 1;
            if (!lower_sleep_edge(f,r,i,to,r->arguments,&physical.edges[0])) return false;
            /* A successful wait forwarded the block's affine owners. */
            if (block.id!=r->blocks[i].id)
                for (uint32_t k=0;k<r->owners.count;++k)
                    if (!lower_build(c,xr_lir_block_parameter(c->module,block,k,&r->arguments[k]))) return false;
            if (physical.edge_count==2) {
                inputs[0]=r->values[op->args[0]];
                physical.operands=inputs; physical.operand_count=1;
                if (!lower_sleep_edge(f,r,i,op->targets[1],r->arguments+r->owners.count+1,&physical.edges[1])) return false;
            }
            if (!lower_build(c,xr_lir_internal_cleanup_block(c->module,block,role,0,NULL,0)) ||
                !lower_build(c,xr_lir_set_terminator(c->module,block,&physical))) return false;
        }
    }
    f->blocks[b]=r->blocks[fn->block_count];
    for (uint32_t n=0;n<r->owners.count;++n) {
        XrLirValue value={0};
        if (!lower_build(c,xr_lir_block_parameter(c->module,f->blocks[b],n,&value))) return false;
        r->owners.forward[r->owners.values[n].id-1]=value.id;
    }
    lower_guard_forward(&r->owners,f->values,f->source->parameter_count+f->source->instruction_count);
    lower_guard_forward(&r->owners,f->current,f->cell_count);
    return true;
}

static bool lower_guarded_sleep_call(LowerFunction *f,uint32_t b,const XrXirInstruction *call,const XrXirFunction *fn) {
    Lower *c=f->owner;
    LowerSleepRegion r={.callee=fn, .owners=lower_class_cleanup_owners(f, b)};
    r.blocks[0]=f->blocks[b];
    bool ok=lower_value(f,f->source->operands[call->args[0]],&r.values[0]) && lower_guard_owners(f,r.blocks[0],&r.owners);
    if (ok) {
        r.types=lower_alloc(c,1u+r.owners.count,sizeof(*r.types));
        r.arguments=lower_alloc(c,(size_t)(1u+r.owners.count)*2,sizeof(*r.arguments));
        ok=r.types && r.arguments;
    }
    if (ok) {
        r.types[0]=XR_LIR_I64;
        if (r.owners.count) memcpy(r.types+1,r.owners.types,r.owners.count*sizeof(*r.types));
        ok=lower_sleep_blocks(f,b,&r,lower_source(c));
    }
    xr_free(r.types); xr_free(r.arguments);
    xr_free(r.owners.types); xr_free(r.owners.values); xr_free(r.owners.forward);
    return ok;
}
