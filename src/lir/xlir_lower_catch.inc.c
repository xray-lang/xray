/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_catch.inc.c - Carry exact business errors through ordinary catch
 */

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

static XrXirType lower_catch_type(const Lower *c, const XrXirFunction *f, uint32_t value) {
    const XrXirInstruction *made = lower_place_definition(f, value);
    if (!made) return XR_XIR_UNIT;
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    XrXirType exact = plan ? plan->types[value - f->parameter_count] : XR_XIR_UNIT;
    if (exact || made->op != XR_XIR_ERROR_ERASE) return exact;
    /* An assertion reports the payload directly. TaskResult.Error takes
     * its own snapshot when packing the sum. Keep the concrete input only
     * when that operation ends its lifetime. */
    const XrXirInstruction *next = f->instructions + xr_xir_next_operation(f, value - f->parameter_count + 1);
    const XrXirInstruction *end = f->instructions + f->instruction_count;
    if (next < end && next->op == XR_XIR_PANIC_ERROR && next->args[0] == value)
        return xr_xir_operand_type(f, made->args[0]);
    XrXirTaskResultType observation = {0};
    if (next < end && next->op == XR_XIR_ENUM_NEW && next->immediate == XR_XIR_TASK_RESULT_ERROR &&
        next->args[1] == 1 && f->operands[next->args[0]] == value &&
        next + 1 < end && next[1].op == XR_XIR_RELEASE && next[1].args[0] == value &&
        xr_xir_task_result_type_info(c->source->types, next->type, &observation))
        return xr_xir_operand_type(f, made->args[0]);
    return XR_XIR_UNIT;
}

static XrXirType lower_error_operand(const Lower *c, const XrXirFunction *f, uint32_t value) {
    XrXirType type = xr_xir_operand_type(f, value);
    if (type != XR_XIR_ERROR) return type;
    XrXirType caught = lower_catch_type(c, f, value);
    if (caught || value < f->parameter_count || value - f->parameter_count >= f->instruction_count)
        return caught ? caught : type;
    const XrXirInstruction *op = &f->instructions[value - f->parameter_count];
    /* A catch join records its exact inputs above. An ordinary Error value
     * owns a snapshot, even when its source enum has no managed fields. */
    if (op->op == XR_XIR_INVOKE_ERROR && op->immediate >= 0 && (uint64_t)op->immediate < f->instruction_count)
        caught = lower_origin_error(c, f, &f->instructions[op->immediate]);
    else caught = lower_task_result_error(c, f, op);
    return caught && caught != XR_XIR_NEVER ? caught : type;
}

static XrXirType lower_catch_remainder(const Lower *c,const XrXirFunction *f,uint32_t block,uint32_t value) {
    const LowerCatchPlan *plan=lower_catch_plan(c,f);
    if (!plan || !plan->remainders || !plan->remainders[block] ||
        lower_error_reaches(c,lower_error_operand(c,f,value),c->function)) return XR_XIR_UNIT;
    return plan->remainders[block];
}

static uint32_t lower_instruction_block(const XrXirFunction *f, uint32_t instruction) {
    uint32_t low = 0, high = f->block_count;
    while (high - low > 1) {
        uint32_t middle = low + (high - low) / 2;
        if (f->blocks[middle].first <= instruction) low = middle;
        else high = middle;
    }
    return low;
}

/* The block of the checked call that owns this error landing, plus one. The
 * call dominates the landing, so scalar state stays in place there. */
static uint32_t lower_invoke_failure_predecessor(const Lower *c, const XrXirFunction *f, uint32_t block) {
    uint32_t optional = lower_optional_error_predecessor(c, block);
    const XrXirInstruction *marker = &f->instructions[f->blocks[block].first];
    if (!optional && marker->op == XR_XIR_INVOKE_ERROR && marker->immediate >= 0 &&
        (uint64_t)marker->immediate < f->instruction_count) {
        const XrXirInstruction *call = &f->instructions[marker->immediate];
        if ((call->op == XR_XIR_INVOKE || call->op == XR_XIR_INVOKE_INDIRECT) && call->targets[1] == block)
            return lower_instruction_block(f, (uint32_t)marker->immediate) + 1;
    }
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    return optional || !plan ? optional : plan->predecessors[block];
}

/* Only an erasure and a join can choose between a concrete payload and a
 * snapshot. A single ordinary use requires the snapshot on every path. */
static void lower_catch_snapshot(const XrXirFunction *f, LowerCatchPlan *plan, uint32_t value) {
    if (value < f->parameter_count) return;
    uint32_t i = value - f->parameter_count;
    if (i >= f->instruction_count || f->instructions[i].type != XR_XIR_ERROR) return;
    XrXirOp producer = f->instructions[i].op;
    if (producer == XR_XIR_PHI || producer == XR_XIR_ERROR_ERASE) plan->types[i] = XR_XIR_ERROR;
}

/* A throw can enter a cleanup before reaching its handler. The cleanup
 * observes that same payload for a possible panic report. */
static bool lower_catch_through_cleanup(const XrXirFunction *f, uint32_t i) {
    if (f->instructions[i].op != XR_XIR_ERROR_ERASE) return false;
    uint32_t next = xr_xir_next_operation(f, i + 1);
    if (next >= f->instruction_count || f->instructions[next].op != XR_XIR_JUMP) return false;
    const XrXirBlock *target = &f->blocks[f->instructions[next].targets[0]];
    const XrXirInstruction *enter = &f->instructions[target->first];
    return enter->op == XR_XIR_CLEANUP_ENTER_ERROR && enter->args[0] == f->parameter_count + i;
}

static void lower_catch_value_uses(const Lower *c, const XrXirFunction *f, LowerCatchPlan *plan,
    const uint8_t *active, uint32_t use) {
    const XrXirInstruction *op = &f->instructions[use];
    if (op->op == XR_XIR_PHI) {
        if (op->type != XR_XIR_ERROR) return;
        for (uint32_t a = 0; a < op->args[1]; a += 2) {
            const uint32_t *pair = &f->operands[op->args[0] + a];
            if (!active[pair[0]] || pair[1] < f->parameter_count) continue;
            uint32_t i = pair[1] - f->parameter_count;
            /* Widening a live incoming value consumes an owner. Forwarding
             * a single catch input unchanged or running a cleanup on the
             * throw path requires no such conversion. */
            bool widening = op->args[1] > 2 && i < f->blocks[pair[0]].first &&
                !lower_catch_through_cleanup(f, i);
            if (plan->types[use] == XR_XIR_ERROR || i >= use || widening)
                lower_catch_snapshot(f, plan, pair[1]);
        }
        return;
    }
    /* A cleanup only records the displaced error for a panic report. Like
     * a throw or a tag test it accepts the handler's exact representation. */
    if (op->op == XR_XIR_RELEASE || op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW ||
        op->op == XR_XIR_CLEANUP_ENTER_ERROR || op->op == XR_XIR_THROW || op->op == XR_XIR_PANIC_ERROR) return;
    uint32_t count = lower_operand_count(c, f, op);
    for (uint32_t a = 0; a < count; ++a) lower_catch_snapshot(f, plan, lower_operand_at(f, op, a));
}

static bool lower_catch_reachable(Lower *c,const XrXirFunction *f,LowerCatchPlan *plan,uint8_t *active) {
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
        uint32_t block=queue[read];
        const XrXirInstruction *term=lower_term(c,f,block);
        if (!term) { good=false; break; }
        bool exact=term->op==XR_XIR_INVOKE || term->op==XR_XIR_TASK_AWAIT || term->op==XR_XIR_TASK_AWAIT_RESULT ||
            term->op==XR_XIR_SCOPE_JOIN || lower_iterator_pull(term->op);
        uint32_t ordinary=exact ? lower_edge_count(c,f,term) : edges[term->op];
        for (uint32_t e=0; e<ordinary; ++e) {
            uint32_t next=term->targets[e];
            if (!active[next]) {
                active[next]=1;
                queue[write++]=next;
            }
        }
        uint32_t unwind=f->blocks[block].unwind;
        if (unwind && !active[unwind-1]) {
            active[unwind-1]=1;
            queue[write++]=unwind-1;
        }
    }
    /* Propagate the required representation through chains of joins before
     * the forward pass resolves exact catch inputs. */
    for (uint32_t b = f->block_count; good && b > 0; --b) {
        if (!active[b - 1]) continue;
        const XrXirBlock *block = &f->blocks[b - 1];
        for (uint32_t n = block->count; n > 0; --n)
            lower_catch_value_uses(c, f, plan, active, block->first + n - 1);
    }
    xr_free(queue);
    return good;
}

/* The exact error one edge brings to a handler. Cleanup code can run between
 * the operation that failed and the handler, so the value names the source. */
static XrXirType lower_catch_input(const Lower *c,const XrXirFunction *f,uint32_t block,
    const uint32_t *input) {
    const XrXirBlock *pred=&f->blocks[input[0]];
    const XrXirInstruction *jump=&f->instructions[pred->first+pred->count-1];
    if (jump->op!=XR_XIR_JUMP || jump->targets[0]!=block) return XR_XIR_UNIT;
    if (input[1] < f->parameter_count)
        return f->parameters[input[1]] == XR_XIR_ERROR ? XR_XIR_ERROR : XR_XIR_UNIT;
    const XrXirInstruction *producer=lower_place_definition(f,input[1]);
    if (!producer || producer->type!=XR_XIR_ERROR) return XR_XIR_UNIT;
    if (producer->op == XR_XIR_ERROR_ERASE && lower_catch_type(c, f, input[1]) != XR_XIR_ERROR)
        return xr_xir_operand_type(f, producer->args[0]);
    return lower_error_operand(c, f, input[1]);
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
        /* An initializer joins errors before the module's bounds are recorded. */
        good = lower_is_reportable_error_enum(c, member) && lower_record_error_bound(c, member) &&
            lower_receive_type(c, member);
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
/* An error of one of these types enters an erased Error, whose clauses and
 * reports need the named identity of each enum. */
static bool lower_erased_member(Lower *c, XrXirType error) {
    if (error == XR_XIR_ERROR) return true;
    const XrXirTypeNode *node = lower_catch_node(c, error);
    if (!node || node->kind != XR_XIR_TYPE_UNION)
        return lower_is_reportable_error_enum(c, error) && lower_record_error_bound(c, error) && lower_receive_type(c, error);
    for (uint32_t n = 0; n < node->parameter_count; ++n)
        if (!lower_erased_member(c, node->parameters[n].type)) return false;
    return lower_record_error_bound(c, error) && lower_receive_type(c, error);
}
/* At a heterogeneous PHI, collect each nominal error once, including members
 * of an earlier PHI. Multiple incoming edges can carry the very same enum.
 * One erased Error among them makes the whole join erased. */
static XrXirType lower_mixed_catch_join(Lower *c, const XrXirFunction *f, uint32_t block,
    const uint8_t *active) {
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
    bool good = true, erased = false;
    for (uint32_t a = 0; a < phi->args[1]; a += 2) {
        const uint32_t *input = &f->operands[phi->args[0] + a];
        erased |= active[input[0]] && lower_catch_input(c, f, block, input) == XR_XIR_ERROR;
    }
    for (uint32_t a = 0; good && a < phi->args[1]; a += 2) {
        const uint32_t *input = &f->operands[phi->args[0] + a];
        if (!active[input[0]]) continue;
        XrXirType error = lower_catch_input(c, f, block, input);
        const XrXirTypeNode *node = lower_catch_node(c, error);
        const bool union_type = node && node->kind == XR_XIR_TYPE_UNION;
        if (erased) { good = lower_erased_member(c, error); continue; }
        uint32_t length = union_type ? node->parameter_count : 1;
        for (uint32_t n = 0; n < length; ++n) {
            XrXirType member = union_type ? node->parameters[n].type : error;
            uint32_t id = (uint32_t)member - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (id >= type_count) { good = false; break; }
            if (!seen[id]) { seen[id] = 1; ++count; }
        }
    }
    XrXirType result = erased && good ? XR_XIR_ERROR : XR_XIR_UNIT;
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
    const uint8_t *active) {
    const XrXirBlock *join = &f->blocks[block];
    const XrXirInstruction *phi = &f->instructions[join->first];
    if (!phi->args[1]) return XR_XIR_UNIT;
    XrXirType exact = XR_XIR_NEVER;
    for (uint32_t a = 0; a < phi->args[1]; a += 2) {
        const uint32_t *input = &f->operands[phi->args[0] + a];
        if (!active[input[0]]) continue;
        XrXirType error=lower_catch_input(c,f,block,input);
        if (lower_empty_error(error)) return XR_XIR_UNIT;
        if (exact != XR_XIR_NEVER && exact != error) return lower_mixed_catch_join(c, f, block, active);
        exact = error;
    }
    /* An initializer joins errors before the module's bounds are recorded. */
    const XrXirTypeNode *node = lower_catch_node(c, exact);
    if (node && node->kind == XR_XIR_TYPE_UNION &&
        (!lower_record_error_bound(c, exact) || !lower_receive_type(c, exact))) return XR_XIR_UNIT;
    return exact == XR_XIR_ERROR || lower_is_reportable_error_enum(c,exact) || lower_is_error_union(c,exact) ? exact : XR_XIR_UNIT;
}

static void lower_catch_mark_join(LowerCatchPlan *plan,const XrXirFunction *f,uint32_t first,
    const uint8_t *active,XrXirType exact) {
    const XrXirInstruction *phi=&f->instructions[first];
    plan->types[first]=exact;
    if (exact == XR_XIR_ERROR) return;
    for (uint32_t a=0; a<phi->args[1]; a+=2) {
        const uint32_t *input=&f->operands[phi->args[0]+a];
        if (!active[input[0]]) continue;
        const XrXirInstruction *producer=lower_place_definition(f,input[1]);
        if (producer && producer->op==XR_XIR_ERROR_ERASE) {
            uint32_t erased=(uint32_t)(producer-f->instructions);
            if (!plan->types[erased]) plan->types[erased]=xr_xir_operand_type(f, producer->args[0]);
        }
    }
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

/* Records MEMBER for every rethrow of VALUE that only ROOT leads to. Cleanup
 * code can separate the rejecting test from the rethrow. */
static bool lower_catch_remaining(Lower *c,const XrXirFunction *f,LowerCatchPlan *plan,uint32_t root,
    uint32_t value,XrXirType member) {
    static const uint8_t edges[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) edges,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    uint8_t *outside=NULL;
    uint32_t *stack=NULL;
    bool good=true;
    for (uint32_t b=0;good && b<f->block_count;++b) {
        const XrXirInstruction *exit=&f->instructions[f->blocks[b].first+f->blocks[b].count-1];
        if (exit->op!=XR_XIR_THROW || exit->args[0]!=value) continue;
        if (!outside) {
            outside=lower_alloc(c,f->block_count,1);
            stack=lower_alloc(c,f->block_count,sizeof(*stack));
            good=outside && stack;
            if (!good) break;
            uint32_t depth=root!=0;
            outside[0]=root!=0;
            while (depth) {
                const XrXirBlock *at=&f->blocks[stack[--depth]];
                const XrXirInstruction *term=&f->instructions[at->first+at->count-1];
                for (uint32_t e=0;e<edges[term->op];++e) {
                    uint32_t next=term->targets[e];
                    if (next>=f->block_count || next==root || outside[next]) continue;
                    outside[next]=1;
                    stack[depth++]=next;
                }
            }
        }
        if (outside[b]) continue;
        if (!plan->remainders)
            plan->remainders=lower_alloc(c,f->block_count,sizeof(*plan->remainders));
        good=plan->remainders!=NULL;
        if (good) plan->remainders[b]=member;
    }
    xr_free(outside);
    xr_free(stack);
    return good;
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
                uint32_t ordinal=0;
                for (; remaining>1u; remaining>>=1u) ++ordinal;
                if (!lower_catch_remaining(c,f,plan,next,test->args[0],node->parameters[ordinal].type)) {
                    good=false;
                    break;
                }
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

/* An inferred catch-all can have a guarded concrete binding after payload
 * patterns. Cut any proved-impossible forwarding edge before it can introduce
 * an extra input to an outer error PHI. A test that never runs forwards nothing
 * either. */
static bool lower_catch_fold_residual(Lower *c,const XrXirFunction *f,LowerCatchPlan *plan) {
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
        if (!reachable) {
            reachable=lower_alloc(c,f->block_count,1);
            if (!reachable) return false;
            const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
            XrXirStatus status=xir_compile_local_error_reachability(context,c->source,c->function,
                reachable,f->block_count);
            if (status!=XR_XIR_OK) break;
        }
        if (reachable[b] && (!reachable[term->targets[0]] || reachable[term->targets[1]])) continue;
        plan->branches[b]=(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={term->targets[0]}};
    }
    xr_free(reachable);
    return good;
}

static bool lower_catch_errors(Lower *c, const XrXirFunction *f) {
    if (lower_catch_plan(c, f)) return true;
    LowerCatchPlan *plan = NULL;
    uint8_t *active=NULL;
    bool good=true;
    for (uint32_t b=0; good && b<f->block_count; ++b) {
        uint32_t first = f->blocks[b].first;
        const XrXirInstruction *phi = &f->instructions[first];
        if (phi->op != XR_XIR_PHI || phi->type != XR_XIR_ERROR || lower_optional_error_join(c, b))
            continue;
        if (!active) {
            active=lower_alloc(c,f->block_count,1);
            plan=lower_catch_prepare(c,f);
            good=active && plan && lower_catch_fold_residual(c,f,plan) &&
                lower_catch_reachable(c,f,plan,active);
            if (!good) break;
        }
        if (!active[b] || plan->types[first] == XR_XIR_ERROR) continue;
        XrXirType exact=lower_catch_join_type(c,f,b,active);
        if (!exact) continue;
        lower_catch_mark_join(plan,f,first,active,exact);
    }
    xr_free(active);
    if (!good || !plan) return good;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirInstruction *term = lower_term(c, f, b);
        if (!term) return false;
        if (term->op == XR_XIR_INVOKE || term->op == XR_XIR_INVOKE_INDIRECT ||
            (term->op == XR_XIR_TASK_AWAIT && lower_edge_count(c,f,term) == 2)) {
            uint32_t failed = term->targets[1];
            const XrXirInstruction *exit = lower_term(c, f, failed);
            if (!exit) return false;
            if (exit->op==XR_XIR_JUMP &&
                plan->types[f->blocks[exit->targets[0]].first] &&
                lower_forwarded_error_call(f,failed,f->parameter_count+f->blocks[failed].first,
                    exit->targets[0])==term)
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
static bool lower_error_renamed(LowerFunction *, uint32_t, uint32_t, XrLirValue *);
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
    if (op->op == XR_XIR_ERROR_ERASE) {
        uint32_t index = (uint32_t)(op - f->source->instructions);
        XrXirType exact = lower_catch_type(c, f->source, f->source->parameter_count + index);
        if (exact && exact != XR_XIR_ERROR)
            return lower_error_renamed(f, block, index, result);
        /* The snapshot copies its payload. Checked releases the original. */
        return lower_value(f, op->args[0], result) &&
            lower_error_carried(c, f->blocks[block], XR_LIR_ERASED_ERROR, false, result);
    }
    if (lower_catch_type(c, f->source, op->args[0]) == XR_XIR_ERROR) {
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
    bool member = lower_error_union_member(c, lower_catch_type(c, f->source, op->args[0]),
        op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type, &variant);
    if (op->op == XR_XIR_ERROR_NARROW && member) return lower_catch_member(f, block, op->args[0], op->type, variant, result);
    if (op->op != XR_XIR_ERROR_IS)
        return lower_error_renamed(f, block, (uint32_t)(op - f->source->instructions), result);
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
