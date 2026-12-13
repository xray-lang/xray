/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_catch.inc.c - Carry exact business errors through ordinary catch
 */

static bool lower_is_plain_error_enum(const Lower *, XrXirType);
static bool lower_is_reportable_error_enum(const Lower *, XrXirType);
static bool lower_is_scalar_error_enum(const Lower *, XrXirType);

/* An admitted error union's member keeps its canonical ordinal as its
 * variant, so a clause's tag test and binding name it directly. */
static bool lower_error_union_member(const Lower *c,XrXirType type,XrXirType member,uint32_t *variant) {
    const XrXirTypeNode *node=lower_catch_node(c,type);
    uint32_t index=(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!node || node->kind!=XR_XIR_TYPE_UNION) return false;
    if (!lower_extra_catch_union(c, type) && (!c->error_types || index >= c->source->types->count ||
        c->error_types[index] != LOWER_ERROR_UNION)) return false;
    for (uint32_t p=0;p<node->parameter_count;++p)
        if (node->parameters[p].type==member) { *variant=p; return true; }
    return false;
}
static bool lower_is_error_union(const Lower *c,XrXirType type) {
    const XrXirTypeNode *node=lower_catch_node(c,type);
    uint32_t variant=0;
    return node && node->kind==XR_XIR_TYPE_UNION && node->parameter_count &&
        lower_error_union_member(c,type,node->parameters[0].type,&variant);
}

/* A function a panic handler can be active in lands each failure point on
 * its own, so a catch inside a try body is an ordinary join. */
static bool lower_catch_recovered(const Lower *c, const XrXirFunction *f) {
    return lower_source_recovered(c, (uint32_t)(f - c->source->functions));
}

static XrXirType lower_catch_type(const Lower *c, const XrXirFunction *f, uint32_t value) {
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    if (!plan || value < f->parameter_count || value - f->parameter_count >= f->instruction_count)
        return XR_XIR_UNIT;
    return plan->types[value - f->parameter_count];
}

static XrXirType lower_error_operand(const Lower *c, const XrXirFunction *f, uint32_t value) {
    XrXirType type = xr_xir_operand_type(f, value);
    if (type != XR_XIR_ERROR) return type;
    XrXirType caught = lower_catch_type(c, f, value);
    return caught ? caught : type;
}

static XrXirType lower_catch_remainder(const Lower *c,const XrXirFunction *f,uint32_t block,uint32_t value) {
    const LowerCatchPlan *plan=lower_catch_plan(c,f);
    if (!plan || !plan->remainders || !plan->remainders[block] ||
        lower_error_reaches(c,lower_error_operand(c,f,value),c->function)) return XR_XIR_UNIT;
    return plan->remainders[block];
}

static uint32_t lower_invoke_failure_predecessor(const Lower *c, const XrXirFunction *f, uint32_t block) {
    uint32_t optional = lower_optional_error_predecessor(c, block);
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    return optional || !plan ? optional : plan->predecessors[block];
}

/* A scalar error stays in its tagged value when erased for a catch. Its
 * construction and transfer have no guest panic edge. Integer output uses a
 * stack buffer and reports host I/O failure separately. A live cleanup can
 * still transfer control and must keep its landing. */
static bool lower_unreachable_panic_handler(const Lower *c, const XrXirFunction *f, const XrXirBlock *block) {
    if (block->frontier) return false;
    for (uint32_t n = 0; n < block->count; ++n) {
        const XrXirInstruction *op = &f->instructions[block->first + n];
        switch (op->op) {
        case XR_XIR_CONST_INT: case XR_XIR_CONST_BOOL:
        case XR_XIR_JUMP: case XR_XIR_BRANCH:
            break;
        case XR_XIR_ENUM_NEW:
            if (!lower_is_scalar_error_enum(c, op->type)) return false;
            break;
        case XR_XIR_ERROR_ERASE:
            if (!lower_is_scalar_error_enum(c, xr_xir_operand_type(f, op->args[0]))) return false;
            break;
        case XR_XIR_PRINT:
            if (op->args[1] != 1 || op->args[0] >= f->operand_count ||
                xr_xir_operand_type(f, f->operands[op->args[0]]) != XR_XIR_I64) return false;
            break;
        default: return false;
        }
    }
    return true;
}

static bool lower_catch_reachable(Lower *c,const XrXirFunction *f,uint8_t *active) {
    static const uint8_t edges[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) edges,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    uint32_t *queue=lower_alloc(c,f->block_count,sizeof(*queue));
    if (!queue) return false;
    active[0]=1;
    queue[0]=0;
    bool good=true;
    for (uint32_t read=0,write=1; good && read<write; ++read) {
        uint32_t block=queue[read],panic=f->blocks[block].panic;
        if (panic && lower_unreachable_panic_handler(c, f, &f->blocks[block])) panic=0;
        const XrXirInstruction *term=lower_term(c,f,block);
        if (!term) { good=false; break; }
        uint32_t ordinary=(term->op==XR_XIR_INVOKE || term->op==XR_XIR_TASK_AWAIT || term->op==XR_XIR_TASK_AWAIT_RESULT) ? lower_edge_count(c,f,term) : edges[term->op];
        for (uint32_t e=0; e<ordinary+(panic!=0); ++e) {
            uint32_t next=e<ordinary ? term->targets[e] : panic;
            if (!active[next]) {
                active[next]=1;
                queue[write++]=next;
            }
        }
    }
    xr_free(queue);
    return good;
}

static const XrXirInstruction *lower_catch_predecessor(const Lower *c, const XrXirFunction *f,
    uint32_t block,const uint32_t *input) {
    const XrXirBlock *pred=&f->blocks[input[0]];
    const XrXirInstruction *jump=&f->instructions[pred->first+pred->count-1];
    if (jump->targets[0]!=block || (pred->panic && !lower_unreachable_panic_handler(c, f, pred) &&
        !lower_catch_recovered(c, f))) return NULL;
    /* Leaving an active cleanup scope for the handler releases it first; a
     * handler in the same scope is reached by an ordinary jump. */
    XrXirOp exit = pred->frontier && pred->frontier!=f->blocks[block].frontier ? XR_XIR_CLEANUP_ERROR : XR_XIR_JUMP;
    return jump->op==exit ? jump : NULL;
}

static XrXirType lower_catch_local_throw(const XrXirFunction *f,const XrXirInstruction *exit,
    uint32_t value,const uint8_t *uses) {
    const XrXirInstruction *erase=lower_place_definition(f,value);
    if (exit->immediate || exit->args[0]!=value || !erase || erase->op!=XR_XIR_ERROR_ERASE ||
        erase+1!=exit || uses[erase-f->instructions]!=2) return XR_XIR_UNIT;
    const XrXirInstruction *error=lower_place_definition(f,erase->args[0]);
    if (!error || error->op!=XR_XIR_ENUM_NEW || error+1!=erase ||
        uses[error-f->instructions]!=1) return XR_XIR_UNIT;
    return error->type;
}

static XrXirType lower_catch_input(const Lower *c,const XrXirFunction *f,uint32_t block,
    const uint32_t *input,const uint8_t *uses) {
    const XrXirInstruction *jump=lower_catch_predecessor(c,f,block,input);
    if (!jump) return XR_XIR_UNIT;
    const XrXirInstruction *call=lower_forwarded_error_call(f,input[0],input[1],block,jump->op,
        lower_catch_recovered(c,f));
    if (call) {
        /* The terminator and handler PHI are the only uses of the released error edge. */
        if (jump->op==XR_XIR_CLEANUP_ERROR && uses[f->blocks[input[0]].first]!=2)
            return XR_XIR_UNIT;
        return lower_origin_error(c,f,call);
    }
    if (jump->op==XR_XIR_CLEANUP_ERROR)
        return lower_catch_local_throw(f,jump,input[1],uses);
    const XrXirInstruction *producer=lower_place_definition(f,input[1]);
    if (!producer || producer->type!=XR_XIR_ERROR) return XR_XIR_UNIT;
    uint32_t index=(uint32_t)(producer-f->instructions);
    if (producer->op==XR_XIR_ERROR_ERASE && producer+1==jump && uses[index]==1)
        return xr_xir_operand_type(f,producer->args[0]);
    if (producer->op == XR_XIR_NULLABLE_UNWRAP &&
        xr_xir_nullable_element(c->source->types, xr_xir_operand_type(f, producer->args[0])) == XR_XIR_ERROR)
        return XR_XIR_ERROR;
    if (producer->op==XR_XIR_PHI && index<f->blocks[block].first)
        return lower_catch_type(c,f,input[1]);
    /* A TaskResult.Error projection already recovers its declared fieldless E. */
    return lower_task_result_error(c,f,producer);
}

/* The physical union follows the same canonical ordering as a declared error
 * bound. The immutable Checked type table may have no row for this local join. */
static XrXirType lower_catch_union_type(Lower *c, const XrXirType *members, uint32_t count) {
    XrXirErrorUnion set = {0};
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirStatus status = xr_xir_compile_error_union(context, c->source->types, members, count, &set);
    if (status != XR_XIR_OK) {
        lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_VERIFY_ERROR,
            "cannot normalize the Checked catch error set");
        return XR_XIR_UNIT;
    }
    if (!set.count) return set.scalar;
    void *storage = NULL;
    if (xr_compile_resources_calloc(context->resources, set.count, sizeof(XrLirType), &storage) != XR_COMPILE_RESOURCE_OK) {
        xr_compile_resources_free(set.members);
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate catch representation");
        return XR_XIR_UNIT;
    }
    XrLirType *physical_members = storage;
    bool good = true;
    for (uint32_t p = 0; good && p < set.count; ++p) {
        XrXirType member = set.members[p].type;
        good = lower_is_reportable_error_enum(c, member) && lower_receive_type(c, member);
        if (good) physical_members[p] = lower_type(c, member);
    }
    XrLirType physical = XR_LIR_TYPE_INVALID;
    if (good) good = lower_build(c, xr_lir_error_union_type(c->module, physical_members, set.count, &physical));
    xr_compile_resources_free(physical_members);
    if (!good) { xr_compile_resources_free(set.members); return XR_XIR_UNIT; }
    uint32_t first = XR_XIR_CONSTRUCTED_TYPE_BASE + c->source->types->count;
    for (uint32_t i = 0; i < c->catch_union_count; ++i) {
        if (c->catch_unions[i].physical != physical) continue;
        xr_compile_resources_free(set.members);
        return (XrXirType)(first + i);
    }
    if (c->catch_union_count >= XR_XIR_CONSTRUCTED_TYPE_LIMIT - first) {
        xr_compile_resources_free(set.members);
        lower_unsupported(c, "catch union type limit");
        return XR_XIR_UNIT;
    }
    if (c->catch_union_count == c->catch_union_capacity) {
        uint32_t capacity = c->catch_union_count ? c->catch_union_count * 2 : 4;
        if (capacity > XR_XIR_CONSTRUCTED_TYPE_LIMIT - first) capacity = XR_XIR_CONSTRUCTED_TYPE_LIMIT - first;
        void *rows = c->catch_unions;
        if (xr_compile_resources_resize(context->resources, &rows, (size_t)capacity * sizeof(*c->catch_unions)) !=
                XR_COMPILE_RESOURCE_OK) {
            xr_compile_resources_free(set.members);
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate catch unions");
            return XR_XIR_UNIT;
        }
        c->catch_unions = rows;
        c->catch_union_capacity = capacity;
    }
    uint32_t index = c->catch_union_count++;
    c->catch_unions[index] = (LowerCatchUnion){.physical=physical,
        .node={.kind=XR_XIR_TYPE_UNION,.parameters=set.members,.parameter_count=set.count}};
    return (XrXirType)(first + index);
}
/* At a heterogeneous PHI, collect each nominal error once, including members
 * of an earlier PHI. Multiple incoming edges can carry the very same enum. */
static XrXirType lower_mixed_catch_join(Lower *c, const XrXirFunction *f, uint32_t block,
    const uint8_t *active, const uint8_t *uses) {
    const XrXirInstruction *phi = &f->instructions[f->blocks[block].first];
    const uint32_t type_count = c->source->types->count;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    void *marked = NULL;
    if (!type_count || xr_compile_resources_calloc(context->resources, type_count, sizeof(uint8_t), &marked) !=
            XR_COMPILE_RESOURCE_OK) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate catch member map");
        return XR_XIR_UNIT;
    }
    uint8_t *seen = marked;
    uint32_t count = 0;
    bool good = true;
    for (uint32_t a = 0; good && a < phi->args[1]; a += 2) {
        const uint32_t *input = &f->operands[phi->args[0] + a];
        if (!active[input[0]]) continue;
        XrXirType error = lower_catch_input(c, f, block, input, uses);
        const XrXirTypeNode *node = lower_catch_node(c, error);
        const bool union_type = node && node->kind == XR_XIR_TYPE_UNION;
        uint32_t length = union_type ? node->parameter_count : 1;
        for (uint32_t n = 0; n < length; ++n) {
            XrXirType member = union_type ? node->parameters[n].type : error;
            uint32_t id = (uint32_t)member - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (id >= type_count) { good = false; break; }
            if (!seen[id]) { seen[id] = 1; ++count; }
        }
    }
    XrXirType result = XR_XIR_UNIT;
    void *storage = NULL;
    if (good && count && count <= context->limits.parameters) {
        if (xr_compile_resources_calloc(context->resources, count, sizeof(XrXirType), &storage) == XR_COMPILE_RESOURCE_OK) {
            XrXirType *members = storage;
            uint32_t n = 0;
            for (uint32_t id = 0; id < type_count; ++id)
                if (seen[id]) members[n++] = (XrXirType)(id + XR_XIR_CONSTRUCTED_TYPE_BASE);
            result = lower_catch_union_type(c, members, count);
        } else lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate catch members");
    }
    xr_compile_resources_free(storage);
    xr_compile_resources_free(marked);
    return result;
}

static XrXirType lower_catch_join_type(Lower *c,const XrXirFunction *f,uint32_t block,
    const uint8_t *active,const uint8_t *uses) {
    const XrXirBlock *join = &f->blocks[block];
    const XrXirInstruction *phi = &f->instructions[join->first];
    /* A join inside an active cleanup scope is a catch that keeps control in
     * that scope; the scope's own exits still run its cleanups. */
    if ((join->panic && !lower_catch_recovered(c, f)) || !phi->args[1]) return XR_XIR_UNIT;
    XrXirType exact = XR_XIR_NEVER;
    for (uint32_t a = 0; a < phi->args[1]; a += 2) {
        const uint32_t *input = &f->operands[phi->args[0] + a];
        if (!active[input[0]]) continue;
        XrXirType error=lower_catch_input(c,f,block,input,uses);
        if (lower_empty_error(error)) return XR_XIR_UNIT;
        if (exact != XR_XIR_NEVER && exact != error) return lower_mixed_catch_join(c, f, block, active, uses);
        exact = error;
    }
    return exact == XR_XIR_ERROR || lower_is_reportable_error_enum(c,exact) || lower_is_error_union(c,exact) ? exact : XR_XIR_UNIT;
}

static void lower_catch_mark_join(LowerCatchPlan *plan,const XrXirFunction *f,uint32_t first,
    const uint8_t *active,XrXirType exact) {
    const XrXirInstruction *phi=&f->instructions[first];
    plan->types[first]=exact;
    for (uint32_t a=0; a<phi->args[1]; a+=2) {
        const uint32_t *input=&f->operands[phi->args[0]+a];
        if (!active[input[0]]) continue;
        const XrXirInstruction *producer=lower_place_definition(f,input[1]);
        if (producer && producer->op==XR_XIR_ERROR_ERASE) {
            uint32_t erased=(uint32_t)(producer-f->instructions);
            XrXirType original = xr_xir_operand_type(f, producer->args[0]);
            plan->types[erased]=original;
            /* An active local throw proved the immediately preceding constructor. */
            if (f->blocks[input[0]].frontier && erased && f->instructions[erased-1].op==XR_XIR_ENUM_NEW)
                plan->types[erased-1]=original;
        }
    }
}

static bool lower_catch_local_cleanup_exit(const Lower *c,const XrXirFunction *f,uint32_t block,
    const XrXirInstruction *exit) {
    const XrXirBlock *landing=&f->blocks[block];
    if (!landing->frontier || landing->count<3 || exit->immediate) return false;
    uint32_t erased=f->parameter_count+(uint32_t)(exit-f->instructions)-1;
    return exit->args[0]==erased && exit[-1].op==XR_XIR_ERROR_ERASE && lower_catch_type(c,f,erased)!=XR_XIR_UNIT;
}

/* The canonical pattern compares the tag of a proved narrowing with its
 * ordinal. A singleton enum has tag zero; payload comparisons remain live. */
static bool lower_catch_single_tag(const Lower *c,const XrXirFunction *f,
    const XrXirInstruction *test,bool *selected) {
    if (test->op!=XR_XIR_EQ_INT || test->type!=XR_XIR_BOOL) return false;
    const XrXirInstruction *tag=lower_place_definition(f,test->args[0]);
    const XrXirInstruction *ordinal=lower_place_definition(f,test->args[1]);
    if (!tag || tag->op!=XR_XIR_ENUM_TAG || tag->type!=XR_XIR_I64 ||
        !ordinal || ordinal->op!=XR_XIR_CONST_INT || ordinal->type!=XR_XIR_I64) return false;
    const XrXirInstruction *narrow=lower_place_definition(f,tag->args[0]);
    if (!narrow || narrow->op!=XR_XIR_ERROR_NARROW ||
        lower_catch_type(c,f,narrow->args[0])!=narrow->type) return false;
    XrXirTypeDescription description={0};
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
    if (xr_xir_compile_type_description(context,c->source->types,narrow->type,&description)!=XR_XIR_OK ||
        description.nominal_kind!=XR_XIR_NOMINAL_ENUM || description.variant_count!=1) return false;
    *selected=ordinal->immediate==0;
    return true;
}

static bool lower_catch_selector(const Lower *c,const XrXirFunction *f,
    const XrXirInstruction *test,bool *selected) {
    if (!test) return false;
    if (test->op!=XR_XIR_ERROR_IS) return lower_catch_single_tag(c,f,test,selected);
    XrXirType exact=lower_catch_type(c,f,test->args[0]);
    /* An error union's clause is decided by its runtime tag. */
    if (!exact || exact == XR_XIR_ERROR || lower_is_error_union(c,exact)) return false;
    *selected=exact==(XrXirType)test->immediate;
    return true;
}

/* Clauses over an error union test one member each. Where the members left
 * on a path are exactly the tested one, the test is known true, so the residue
 * after an exhaustive chain is unreachable. A false successor inherits the
 * members left, for the same tested value, only when the test is its sole
 * predecessor. A throw on that edge can project a single remaining member. */
static bool lower_catch_last_members(Lower *c,const XrXirFunction *f,LowerCatchPlan *plan) {
    static const uint8_t edges[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) edges,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    uint64_t *left=lower_alloc(c,f->block_count,sizeof(*left));
    uint32_t *tested=lower_alloc(c,f->block_count,sizeof(*tested));
    uint32_t *entries=lower_alloc(c,f->block_count,sizeof(*entries));
    bool good=left && tested && entries;
    for (uint32_t b=0;good && b<f->block_count;++b) {
        const XrXirInstruction *term=&f->instructions[f->blocks[b].first+f->blocks[b].count-1];
        for (uint32_t e=0;e<edges[term->op];++e) if (term->targets[e]<f->block_count) ++entries[term->targets[e]];
        if (f->blocks[b].panic<f->block_count && f->blocks[b].panic) ++entries[f->blocks[b].panic];
    }
    for (uint32_t b=0;good && b<f->block_count;++b) {
        const XrXirInstruction *term=&f->instructions[f->blocks[b].first+f->blocks[b].count-1];
        const XrXirInstruction *test=term->op==XR_XIR_BRANCH ? lower_place_definition(f,term->args[0]) : NULL;
        if (!test || test->op!=XR_XIR_ERROR_IS || plan->branches[b].op==XR_XIR_JUMP) continue;
        XrXirType exact=lower_catch_type(c,f,test->args[0]);
        const XrXirTypeNode *node=exact ? lower_catch_node(c,exact) : NULL;
        uint32_t member=0;
        if (!node || node->parameter_count>64 ||
            !lower_error_union_member(c,exact,(XrXirType)test->immediate,&member)) continue;
        uint64_t all=node->parameter_count==64 ? UINT64_MAX : (UINT64_C(1)<<node->parameter_count)-1u;
        uint64_t here=left[b] && tested[b]==test->args[0]+1 ? left[b] : all;
        if (here==(UINT64_C(1)<<member))
            plan->branches[b]=(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={term->targets[0]}};
        uint32_t next=term->targets[1];
        if (next<f->block_count && entries[next]==1) {
            left[next]=here&~(UINT64_C(1)<<member);
            tested[next]=test->args[0]+1;
            uint64_t remaining=left[next];
            if (remaining && !(remaining & (remaining - 1u))) {
                const XrXirInstruction *exit=lower_term(c,f,next);
                if (!exit) { good=false; break; }
                if (exit->op!=XR_XIR_THROW || exit->args[0]!=test->args[0]) continue;
                if (!plan->remainders)
                    plan->remainders=lower_alloc(c,f->block_count,sizeof(*plan->remainders));
                if (!plan->remainders) { good=false; break; }
                uint32_t ordinal=0;
                for (; remaining>1u; remaining>>=1u) ++ordinal;
                plan->remainders[next]=node->parameters[ordinal].type;
            }
        }
    }
    xr_free(left);
    xr_free(tested);
    xr_free(entries);
    return good;
}

static LowerCatchPlan *lower_catch_prepare(Lower *c,const XrXirFunction *f) {
    if (!c->catch_errors)
        c->catch_errors=lower_alloc(c,c->source->function_count,sizeof(*c->catch_errors));
    if (!c->catch_errors) return NULL;
    LowerCatchPlan *plan=&c->catch_errors[c->function];
    plan->types=lower_alloc(c,f->instruction_count,sizeof(*plan->types));
    plan->branches=lower_alloc(c,f->block_count,sizeof(*plan->branches));
    plan->predecessors=lower_alloc(c,f->block_count,sizeof(*plan->predecessors));
    return plan->types && plan->branches && plan->predecessors ? plan : NULL;
}

static bool lower_catch_forwards(const XrXirFunction *f,uint32_t block,
    const XrXirInstruction *exit,uint32_t error) {
    if (exit->op==XR_XIR_THROW || exit->op==XR_XIR_CLEANUP_ERROR) return exit->args[0]==error;
    if (exit->op!=XR_XIR_JUMP) return false;
    const XrXirInstruction *phi=&f->instructions[f->blocks[exit->targets[0]].first];
    if (phi->op!=XR_XIR_PHI || phi->type!=XR_XIR_ERROR) return false;
    for (uint32_t a=0;a<phi->args[1];a+=2) {
        const uint32_t *input=&f->operands[phi->args[0]+a];
        if (input[0]==block && input[1]==error) return true;
    }
    return false;
}

/* An inferred catch-all can have a guarded concrete binding after payload
 * patterns. Cut any proved-impossible forwarding edge before it can introduce
 * an extra input to an outer error PHI. */
static bool lower_catch_fold_residual(Lower *c,const XrXirFunction *f,LowerCatchPlan **plan) {
    uint8_t *reachable=NULL;
    bool good=true;
    for (uint32_t b=0;good && b<f->block_count;++b) {
        const XrXirInstruction *term=lower_term(c,f,b);
        if (!term) { good=false;break; }
        if (term->op!=XR_XIR_BRANCH) continue;
        const XrXirInstruction *test=lower_place_definition(f,term->args[0]);
        if (!test || test->op!=XR_XIR_ERROR_IS) continue;
        const XrXirInstruction *caught=lower_place_definition(f,test->args[0]);
        if (!caught || caught->op!=XR_XIR_PHI || caught->type!=XR_XIR_ERROR) continue;
        const XrXirInstruction *exit=lower_term(c,f,term->targets[1]);
        if (!exit) { good=false;break; }
        if (!lower_catch_forwards(f,term->targets[1],exit,test->args[0])) continue;
        if (!reachable) {
            reachable=lower_alloc(c,f->block_count,1);
            if (!reachable) return false;
            const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
            XrXirStatus status=xir_compile_local_error_reachability(context,c->source,c->function,
                reachable,f->block_count);
            if (status!=XR_XIR_OK) break;
        }
        if (!reachable[b] || !reachable[term->targets[0]] || reachable[term->targets[1]]) continue;
        if (!*plan) *plan=lower_catch_prepare(c,f);
        if (!*plan) { good=false;break; }
        (*plan)->branches[b]=(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={term->targets[0]}};
    }
    xr_free(reachable);
    return good;
}

static bool lower_catch_errors(Lower *c, const XrXirFunction *f) {
    if (lower_catch_plan(c, f)) return true;
    LowerCatchPlan *plan = NULL;
    uint8_t *active=NULL,*uses=NULL;
    bool good=true;
    for (uint32_t b=0; good && b<f->block_count; ++b) {
        uint32_t first = f->blocks[b].first;
        const XrXirInstruction *phi = &f->instructions[first];
        if (phi->op != XR_XIR_PHI || phi->type != XR_XIR_ERROR || lower_optional_error_join(c, b))
            continue;
        if (!uses) {
            active=lower_alloc(c,f->block_count,1);
            uses=lower_alloc(c,f->instruction_count,1);
            good=active && uses && lower_catch_fold_residual(c,f,&plan) &&
                lower_catch_reachable(c,f,active);
            if (!good) break;
            lower_count_operand_uses(c,f,uses);
        }
        if (!active[b]) continue;
        XrXirType exact=lower_catch_join_type(c,f,b,active,uses);
        if (!exact) continue;
        if (!plan) plan=lower_catch_prepare(c,f);
        if (!plan) { good=false;break; }
        lower_catch_mark_join(plan,f,first,active,exact);
    }
    xr_free(active);
    xr_free(uses);
    if (!good || !plan) return good;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirInstruction *term = lower_term(c, f, b);
        if (!term) return false;
        if (term->op == XR_XIR_INVOKE || term->op == XR_XIR_INVOKE_INDIRECT || term->op == XR_XIR_TASK_TIMEOUT ||
            (term->op == XR_XIR_TASK_AWAIT && lower_edge_count(c,f,term) == 2)) {
            uint32_t failed = term->targets[1];
            const XrXirInstruction *exit = lower_term(c, f, failed);
            if (!exit) return false;
            if ((exit->op==XR_XIR_JUMP || exit->op==XR_XIR_CLEANUP_ERROR) &&
                plan->types[f->blocks[exit->targets[0]].first] &&
                lower_forwarded_error_call(f,failed,f->parameter_count+f->blocks[failed].first,
                    exit->targets[0],exit->op,lower_catch_recovered(c,f))==term)
                plan->predecessors[failed] = b + 1;
        } else if (term->op == XR_XIR_BRANCH) {
            const XrXirInstruction *test = lower_place_definition(f, term->args[0]);
            bool selected=false;
            if (!lower_catch_selector(c,f,test,&selected)) continue;
            uint32_t target=term->targets[selected ? 0 : 1];
            plan->branches[b] = (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT,
                .targets = {target}};
        }
    }
    return lower_catch_last_members(c,f,plan);
}

static void lower_free_error_plans(Lower *c) {
    for (uint32_t f = 0; f < c->source->function_count && (c->optional_errors || c->catch_errors); ++f) {
        if (c->optional_errors) xr_free(c->optional_errors[f]);
        if (c->catch_errors) {
            xr_free(c->catch_errors[f].types);
            xr_free(c->catch_errors[f].branches);
            xr_free(c->catch_errors[f].predecessors);
            xr_free(c->catch_errors[f].remainders);
        }
    }
    xr_free(c->optional_errors);
    xr_free(c->catch_errors);
    for (uint32_t n = 0; n < c->catch_union_count; ++n)
        xr_compile_resources_free((void *)c->catch_unions[n].node.parameters);
    xr_compile_resources_free(c->catch_unions);
}

/* A catch binding or a proved exit projects an active variant field. The
 * read borrows the field for this block, so an owned member takes its own copy. */
static bool lower_catch_member(LowerFunction *f,uint32_t block,uint32_t value,XrXirType type,uint32_t variant,
    XrLirValue *result) {
    Lower *c = f->owner;
    XrLirValue input = {0};
    if (!lower_value(f, value, &input)) return false;
    XrLirType member = lower_type(c, type);
    XrLirInstruction get = {.op = XR_LIR_SUM_GET, .type = member, .bits = variant, .operands = &input,
        .operand_count = 1, .source = lower_source(c)};
    if (!lower_managed_type(c, member))
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &get, result));
    XrLirValue borrowed = {0};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &get, &borrowed)) &&
        lower_managed_copy(f, block, borrowed, result);
}
static bool lower_catch_value(LowerFunction *f, uint32_t block, const XrXirInstruction *op,
    XrLirValue *result) {
    Lower *c = f->owner;
    uint32_t variant = 0;
    if (op->op != XR_XIR_ERROR_ERASE && lower_catch_type(c, f->source, op->args[0]) == XR_XIR_ERROR) {
        bool test = op->op == XR_XIR_ERROR_IS;
        XrLirType target = lower_type(c, test ? (XrXirType)op->immediate : op->type);
        XrLirLiteral metadata = {0};
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input) ||
            !lower_build(c, xr_lir_error_literal(c->module, target, &metadata))) return false;
        XrLirInstruction read = {.op=test ? XR_LIR_ERROR_IS : XR_LIR_ERROR_NARROW,
            .type=test ? XR_LIR_I1 : target, .bits=((uint64_t)target << 32) | metadata.id,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, result));
    }
    bool member = op->op != XR_XIR_ERROR_ERASE && lower_error_union_member(c, lower_catch_type(c, f->source, op->args[0]),
        op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type, &variant);
    if (op->op == XR_XIR_ERROR_NARROW && member) return lower_catch_member(f, block, op->args[0], op->type, variant, result);
    if (op->op != XR_XIR_ERROR_IS) return lower_value(f, op->args[0], result);
    if (member) {
        XrLirValue input = {0}, tag = {0}, ordinal = {0};
        XrLirInstruction read = {.op = XR_LIR_SUM_TAG, .type = XR_LIR_I64, .operands = &input, .operand_count = 1,
            .source = lower_source(c)};
        XrLirInstruction constant = {.op = XR_LIR_CONST, .type = XR_LIR_I64, .bits = variant, .source = lower_source(c)};
        if (!lower_value(f, op->args[0], &input) ||
            !lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, &tag)) ||
            !lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &constant, &ordinal))) return false;
        XrLirValue pair[2] = {tag, ordinal};
        XrLirInstruction test = {.op = XR_LIR_ICMP, .type = XR_LIR_I1, .predicate = XR_LIR_EQ, .operands = pair,
            .operand_count = 2, .source = lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &test, result));
    }
    XrXirType exact = lower_catch_type(c, f->source, op->args[0]);
    XrLirInstruction select = {.op = XR_LIR_CONST, .type = XR_LIR_I1,
        .bits = exact == (XrXirType)op->immediate, .source = lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &select, result));
}
