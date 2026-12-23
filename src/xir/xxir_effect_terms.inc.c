/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_terms.inc.c - Owned structural identities for contextual effects
 *
 * KEY CONCEPT:
 *   Verified declaration identities survive substitution without publishing a
 *   new executable descriptor or borrowing storage into the final summary.
 */
#include "../types/xty_nominal.h"
#include "../types/xty_match_internal.h"
#include "../base/xhash.h"

typedef struct EffectTermMemory {
    struct EffectTermMemory *next;
    size_t capacity, used;
    uint64_t alignment;
} EffectTermMemory;
typedef struct EffectTermFrame {
    XrXirTypeNode node;
    uint32_t index, next;
    void *children;
    size_t child_capacity;
} EffectTermFrame;
typedef struct EffectTerms {
    XrXirTypes types;
    XrXirNominalTable *owned_nominals;
    XrXirInterfaceTable *owned_interfaces;
    EffectTermMemory *memory, *slice;
    const XrXirCompileContext *remaining;
    XrXirStatus status;
    uint32_t capacity;
    size_t slice_capacity;
    EffectTermFrame *stack;
    XrXirType *cache;
    uint32_t stack_capacity,cache_count;
    uint32_t *intern_index;
    uint32_t intern_capacity;
    bool stack_claimed;
    XrXirTypeMatchScratch match;
} EffectTerms;

_Static_assert(_Alignof(EffectTermMemory)>=_Alignof(XrXirTypeNode) &&
    _Alignof(EffectTermMemory)>=_Alignof(XrXirInstruction) &&
    _Alignof(EffectTermMemory)>=_Alignof(void *) &&
    sizeof(EffectTermMemory)%_Alignof(EffectTermMemory)==0,
    "Effect term slices preserve structural metadata alignment");

/* All slices have the same owner lifetime. Reserved tail bytes are charged
 * physical storage; only admitted slices are initialized or read. */
static void *effect_terms_reserve(EffectTerms *pool, uint64_t count, size_t size) {
    if (!count || pool->status!=XR_XIR_OK) return NULL;
    if (!size) { pool->status=XR_XIR_BAD_STRUCTURE;return NULL; }
    size_t alignment=_Alignof(EffectTermMemory);
    if ((count>SIZE_MAX/size) || (count==UINT64_MAX)) {
        pool->status=XR_XIR_BUDGET;return NULL;
    }
    size_t bytes=(size_t)count*size;
    if (bytes>SIZE_MAX-(alignment-1)) { pool->status=XR_XIR_BUDGET;return NULL; }
    size_t rounded=(bytes+alignment-1)/alignment*alignment;
    EffectTermMemory *memory=pool->slice;
    if (rounded>4096 || !memory || rounded>memory->capacity-memory->used) {
        size_t capacity=rounded;
        if (rounded<=4096) {
            capacity=pool->slice_capacity ? pool->slice_capacity : 256;
            while (capacity<rounded) capacity*=2;
            if (pool->slice && capacity<4096) capacity*=2;
            if (capacity>4096) capacity=4096;
        }
        if (capacity>SIZE_MAX-sizeof(*memory)) {
            pool->status=XR_XIR_BUDGET;return NULL;
        }
        XrXirStatus status=XR_XIR_OK;
        memory=xir_compile_alloc(pool->remaining,sizeof(*memory)+capacity,&status);
        if (!memory) { pool->status=status;return NULL; }
        *memory=(EffectTermMemory){.next=pool->memory,.capacity=capacity};
        pool->memory=memory;
        if (rounded<=4096) { pool->slice=memory;pool->slice_capacity=capacity; }
    }
    void *output=(unsigned char *)(memory+1)+memory->used;
    memory->used+=rounded;return output;
}

/* Zero-dependent callers keep initialized admitted bytes. Full-copy callers
 * reserve only; they pay and initialize every payload byte before publication. */
static void *effect_terms_alloc(EffectTerms *pool, uint64_t count, size_t size) {
    void *output=effect_terms_reserve(pool,count,size);
    if (!output) return NULL;
    size_t bytes=(size_t)count*size;

    memset(output,0,bytes);return output;
}

/* Only constructor capacity lives here. Semantic descriptors and their
 * arena survive publication; type frames and matching stacks do not. */
static void effect_terms_scratch_free(EffectTerms *pool) {
    xr_compile_resources_free(pool->intern_index);
    pool->intern_index=NULL;pool->intern_capacity=0;
    if (pool->match.memory || pool->match.resources) {
        xr_xir_type_match_scratch_free(&pool->match);pool->match.resources=NULL;
    }
    for (uint32_t i=0;i<pool->stack_capacity;++i)
        xr_compile_resources_free(pool->stack[i].children);
    if (pool->stack) { xr_compile_resources_free(pool->stack);pool->stack=NULL; }
    if (pool->cache) pool->cache=NULL;
    if (pool->stack_capacity) pool->stack_capacity=0;
    if (pool->stack_claimed) pool->stack_claimed=false;
}

/* Backbone holders borrow the original arena and its constructor pointers.
 * They drop those pointer views; only the actual root frees the allocations. */
static inline XrXirStatus effect_terms_retire(const XrXirCompileContext *work,EffectTerms *pool,bool owns_scratch) {
    if (!xir_compile_context_valid(work) || !pool ||
        (owns_scratch && (pool->stack_claimed || !!pool->stack!=!!pool->stack_capacity ||
            (!!pool->cache!=!!pool->stack) || !!pool->intern_index!=!!pool->intern_capacity)))
        return XR_XIR_BAD_STRUCTURE;

    if (owns_scratch) effect_terms_scratch_free(pool);
    else {
        pool->intern_index=NULL;pool->intern_capacity=0;
        if (pool->stack) pool->stack=NULL;
        if (pool->cache) pool->cache=NULL;
        if (pool->stack_capacity) pool->stack_capacity=0;
        if (pool->stack_claimed) pool->stack_claimed=false;
        if (pool->match.memory) pool->match.memory=NULL;
        if (pool->match.resources) pool->match.resources=NULL;
    }
    if (pool->remaining) pool->remaining=NULL;
    return XR_XIR_OK;
}

static void effect_terms_free(EffectTerms *pool) {
    xr_xir_compile_nominal_free(pool->owned_nominals);pool->owned_nominals=NULL;
    xr_xir_compile_interfaces_free(pool->owned_interfaces);pool->owned_interfaces=NULL;
    effect_terms_scratch_free(pool);
    while (pool->memory) {
        EffectTermMemory *memory=pool->memory;pool->memory=memory->next;
        xr_compile_resources_free(memory);
    }
    pool->slice=NULL;pool->slice_capacity=0;
}
/* Shape equality intentionally excludes executable field/layout projections. */
static bool effect_term_same( const XrXirTypeNode *a, const XrXirTypeNode *b) {

    if (a->kind != b->kind || a->flags != b->flags || a->element != b->element ||
        a->result != b->result || a->parameter_count != b->parameter_count ||
        a->nominal.declaration != b->nominal.declaration ||
        a->nominal.argument_count != b->nominal.argument_count) return false;
    for (uint32_t i = 0; i < xr_xir_type_parameter_slots(a); ++i)
        if (a->parameters[i].type != b->parameters[i].type || a->parameters[i].mode != b->parameters[i].mode || a->parameters[i].escaping != b->parameters[i].escaping)
            return false;
    for (uint32_t i = 0; i < a->nominal.argument_count; ++i)
        if (a->nominal.arguments[i] != b->nominal.arguments[i]) return false;
    return true;
}

/* Hash the same structural fields as equality, independently of descriptor
 * padding and executable projections. Collisions still compare full shapes. */
static uint32_t effect_term_hash(const XrXirTypeNode *node) {
    const uint32_t fields[]={node->kind,node->flags,node->element,node->result,
        node->parameter_count,node->nominal.declaration,node->nominal.argument_count};
    uint32_t hash=xr_hash_bytes(fields,sizeof(fields));
    for (uint32_t p=0;p<xr_xir_type_parameter_slots(node);++p) {
        const XrXirCallableParameter *parameter=&node->parameters[p];
        const uint32_t parameter_fields[]={parameter->type,parameter->mode,parameter->escaping};
        hash=xr_hash_bytes_update(hash,parameter_fields,sizeof(parameter_fields));
    }
    return xr_hash_bytes_update(hash,node->nominal.arguments,
        (size_t)node->nominal.argument_count*sizeof(*node->nominal.arguments));
}

static bool effect_term_index(EffectTerms *pool) {
    if (pool->intern_index && pool->types.count<pool->intern_capacity/2) return true;
    uint64_t capacity=pool->intern_capacity ? (uint64_t)pool->intern_capacity*2 : 32;
    while (capacity/2<=pool->types.count) capacity*=2;
    if (capacity>UINT32_MAX || capacity>SIZE_MAX/sizeof(uint32_t)) {
        pool->status=XR_XIR_OVERFLOW;return false;
    }
    size_t bytes=(size_t)capacity*sizeof(uint32_t);
    uint32_t *index=xir_compile_alloc(pool->remaining,bytes,&pool->status);
    if (!index) return false;
    memset(index,0,bytes);
    uint32_t mask=(uint32_t)capacity-1;
    /* Seed pools may contain distinct executable projections of one effect
     * shape. Ascending insertion retains the original first-match ordinal. */
    for (uint32_t i=0;i<pool->types.count;++i) {
        const XrXirTypeNode *node=&pool->types.nodes[i];
        uint32_t at=effect_term_hash(node)&mask;
        while (index[at] && !effect_term_same(&pool->types.nodes[index[at]-1],node))
            at=(at+1)&mask;
        if (!index[at]) index[at]=i+1;
    }
    xr_compile_resources_free(pool->intern_index);
    pool->intern_index=index;pool->intern_capacity=(uint32_t)capacity;
    return true;
}

static XrXirType effect_term_intern_raw(EffectTerms *pool, XrXirTypeNode node) {
    if (pool->status != XR_XIR_OK) return XR_XIR_UNIT;
    if (!effect_term_index(pool)) return XR_XIR_UNIT;
    uint32_t at=effect_term_hash(&node)&(pool->intern_capacity-1);
    while (pool->intern_index[at]) {
        uint32_t i=pool->intern_index[at]-1;
        if (effect_term_same(&pool->types.nodes[i],&node))
            return (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i);
        at=(at+1)&(pool->intern_capacity-1);
    }
    uint32_t maximum = XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (pool->types.count == maximum) { pool->status = XR_XIR_BUDGET; return XR_XIR_UNIT; }
    if (pool->types.count >= pool->capacity) {
        uint32_t capacity = pool->types.count < 8 ? 8 : pool->types.count * 2;
        if (capacity > maximum) capacity = maximum;
        XrXirTypeNode *nodes = effect_terms_alloc(pool, capacity, sizeof(*nodes));
        if (!nodes) return XR_XIR_UNIT;
        if (pool->types.count) {  memcpy(nodes, pool->types.nodes, (size_t)pool->types.count * sizeof(*nodes)); }
        pool->types.nodes = nodes; pool->capacity = capacity;
    }
    if (node.nominal.argument_count) {
        XrXirType *arguments = effect_terms_alloc(pool, node.nominal.argument_count, sizeof(*arguments));
        if (!arguments) return XR_XIR_UNIT;
        {  memcpy(arguments, node.nominal.arguments, (size_t)node.nominal.argument_count * sizeof(*arguments)); }
        node.nominal.arguments = arguments;
    }
    uint32_t slots=xr_xir_type_parameter_slots(&node);
    if (slots) {
        XrXirCallableParameter *parameters = effect_terms_alloc(pool, slots, sizeof(*parameters));
        if (!parameters) return XR_XIR_UNIT;
        {  memcpy(parameters, node.parameters, (size_t)slots * sizeof(*parameters)); }
        node.parameters = parameters;
    }
    node.nominal.fields = NULL; node.nominal.field_count = 0;
    ((XrXirTypeNode *)pool->types.nodes)[pool->types.count] = node;
    pool->intern_index[at]=pool->types.count+1;
    return (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + pool->types.count++);
}
static XrXirType effect_term_intern(EffectTerms *pool,XrXirTypeNode node) {
    if (node.kind!=XR_XIR_TYPE_UNION) return effect_term_intern_raw(pool,node);
    XrXirStatus status=XR_XIR_OK;
    XrXirType *members=xir_compile_calloc(pool->remaining,node.parameter_count,sizeof(*members),&status);
    if (node.parameter_count && !members) {pool->status=status;return XR_XIR_UNIT;}
    for (uint32_t p=0;p<node.parameter_count;++p) members[p]=node.parameters[p].type;
    XrXirErrorUnion normalized={0};
    status=xr_xir_compile_error_union(pool->remaining,&pool->types,members,node.parameter_count,&normalized);
    xr_compile_resources_free(members);
    if (status!=XR_XIR_OK) {pool->status=status;return XR_XIR_UNIT;}
    if (!normalized.count) return normalized.scalar;
    node=(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,.parameters=normalized.members,.parameter_count=normalized.count};
    for (uint32_t p=0;p<node.parameter_count;++p) {
        uint32_t span=xr_xir_type_span(&pool->types,node.parameters[p].type);
        if (span>node.parameter_span) node.parameter_span=span;
    }
    XrXirType result=effect_term_intern_raw(pool,node);
    xr_compile_resources_free(normalized.members);
    return result;
}
static bool effect_term_ready(EffectTerms *pool, XrXirType type, const XrXirGeneric *arguments,
    const XrXirType *cache, XrXirType *result) {

    if ((uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT) {
        uint32_t p = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        if (p >= arguments->argument_count) { pool->status = XR_XIR_BAD_TYPE; return false; }
        *result = arguments->arguments[p]; return true;
    }
    const XrXirTypeNode *node = xr_xir_type_node(&pool->types, type);
    if (!node || !node->parameter_span) { *result = type; return true; }
    *result = cache[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE];
    return *result != XR_XIR_UNIT;
}
/* Active frames occupy the prefix; completed cache indices use its disjoint
 * tail. Every cache write prepays cleanup, so neither failure nor a later
 * substitution observes an earlier result. Child-buffer capacity is reusable. */
static XrXirStatus effect_term_stack(EffectTerms *pool,uint32_t size) {
    if (pool->stack_claimed || pool->cache_count) return XR_XIR_BAD_STRUCTURE;
    if (size>pool->stack_capacity) {
        uint64_t capacity=pool->stack_capacity ? (uint64_t)pool->stack_capacity*2 : 8;
        if (capacity<size) capacity=size;
        uint64_t bytes=capacity*(sizeof(EffectTermFrame)+sizeof(XrXirType));
        if (capacity>UINT32_MAX || bytes>SIZE_MAX) return XR_XIR_BUDGET;
        XrXirStatus status=XR_XIR_OK;
        EffectTermFrame *stack=xir_compile_alloc(pool->remaining,(size_t)bytes,&status);
        if (!stack) return status;
        size_t frame_bytes=(size_t)capacity*sizeof(*stack),cache_bytes=(size_t)capacity*sizeof(XrXirType);
        uint64_t copy=(uint64_t)pool->stack_capacity*sizeof(*stack);

        memset(stack,0,frame_bytes+cache_bytes);
        if (copy) memcpy(stack,pool->stack,(size_t)copy);
        xr_compile_resources_free(pool->stack);
        pool->stack=stack;pool->cache=(XrXirType *)(stack+(uint32_t)capacity);
        pool->stack_capacity=(uint32_t)capacity;
    }
    pool->stack_claimed=true;return XR_XIR_OK;
}

static bool effect_term_push(EffectTerms *pool,EffectTermFrame *frame,uint32_t index) {
    void *children=frame->children;size_t capacity=frame->child_capacity;
    *frame=(EffectTermFrame){.node=pool->types.nodes[index],.index=index,
        .children=children,.child_capacity=capacity};
    frame->node.parameter_span=0;
    uint64_t bytes=(uint64_t)frame->node.nominal.argument_count*sizeof(XrXirType)+
        (uint64_t)frame->node.parameter_count*sizeof(XrXirCallableParameter);
    if (bytes>SIZE_MAX) {
        pool->status=XR_XIR_BUDGET;return false;
    }
    if (bytes>capacity) {
        XrXirStatus status=XR_XIR_OK;
        children=xir_compile_alloc(pool->remaining,(size_t)bytes,&status);
        if (!children) { pool->status=status;return false; }
        xr_compile_resources_free(frame->children);
        frame->children=children;frame->child_capacity=(size_t)bytes;
    }

    if (bytes) memset(frame->children,0,(size_t)bytes);
    if (frame->node.kind==XR_XIR_TYPE_NOMINAL)
        frame->node.nominal.arguments=frame->node.nominal.argument_count ? frame->children : NULL;
    else frame->node.parameters=frame->node.parameter_count ? frame->children : NULL;
    return true;
}

static XrXirStatus effect_terms_substitute(EffectTerms *pool,XrXirType type,
    const XrXirGeneric *arguments,XrXirType *output) {
    *output=XR_XIR_UNIT;
    if (pool->status!=XR_XIR_OK) return pool->status;
    if (!xr_xir_type_span(&pool->types,type)) { *output=type;return XR_XIR_OK; }
    /* A bare binder is a vector lookup. It has no constructed child that
     * could need traversal storage; the original reader still checks bounds. */

    if ((uint32_t)type>=XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type<XR_XIR_TYPE_PARAMETER_LIMIT) {
        return effect_term_ready(pool,type,arguments,NULL,output)?XR_XIR_OK:pool->status;
    }
    uint32_t size=pool->types.count;
    XrXirStatus status=effect_term_stack(pool,size);
    if (status!=XR_XIR_OK) return status;
    EffectTermFrame *stack=pool->stack;XrXirType *cache=pool->cache;
    uint32_t depth=0;XrXirType result=XR_XIR_UNIT;
    if (!effect_term_ready(pool,type,arguments,cache,&result) && pool->status==XR_XIR_OK) {
        if (!size) pool->status=XR_XIR_BAD_TYPE;
        else if (effect_term_push(pool,&stack[depth],(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE)) ++depth;
    }
    while (depth && pool->status==XR_XIR_OK) {

        EffectTermFrame *frame=&stack[depth-1];
        XrXirTypeNode source=pool->types.nodes[frame->index];
        uint32_t components=source.kind==XR_XIR_TYPE_NOMINAL ? source.nominal.argument_count :
            source.kind==XR_XIR_TYPE_CALLABLE ? source.parameter_count+2 :
            (source.kind==XR_XIR_TYPE_TUPLE || source.kind==XR_XIR_TYPE_UNION || source.kind==XR_XIR_TYPE_DATA_UNION) ? source.parameter_count :
            (source.kind==XR_XIR_TYPE_MAP || source.kind==XR_XIR_TYPE_TASK || source.kind==XR_XIR_TYPE_ITERATOR) ? 2 : 1;
        if (frame->next==components) {
            if (pool->cache_count>=size || depth>size-pool->cache_count) {
                pool->status=XR_XIR_BAD_TYPE;break;
            }

            XrXirType substituted=effect_term_intern(pool,frame->node);
            if (pool->status==XR_XIR_OK) {
                uint32_t index=frame->index;cache[index]=substituted;
                stack[size-1-pool->cache_count++].index=index;
            }
            --depth;continue;
        }
        XrXirType child=source.element;
        if ((source.kind==XR_XIR_TYPE_MAP || source.kind==XR_XIR_TYPE_TASK || source.kind==XR_XIR_TYPE_ITERATOR) && frame->next)
            child=source.result;
        else if (source.kind==XR_XIR_TYPE_NOMINAL) child=source.nominal.arguments[frame->next];
        else if (source.kind==XR_XIR_TYPE_TUPLE || source.kind==XR_XIR_TYPE_UNION || source.kind==XR_XIR_TYPE_DATA_UNION) child=source.parameters[frame->next].type;
        else if (source.kind==XR_XIR_TYPE_CALLABLE && frame->next<=source.parameter_count)
            child=frame->next==source.parameter_count ? source.result : source.parameters[frame->next].type;
        if (!effect_term_ready(pool,child,arguments,cache,&result)) {
            if (pool->status!=XR_XIR_OK) break;
            uint32_t index=(uint32_t)child-XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (index>=frame->index || depth>=size-pool->cache_count) { pool->status=XR_XIR_BAD_TYPE;break; }
            if (effect_term_push(pool,&stack[depth],index)) ++depth;
            continue;
        }
        if (source.kind==XR_XIR_TYPE_NOMINAL) ((XrXirType *)frame->node.nominal.arguments)[frame->next]=result;
        else if ((source.kind==XR_XIR_TYPE_MAP || source.kind==XR_XIR_TYPE_TASK || source.kind==XR_XIR_TYPE_ITERATOR) && frame->next)
            frame->node.result=result;
        else if (source.kind!=XR_XIR_TYPE_CALLABLE && source.kind!=XR_XIR_TYPE_TUPLE && source.kind!=XR_XIR_TYPE_UNION && source.kind!=XR_XIR_TYPE_DATA_UNION) frame->node.element=result;
        else if (source.kind==XR_XIR_TYPE_CALLABLE && frame->next==source.parameter_count) frame->node.result=result;
        else if (source.kind==XR_XIR_TYPE_CALLABLE && frame->next>source.parameter_count) frame->node.element=result;
        else ((XrXirCallableParameter *)frame->node.parameters)[frame->next]=
            (XrXirCallableParameter){result,source.parameters[frame->next].mode,
                source.parameters[frame->next].escaping ||
                (source.kind==XR_XIR_TYPE_CALLABLE && !xr_xir_callable_signature(&pool->types,child) &&
                 xr_xir_callable_signature(&pool->types,result) && !xr_xir_type_is_c_callable(&pool->types,result))};
        uint32_t span=xr_xir_type_span(&pool->types,result);
        if (span>frame->node.parameter_span) frame->node.parameter_span=span;
        ++frame->next;
    }
    if (pool->status==XR_XIR_OK && !effect_term_ready(pool,type,arguments,cache,output) && pool->status==XR_XIR_OK)
        pool->status=XR_XIR_BAD_TYPE;
    /* Every published cache entry prepays its cleanup, including failure. */
    for (uint32_t n=0;n<pool->cache_count;++n) cache[stack[size-1-n].index]=XR_XIR_UNIT;
    pool->cache_count=0;pool->stack_claimed=false;return pool->status;
}

static inline bool effect_terms_scratch_retired(const EffectTerms *pool) {
    return pool && !pool->remaining && !pool->stack && !pool->cache &&
        !pool->stack_capacity && !pool->stack_claimed && !pool->intern_index &&
        !pool->intern_capacity && !pool->match.memory && !pool->match.resources;
}
