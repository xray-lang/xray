/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_constraint_proof.c - Bounded proofs from explicit declaration facts
 *
 * KEY CONCEPT:
 *   Matching methods do not establish conformance, and pending proofs are facts
 *   only when seeded by an authentic parameter declaration.
 */
#include "xxir_constraint_proof.h"
#include "xxir_constraint_proof_internal.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_interface_members.h"
#include "../types/xty_pool.h"
#include "../types/xty_description.h"
#include "../types/xty_task_result.h"
#include "../types/xty_match_internal.h"
#include "xxir_view_types_internal.h"
#include "xxir_key.h"
#include "xxir_hashable_internal.h"
#include "../types/xty_data_union.h"
#include "xxir_effect_contract_internal.h"
#include "../types/xty_json_domain.h"
#include "xxir_implementation.h"
#include "../types/xty_nominal.h"
#include "../types/xty_move_only.h"
#include "xxir_generic.h"
#include "xxir_stringable_internal.h"
#include "xxir_type_selection.h"
#include "../base/xmalloc.h"
#include "../shared/xnative_declaration.h"

typedef struct XrXirConstraintEnvironment {
    const XrXirTypes *types;
    const XrXirConstraint *constraints;
    uint32_t parameter_count;
    const XrXirConstraint *own_constraints;
    uint32_t parent_count;
    const XirMetadataDomain *domain;
    XrXirDeclarationContext owner;
    XrCompileRequestControl *control;
    XrXirStatus (*hashable_goals)(void *owner,XrXirType type);
    void *hashable_owner;
} XrXirConstraintEnvironment;
static const XrXirConstraint *constraint_fact(const XrXirConstraintEnvironment *environment, uint32_t parameter) {
    if (parameter >= environment->parameter_count) return NULL;
    return parameter < environment->parent_count ? &environment->constraints[parameter] :
        &environment->own_constraints[parameter-environment->parent_count];
}

typedef struct ConstraintWork {
    uint64_t remaining;
    uint32_t rows;
    XrCompileRequestControl *control;
} ConstraintWork;
static XrXirStatus constraint_step(ConstraintWork *work) {
    if (!work) return XR_XIR_OK;
    if (!work->remaining) return XR_XIR_BUDGET;
    --work->remaining;
    return xir_receive_step(work->control, &work->rows);
}

/* Canonical closed predicates do not acquire user interface conformances. */
static uint32_t constraint_marker_closure(uint32_t markers) {
    if (markers & (XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN))
        markers |= XR_XIR_CONSTRAINT_ATOMIC_VALUE;
    if (markers & XR_XIR_CONSTRAINT_INTEGER) markers |= XR_XIR_CONSTRAINT_COMPARABLE | XR_XIR_CONSTRAINT_HASHABLE;
    if (markers & (XR_XIR_CONSTRAINT_COMPARABLE | XR_XIR_CONSTRAINT_HASHABLE)) markers |= XR_XIR_CONSTRAINT_EQUAL;
    if (markers & (XR_XIR_CONSTRAINT_ATOMIC_VALUE | XR_XIR_CONSTRAINT_INTEGER))
        markers |= XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_COPYABLE;
    if (markers & (XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_CLASS)) markers |= XR_XIR_CONSTRAINT_COPYABLE;
    return markers;
}

/* The independent type proof has already checked ordered arguments and their
 * declaration bounds. Phantom arguments do not acquire an Equal obligation. */
static XrXirStatus constraint_equal_enum(const XrXirTypes *types,
    const XrXirTypeNode *node, ConstraintWork *work) {

    const XrXirNominalTable *table = types ? types->nominals : NULL;
    if (!table || node->nominal.declaration >= table->count) return XR_XIR_BAD_TYPE;
    uint32_t kind, arity, fields, count;
    const XrXirNominalVariant *variants;
    if (table->declarations) {

        const XrXirNominalDeclaration *d = &table->declarations[node->nominal.declaration];
        kind=d->kind; arity=d->parameter_count; fields=d->field_count;
        count=d->variant_count; variants=d->variants;
    } else if (table->identities) {

        const XrXirNominalIdentity *d = &table->identities[node->nominal.declaration];
        kind=d->kind; arity=d->arity; fields=d->field_count;
        count=d->variant_count; variants=d->variants;
    } else return XR_XIR_BAD_TYPE;
    if (kind!=XR_XIR_NOMINAL_ENUM || fields || node->nominal.field_count ||
        node->nominal.argument_count!=arity || (arity && !node->nominal.arguments) ||
        (count && !variants)) return XR_XIR_BAD_TYPE;
    for (uint32_t a=0;a<arity;++a) {

        XrXirStatus status = constraint_step(work);
        if (status != XR_XIR_OK) return status;
        if (node->nominal.arguments[a]==XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
    }
    for (uint32_t v=0;v<count;++v) {

        XrXirStatus status = constraint_step(work);
        if (status != XR_XIR_OK) return status;
        if (variants[v].field_begin || variants[v].field_count) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

static XrXirStatus constraint_equal(const XrXirConstraintEnvironment *environment,
    XrXirType type, const XrXirCompileContext *work) {
    for (;;) {
        if (!(work)) return XR_XIR_BUDGET;

        uint32_t id = (uint32_t)type;
        if (type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type) || type == XR_XIR_STRING) return XR_XIR_OK;
        if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
            const XrXirConstraint *fact = constraint_fact(environment,id-XR_XIR_TYPE_PARAMETER_BASE);
            return fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_EQUAL) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        }
        const XrXirTypeNode *node = xr_xir_type_node(environment->types,type);
        if (node && node->kind==XR_XIR_TYPE_NOMINAL)
            return constraint_equal_enum(environment->types,node,NULL);
        if (!node || (node->kind != XR_XIR_TYPE_ARRAY && node->kind != XR_XIR_TYPE_NULLABLE)) return XR_XIR_BAD_TYPE;
        if ((uint32_t)node->element >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
            (uint32_t)node->element < XR_XIR_CONSTRUCTED_TYPE_LIMIT && (uint32_t)node->element >= id)
            return XR_XIR_BAD_TYPE;
        type = node->element;
    }
}
/* Whether a type is one of the integer types, or a parameter that stands for one. */
static XrXirStatus constraint_integer(const XrXirConstraintEnvironment *environment, XrXirType type) {
    if (xr_xir_type_is_integer(type)) return XR_XIR_OK;
    if (!xr_xir_type_is_parameter(type)) return XR_XIR_BAD_TYPE;
    const XrXirConstraint *fact = constraint_fact(environment, (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE);
    return fact && fact->markers & XR_XIR_CONSTRAINT_INTEGER ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* A sort order alone is insufficient. Comparable supplies the source
 * operator '<' as well as equality. */
static XrXirStatus constraint_order(const XrXirConstraintEnvironment *environment, XrXirType type) {
    if (type == XR_XIR_STRING || xr_xir_type_is_number(type)) return XR_XIR_OK;
    if (!xr_xir_type_is_parameter(type)) return XR_XIR_BAD_TYPE;
    const XrXirConstraint *fact = constraint_fact(environment, (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE);
    return fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_COMPARABLE) ?
        XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* Whether every value of a type is an object of one class or of a class below
 * it. A parameter needs the promise; an interface and null are no class. */
static XrXirStatus constraint_class(const XrXirConstraintEnvironment *environment, XrXirType type) {
    if (!xr_xir_type_is_parameter(type))
        return xr_xir_type_is_class(environment->types, type) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    const XrXirConstraint *fact = constraint_fact(environment, (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE);
    return fact && fact->markers & XR_XIR_CONSTRAINT_CLASS ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
static XrXirStatus constraint_atomic(const XrXirConstraintEnvironment *environment,
    XrXirType type,uint32_t required) {

    uint32_t id=(uint32_t)type,actual=0;
    if (id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirConstraint *fact=constraint_fact(environment,id-XR_XIR_TYPE_PARAMETER_BASE);
        actual=fact ? constraint_marker_closure(fact->markers) : 0;
    } else if (type==XR_XIR_I64 || type==XR_XIR_F64)
        actual=constraint_marker_closure(XR_XIR_CONSTRAINT_ATOMIC_NUMBER);
    else if (type==XR_XIR_BOOL) actual=constraint_marker_closure(XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN);
    return (actual & required)==required ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
static XrXirStatus constraint_hashable(const XrXirConstraintEnvironment *environment,
    XrXirType type, const XrXirCompileContext *work,XirReadScratch *read) {
    if (!(work)) return XR_XIR_BUDGET;
    if (xr_xir_key_type(environment->types,type)) return XR_XIR_OK;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirConstraint *fact = constraint_fact(environment, id - XR_XIR_TYPE_PARAMETER_BASE);
        if (fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_HASHABLE)) return XR_XIR_OK;
    }
    /* The witness reader observes the authentic body owner's signatures.
     * Synthetic conformance pools have no ordinal map into that owner and
     * cannot acquire user witnesses from coincidentally equal type numbers. */
    if(!environment->domain || environment->types!=environment->domain->types ||
        !environment->hashable_goals)return XR_XIR_BAD_TYPE;
    XirMetadataProofContext proof={environment->domain,environment->owner};
    XrXirStatus status=xir_hashable_witness_read(work,&proof,type,read,environment->control);
    return status==XR_XIR_OK?environment->hashable_goals(environment->hashable_owner,type):status;
}
/* For a template type, its JSON obligation is the conjunction of the
 * capabilities of the parameters actually used by its fields. Instantiating
 * this formula follows only those arguments. Recursive instantiations need
 * no expansion, including those that nest a container in a type argument. */
typedef struct JsonObligation {
    uint64_t *parameters, *string_keys;
    uint32_t span;
    bool reached, union_checked;
} JsonObligation;

typedef struct JsonProof {
    const XrXirConstraintEnvironment *environment;
    const XrXirCompileContext *work;
    XirReadScratch *read;
    uint32_t required;
    ConstraintWork budget;
    JsonObligation *nodes;
    uint32_t *reachable, count;
    bool changed;
} JsonProof;

static XrXirStatus json_require(JsonProof *proof, JsonObligation *result,
    XrXirType type, const XrXirNominalType *binding, bool string_key);

static XrXirStatus json_parameter(JsonProof *proof, JsonObligation *result,
    uint32_t parameter, const XrXirNominalType *binding, bool string_key) {
    if (binding) {
        if (parameter >= binding->argument_count || !binding->arguments) return XR_XIR_BAD_STRUCTURE;
        return json_require(proof, result, binding->arguments[parameter], NULL, string_key);
    }
    if (parameter >= result->span) return XR_XIR_BAD_STRUCTURE;
    uint64_t bit = UINT64_C(1) << (parameter % 64);
    uint64_t *word = &(string_key ? result->string_keys : result->parameters)[parameter / 64];
    if (!(*word & bit)) {
        *word |= bit;
        proof->changed = true;
    }
    return XR_XIR_OK;
}

static XrXirStatus json_require(JsonProof *proof, JsonObligation *result,
    XrXirType type, const XrXirNominalType *binding, bool string_key) {
    XrXirStatus step = constraint_step(&proof->budget);
    if (step != XR_XIR_OK) return step;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT)
        return json_parameter(proof, result, id - XR_XIR_TYPE_PARAMETER_BASE, binding, string_key);
    if (string_key) return type == XR_XIR_STRING ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    /* The numbers of a JSON document are i64 and f64, and u64 fits neither. */
    if (type == XR_XIR_U64 && (proof->required & XR_XIR_CONSTRAINT_JSON_ENCODABLE)) return XR_XIR_BAD_TYPE;
    if (type == XR_XIR_BOOL || type == XR_XIR_STRING || type == XR_XIR_JSON_VALUE ||
        xr_xir_type_is_number(type)) return XR_XIR_OK;
    const XrXirTypeNode *node = xr_xir_type_node(proof->environment->types, type);
    if (type == XR_XIR_RUNE)
        return (proof->required & XR_XIR_CONSTRAINT_JSON_DECODABLE) ? XR_XIR_BAD_TYPE : XR_XIR_OK;
    if (!node) return XR_XIR_BAD_TYPE;
    JsonObligation *child = &proof->nodes[id - XR_XIR_CONSTRUCTED_TYPE_BASE];
    if (!child->reached) {
        child->reached = true;
        proof->reachable[proof->count++] = id - XR_XIR_CONSTRUCTED_TYPE_BASE;
        proof->changed = true;
    }
    for (uint32_t parameter = 0; parameter < child->span; ++parameter) {
        XrXirStatus status = constraint_step(&proof->budget);
        if (status != XR_XIR_OK) return status;
        uint64_t bit = UINT64_C(1) << (parameter % 64);
        if (child->parameters[parameter / 64] & bit) {
            status = json_parameter(proof, result, parameter, binding, false);
            if (status != XR_XIR_OK) return status;
        }
        if (child->string_keys[parameter / 64] & bit) {
            status = json_parameter(proof, result, parameter, binding, true);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}

static XrXirStatus json_nominal(JsonProof *proof, JsonObligation *result, XrXirType type) {
    XrXirTypeDescription description;
    const XrXirTypes *types = proof->environment->types;
    XrXirStatus status = xr_xir_compile_type_description(proof->work, types, type, &description);
    if (status != XR_XIR_OK) return status;
    const XrXirNominalDeclaration *declaration = description.definition;
    const XrXirNominalIdentity *identity = description.identity;
    uint32_t flags = declaration ? declaration->flags : identity->flags;
    uint32_t native = declaration ? declaration->native.native_id : identity->native.native_id;
    uint32_t field_policy = (proof->required & XR_XIR_CONSTRAINT_JSON_DECODABLE) ? 0 : flags;
    if (description.nominal_kind == XR_XIR_NOMINAL_ENUM)
        return constraint_equal_enum(types, description.node, &proof->budget);
    if (native) return XR_XIR_BAD_TYPE;
    if (description.nominal_kind == XR_XIR_NOMINAL_CLASS) {
        if (!(flags & XR_XIR_NOMINAL_DERIVE_JSON)) return XR_XIR_BAD_TYPE;
        if ((proof->required & XR_XIR_CONSTRAINT_JSON_DECODABLE) && !(flags & XR_XIR_NOMINAL_JSON_DECODABLE))
            return XR_XIR_UNSUPPORTED;
    } else if (description.nominal_kind != XR_XIR_NOMINAL_STRUCT) return XR_XIR_BAD_TYPE;
    if (description.nominal_kind == XR_XIR_NOMINAL_STRUCT &&
        (flags & XR_XIR_NOMINAL_MODULE_LITERAL) &&
        (proof->required & XR_XIR_CONSTRAINT_JSON_DECODABLE)) return XR_XIR_UNSUPPORTED;

    const XrXirNominalType *instance = description.instance;
    uint32_t arity = declaration ? declaration->parameter_count : identity->arity;
    if (instance->argument_count != arity || (!!instance->arguments != !!arity))
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t field = 0; field < description.field_count; ++field) {
        status = constraint_step(&proof->budget);
        if (status != XR_XIR_OK) return status;
        XrXirFieldDescription member;
        status = xr_xir_compile_description_field(proof->work, &description, field, &member);
        if (status != XR_XIR_OK) return status;
        XirJsonFieldAccess access = xir_json_encoding_field(field_policy, member.flags);
        if (access == XIR_JSON_FIELD_OMIT) continue;
        if (access == XIR_JSON_FIELD_DENY) return XR_XIR_UNSUPPORTED;
        if (declaration && member.resolved) {
            XirTypeMatchRead match = {types, types, instance->arguments, arity,
                member.template_type, member.type, proof->read, false};
            status = xir_type_match_read_metered(proof->work, &match,
                proof->environment->control, NULL, NULL, &proof->budget.remaining);
            if (status != XR_XIR_OK) return status;
        }
        status = member.resolved ? json_require(proof, result, member.type, NULL, false) :
            json_require(proof, result, member.template_type, instance, false);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus json_shape_step(void *context) {
    return constraint_step(context);
}

static XrXirStatus json_node(JsonProof *proof, uint32_t index) {
    JsonObligation *result = &proof->nodes[index];
    const XrXirTypes *types = proof->environment->types;
    const XrXirTypeNode *node = &types->nodes[index];
    XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + index);
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE:
    case XR_XIR_TYPE_ARRAY:
        return json_require(proof, result, node->element, NULL, false);
    case XR_XIR_TYPE_MAP: {
        XrXirStatus status = json_require(proof, result, node->element, NULL, true);
        return status == XR_XIR_OK ? json_require(proof, result, node->result, NULL, false) : status;
    }
    case XR_XIR_TYPE_NOMINAL:
        return json_nominal(proof, result, type);
    case XR_XIR_TYPE_TUPLE:
    case XR_XIR_TYPE_DATA_UNION:
        if (proof->required & XR_XIR_CONSTRAINT_JSON_DECODABLE) return XR_XIR_BAD_TYPE;
        if (!node->parameter_count || !node->parameters) return XR_XIR_BAD_STRUCTURE;
        if (node->kind == XR_XIR_TYPE_DATA_UNION && !result->union_checked) {
            XrXirStatus status = xir_data_union_shape_metered(types, type, json_shape_step, &proof->budget);
            if (status != XR_XIR_OK) return status;
            result->union_checked = true;
        }
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            XrXirStatus status = json_require(proof, result, node->parameters[p].type, NULL, false);
            if (status != XR_XIR_OK) return status;
        }
        return XR_XIR_OK;
    default:
        return XR_XIR_BAD_TYPE;
    }
}

static XrXirStatus json_bound_parameter(const XrXirConstraintEnvironment *environment,
    uint32_t parameter, uint32_t required) {
    const XrXirConstraint *fact = constraint_fact(environment, parameter);
    return fact && (fact->markers & required) == required ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}

static XrXirStatus constraint_json(const XrXirConstraintEnvironment *environment, XrXirType type,
    uint32_t required, const XrXirCompileContext *work, XirReadScratch *read) {
    if (!xir_compile_context_valid(work)) return XR_XIR_BAD_STRUCTURE;
    JsonProof proof = {.environment=environment, .work=work, .read=read, .required=required,
        .budget={work->limits.instructions, 0, environment->control}};
    XrXirStatus status = constraint_step(&proof.budget);
    if (status != XR_XIR_OK) return status;
    const XrXirTypes *types = environment->types;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT)
        return json_bound_parameter(environment, id - XR_XIR_TYPE_PARAMETER_BASE, required);
    if (!xr_xir_type_node(types, type)) return json_require(&proof, NULL, type, NULL, false);
    uint64_t bytes = (uint64_t)types->count * (sizeof(*proof.nodes) + sizeof(*proof.reachable));
    for (uint32_t i = 0; i < types->count; ++i) {
        status = constraint_step(&proof.budget);
        if (status != XR_XIR_OK) return status;
        if (types->nodes[i].parameter_span > XR_XIR_TYPE_PARAMETER_LIMIT - XR_XIR_TYPE_PARAMETER_BASE)
            return XR_XIR_BAD_STRUCTURE;
        uint64_t extra = (((uint64_t)types->nodes[i].parameter_span + 63) / 64) * 2 * sizeof(uint64_t);
        if (extra > UINT64_MAX - bytes) return XR_XIR_BUDGET;
        bytes += extra;
    }
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;
    proof.nodes = xir_read_scratch_alloc(work, read, (size_t)bytes, true, &status);
    if (!proof.nodes) return status;
    uint64_t *words = (uint64_t *)(proof.nodes + types->count);
    for (uint32_t i = 0; i < types->count; ++i) {
        status = constraint_step(&proof.budget);
        if (status != XR_XIR_OK) {
            xir_read_scratch_release(read, proof.nodes);
            return status;
        }
        proof.nodes[i].span = types->nodes[i].parameter_span;
        proof.nodes[i].parameters = words;
        size_t count = (size_t)(((uint64_t)proof.nodes[i].span + 63) / 64);
        proof.nodes[i].string_keys = words + count;
        words += 2 * count;
    }
    proof.reachable = (uint32_t *)words;
    uint32_t root_index = id - XR_XIR_CONSTRUCTED_TYPE_BASE;
    JsonObligation *root = &proof.nodes[root_index];
    proof.reachable[proof.count++] = root_index;
    root->reached = true;
    do {
        proof.changed = false;
        /* Follow newly discovered children in this pass, then return their
         * obligations to parents. Shared and recursive graphs may need another pass. */
        for (uint32_t i = 0; i < proof.count && status == XR_XIR_OK; ++i) {
            status = constraint_step(&proof.budget);
            if (status == XR_XIR_OK) status = json_node(&proof, proof.reachable[i]);
        }
        for (uint32_t end = proof.count; end > 0 && status == XR_XIR_OK; --end) {
            status = constraint_step(&proof.budget);
            if (status == XR_XIR_OK) status = json_node(&proof, proof.reachable[end - 1]);
        }
    } while (proof.changed && status == XR_XIR_OK);
    for (uint32_t p = 0; p < root->span && status == XR_XIR_OK; ++p) {
        status = constraint_step(&proof.budget);
        if (status != XR_XIR_OK) break;
        if (root->string_keys[p / 64] & (UINT64_C(1) << (p % 64))) {
            status = XR_XIR_BAD_TYPE;
            break;
        }
        if (root->parameters[p / 64] & (UINT64_C(1) << (p % 64)))
            status = json_bound_parameter(environment, p, required);
    }
    xir_read_scratch_release(read, proof.nodes);
    return status;
}

/* Whether a value of this type can be given out twice. A type parameter needs
 * the promise. An object and an end of a channel give out their identity; any
 * other type asks the types that it holds. */
static XrXirStatus constraint_copyable(const XrXirConstraintEnvironment *environment, XrXirType type, ConstraintWork *work) {
    XrXirStatus status = constraint_step(work);
    if (status != XR_XIR_OK) return status;
    const uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirConstraint *fact = constraint_fact(environment, id - XR_XIR_TYPE_PARAMETER_BASE);
        return fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_COPYABLE) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    }
    const XrXirTypeNode *node = xr_xir_type_node(environment->types, type);
    if (!node) return XR_XIR_OK;
    switch (node->kind) {
    case XR_XIR_TYPE_NOMINAL: {
        const XrXirNominalTable *table = environment->types->nominals;
        if (!table || node->nominal.declaration >= table->count) return XR_XIR_BAD_TYPE;
        const uint32_t kind = table->declarations ? table->declarations[node->nominal.declaration].kind :
            table->identities[node->nominal.declaration].kind;
        const uint32_t flags = table->declarations ? table->declarations[node->nominal.declaration].flags :
            table->identities[node->nominal.declaration].flags;
        if (kind != XR_XIR_NOMINAL_CLASS && flags & XR_XIR_NOMINAL_MOVE_ONLY) return XR_XIR_BAD_TYPE;
        for (uint32_t a = 0; kind != XR_XIR_NOMINAL_CLASS && status == XR_XIR_OK && a < node->nominal.argument_count; ++a)
            status = constraint_copyable(environment, node->nominal.arguments[a], work);
        return status;
    }
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_UNION: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; status == XR_XIR_OK && p < node->parameter_count; ++p)
            status = constraint_copyable(environment, node->parameters[p].type, work);
        return status;
    case XR_XIR_TYPE_MAP:
        status = constraint_copyable(environment, node->result, work);
        return status == XR_XIR_OK ? constraint_copyable(environment, node->element, work) : status;
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_SET: case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return constraint_copyable(environment, node->element, work);
    default:
        return XR_XIR_OK;
    }
}
static XrXirStatus constraint_copies(const XrXirConstraintEnvironment *environment, XrXirType type,
    const XrXirCompileContext *work) {
    if (!work) return XR_XIR_BUDGET;
    ConstraintWork budget = {work->limits.instructions, 0, environment->control};
    return constraint_copyable(environment, type, &budget);
}
static XrXirStatus constraint_markers(const XrXirConstraintEnvironment *environment,
    XrXirType type,uint32_t required,const XrXirCompileContext *work,XirReadScratch *read);
#include "xxir_tuple_sendable.inc.c"
static XrXirStatus constraint_markers(const XrXirConstraintEnvironment *environment,
    XrXirType type, uint32_t required, const XrXirCompileContext *work,XirReadScratch *read) {
    const XrXirTypes *types = environment->types;
    if (required & ~XR_XIR_CONSTRAINT_MASK) return XR_XIR_BAD_TYPE;
    uint32_t json = required & (XR_XIR_CONSTRAINT_JSON_ENCODABLE | XR_XIR_CONSTRAINT_JSON_DECODABLE);
    if (json) {
        XrXirStatus status = constraint_json(environment, type, json, work, read);
        if (status != XR_XIR_OK) return status;
        required &= ~json;
        if (!required) return XR_XIR_OK;
    }
    /* Everyone who waits for a task sees its error. */
    if (required & XR_XIR_CONSTRAINT_ERROR) required |= XR_XIR_CONSTRAINT_COPYABLE;
    if (required & XR_XIR_CONSTRAINT_COPYABLE) {
        XrXirStatus status = constraint_copies(environment, type, work);
        if (status != XR_XIR_OK) return status;
        required &= ~XR_XIR_CONSTRAINT_COPYABLE;
        if (!required) return XR_XIR_OK;
    }
    if (required & XR_XIR_CONSTRAINT_CLASS) {
        XrXirStatus status = constraint_class(environment, type);
        if (status != XR_XIR_OK) return status;
        required &= ~XR_XIR_CONSTRAINT_CLASS;
        if (!required) return XR_XIR_OK;
    }
    if (required & XR_XIR_CONSTRAINT_INTEGER) return constraint_integer(environment, type); /* and so all the rest */
    const XrXirTypeNode *expression=xr_xir_type_node(types,type);
    if (expression && expression->kind==XR_XIR_TYPE_DATA_UNION) {
        if(required & ~XR_XIR_CONSTRAINT_SENDABLE)return XR_XIR_BAD_TYPE;
        if(!xr_xir_data_union_shape(types,type))return XR_XIR_BAD_TYPE;
        for(uint32_t p=0;p<expression->parameter_count;++p) {
            XrXirStatus status=constraint_markers(environment,expression->parameters[p].type,required,work,read);
            if(status!=XR_XIR_OK)return status;
        }
        return XR_XIR_OK;
    }
    if (expression && expression->kind==XR_XIR_TYPE_UNION) {
        if (required & ~(XR_XIR_CONSTRAINT_ERROR|XR_XIR_CONSTRAINT_SENDABLE)) return XR_XIR_BAD_TYPE;
        if (expression->parameter_count<2 || !expression->parameters) return XR_XIR_BAD_TYPE;
        for (uint32_t p=0;p<expression->parameter_count;++p) {
            XrXirStatus status=constraint_markers(environment,expression->parameters[p].type,
                required|XR_XIR_CONSTRAINT_ERROR,work,read);
            if (status!=XR_XIR_OK) return status;
        }
        return XR_XIR_OK;
    }
    if (required & XR_XIR_CONSTRAINT_HASHABLE) {
        XrXirStatus status = constraint_hashable(environment, type, work,read);
        if (status != XR_XIR_OK) return status;
    }
    uint32_t atomic=required & (XR_XIR_CONSTRAINT_ATOMIC_VALUE | XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN);
    if (atomic) {
        XrXirStatus status=constraint_atomic(environment,type,atomic);
        if (status!=XR_XIR_OK) return status;
    }
    if (required & XR_XIR_CONSTRAINT_ERROR) {
        if (!(work)) return XR_XIR_BUDGET;

        uint32_t id = (uint32_t) type;
        bool parameter = id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT;
        const XrXirConstraint *fact = parameter ? constraint_fact(environment,id-XR_XIR_TYPE_PARAMETER_BASE) : NULL;
        if (parameter ? (!fact || !(fact->markers & XR_XIR_CONSTRAINT_ERROR)) :
            (type != XR_XIR_NEVER && type != XR_XIR_ERROR && !xr_xir_type_is_enum(types, type))) return XR_XIR_BAD_TYPE;
    }
    if (required & XR_XIR_CONSTRAINT_COMPARABLE) {
        XrXirStatus status = constraint_order(environment, type);
        if (status != XR_XIR_OK) return status;
    }
    if (required & XR_XIR_CONSTRAINT_EQUAL) {
        XrXirStatus status = constraint_equal(environment,type,work);
        if (status != XR_XIR_OK) return status;
    }
    if (!(required & XR_XIR_CONSTRAINT_SENDABLE)) return XR_XIR_OK;
    for (;;) {
        if (!(work)) return XR_XIR_BUDGET;

        uint32_t id = (uint32_t) type;
        if (type == XR_XIR_NEVER || type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type) || type == XR_XIR_STRING) return XR_XIR_OK;
        if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
            const XrXirConstraint *fact = constraint_fact(environment,id-XR_XIR_TYPE_PARAMETER_BASE);
            return fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_SENDABLE) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        }
        const XrXirTypeNode *node = xr_xir_type_node(types, type);
        if (node && node->kind == XR_XIR_TYPE_CALLABLE) return sendable_callable(node);
        if (node && node->kind == XR_XIR_TYPE_ATOMIC)
            return constraint_atomic(environment,node->element,XR_XIR_CONSTRAINT_ATOMIC_VALUE);
        if (node && (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_NOMINAL ||
                     node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET || node->kind == XR_XIR_TYPE_DATA_UNION))
            return constraint_sendable_graph(environment,type,work,read);
        if (node && node->kind == XR_XIR_TYPE_FIXED_ARRAY) {
            /* Immutable fixed bytes inherit only their admitted scalar element's
             * transfer proof. A kind tag alone does not authenticate storage. */
            if (node->nominal.declaration || node->nominal.arguments || node->nominal.argument_count ||
                node->nominal.fields || node->nominal.field_count) return XR_XIR_BAD_STRUCTURE;
            if (!xr_xir_fixed_array_element_admitted(node->element) || !node->parameter_count ||
                node->parameter_count > 65535 ||
                node->parameters || node->result != XR_XIR_UNIT || node->flags || node->parameter_span)
                return XR_XIR_BAD_TYPE;
        }
        if (!node || (node->kind != XR_XIR_TYPE_FIXED_ARRAY && node->kind != XR_XIR_TYPE_ARRAY &&
                      node->kind != XR_XIR_TYPE_NULLABLE && node->kind != XR_XIR_TYPE_TASK &&
                      !xr_xir_type_kind_is_channel_endpoint(node->kind))) return XR_XIR_BAD_TYPE;
        if ((uint32_t) node->element >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
            (uint32_t) node->element < XR_XIR_CONSTRUCTED_TYPE_LIMIT && (uint32_t) node->element >= id)
            return XR_XIR_BAD_TYPE;
        type = node->element;
    }
}
static bool constraint_native_unit(const XrXirTypes *types, XrXirDeclarationContext owner,
    uint32_t parameter, uint32_t count, XrXirType type) {
    if (type!=XR_XIR_UNIT || owner.kind!=XR_XIR_CONTEXT_NOMINAL || parameter ||
        !types || !types->nominals || !types->nominals->declarations || owner.declaration>=types->nominals->count)
        return false;
    uint32_t native=types->nominals->declarations[owner.declaration].native.native_id;
    return (xr_native_channel_result(native).variants && count==1) ||
        (native==XR_NATIVE_DECLARATION_TASK_RESULT && count==2);
}
static XrXirStatus constraint_environment(const XirMetadataDomain *module, XrXirDeclarationContext owner,
    XrXirConstraintEnvironment *environment) {
    if (!module || (owner.kind != XR_XIR_CONTEXT_INTERFACE_METHOD && owner.member)) return XR_XIR_BAD_STRUCTURE;
    *environment = (XrXirConstraintEnvironment){.types=module->types,.domain=module,.owner=owner};
    if (owner.kind == XR_XIR_CONTEXT_FUNCTION) {
        if (owner.declaration >= module->function_count) return XR_XIR_BAD_STRUCTURE;
        if (module->generics) {
            const XrXirGeneric *g = &module->generics[owner.declaration];
            environment->constraints = g->constraints; environment->parameter_count = g->parameter_count;
        }
    } else if (owner.kind == XR_XIR_CONTEXT_NOMINAL) {
        const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
        if (!table || !table->declarations || owner.declaration >= table->count) return XR_XIR_BAD_STRUCTURE;
        const XrXirNominalDeclaration *d = &table->declarations[owner.declaration];
        environment->constraints = d->constraints; environment->parameter_count = d->parameter_count;
    } else if (owner.kind == XR_XIR_CONTEXT_INTERFACE || owner.kind == XR_XIR_CONTEXT_INTERFACE_METHOD) {
        const XrXirInterfaceTable *table = module->types ? module->types->interfaces : NULL;
        if (!table || !table->declarations || owner.declaration >= table->count) return XR_XIR_BAD_STRUCTURE;
        const XrXirInterfaceDeclaration *d = &table->declarations[owner.declaration];
        environment->constraints = d->constraints; environment->parameter_count = d->parameter_count;
        if (owner.kind == XR_XIR_CONTEXT_INTERFACE_METHOD) {
            if (!d->methods || owner.member >= d->method_count) return XR_XIR_BAD_STRUCTURE;
            const XrXirInterfaceMethod *m = &d->methods[owner.member];
            if (d->parameter_count > 65536 || m->own_parameter_count > 65536-d->parameter_count ||
                (!!m->constraints != !!m->own_parameter_count)) return XR_XIR_BAD_STRUCTURE;
            environment->parent_count = d->parameter_count;
            environment->own_constraints = m->constraints;
            environment->parameter_count += m->own_parameter_count;
            return d->parameter_count && !d->constraints ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
        }
    } else if (owner.kind != XR_XIR_CONTEXT_CLOSED || owner.declaration) return XR_XIR_BAD_STRUCTURE;
    environment->parent_count = environment->parameter_count;
    return environment->parameter_count && !environment->constraints ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
}
typedef struct ConstraintObligation {
    struct ConstraintObligation *next;
    const XirMetadataDomain *declaration_domain;
    const XrXirTypes *requirement_types;
    XrXirConstraint requirement;
    const XrXirType *arguments;
    uint32_t argument_count;
    XrXirType subject;
    bool type_use;
} ConstraintObligation;
/* Small operation-local blocks retain actual allocator ownership. The queue
 * remains FIFO; a block is storage, never evidence about another proof. */
typedef struct ConstraintProofMemory {
    struct ConstraintProofMemory *next;
    uint32_t used, capacity, payload_capacity;
    bool claimed;
    ConstraintObligation *tasks;
} ConstraintProofMemory;
enum { CONSTRAINT_PROOF_BLOCK_CAPACITY = 8 };
typedef struct ConstraintProof {
    const XirMetadataProofContext *context;
    XrXirConstraintEnvironment environment;
    ConstraintObligation *first, *last;
    ConstraintProofMemory *active;
    XirConstraintScratch local;
    XirConstraintScratch *scratch;
    bool borrowed_scratch;
    XirReadScratch *read;
    XrXirCompileContext *budget;
    uint64_t nominal_work;
    XirStringableRead stringable;
    unsigned char *type_seen;
    uint32_t initialized_prefix;
    XrXirInterfaceClosure *seed_closure;
    XrXirTypes seed_types;
} ConstraintProof;
/* A block can also own data borrowed by its tasks, such as the selected
 * type arguments of an interface requirement. No block moves during a proof. */
static XrXirStatus proof_memory(ConstraintProof *proof, uint32_t capacity, uint32_t payload) {
    uint64_t bytes = sizeof(ConstraintProofMemory) +
        (uint64_t)capacity * sizeof(ConstraintObligation) + payload;
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;
    XrXirStatus allocation_status = XR_XIR_OK;
    ConstraintProofMemory *memory = proof->scratch->memory;
    while (memory) {

        if (!memory->claimed && memory->capacity >= capacity && memory->payload_capacity >= payload)
            break;
        memory = memory->next;
    }
    if (!memory) {
        memory = xir_read_scratch_alloc(proof->budget,proof->read,(size_t)bytes,false,&allocation_status);
        if (!memory) return allocation_status;
        memory->next = proof->scratch->memory; memory->capacity = capacity;
        memory->payload_capacity = payload;
        memory->tasks = (ConstraintObligation *)(memory + 1);
        proof->scratch->memory = memory;
    }
    memory->used = 0; memory->claimed = true; proof->active = memory;
    return XR_XIR_OK;
}
static XrXirStatus proof_enqueue(ConstraintProof *proof, ConstraintObligation task) {

    if (!proof->active || proof->active->used == proof->active->capacity) {
        XrXirStatus status = proof_memory(proof, CONSTRAINT_PROOF_BLOCK_CAPACITY, 0);
        if (status != XR_XIR_OK) return status;
    }
    ConstraintObligation *copy = &proof->active->tasks[proof->active->used++];
    *copy = task; copy->next = NULL;
    if (proof->last) proof->last->next = copy; else proof->first = copy;
    proof->last = copy; return XR_XIR_OK;
}
static void constraint_scratch_free(XirConstraintScratch *scratch,XirReadScratch *read) {
    if (!scratch) return;
    while (scratch->memory) { ConstraintProofMemory *next = scratch->memory->next;
        xir_read_scratch_release(read,scratch->memory); scratch->memory = next; }
    *scratch=(XirConstraintScratch){0};
}
XR_FUNC void xr_xir_constraint_scratch_free(XirConstraintScratch *scratch) {
    constraint_scratch_free(scratch,NULL);
}
static void proof_dispose(ConstraintProof *proof) {
    if (proof->borrowed_scratch) {
        /* No task, seen bit, seed closure or environment is carried into the next
         * query. Owned bytes survive; every selected task is assigned afresh. */
        for (ConstraintProofMemory *m = proof->scratch->memory; m; m = m->next)
            m->claimed = false;
    } else constraint_scratch_free(proof->scratch,proof->read);
    xr_xir_compile_interface_closure_free(proof->seed_closure);
}
static XrXirStatus proof_type(ConstraintProof *proof, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(proof->environment.types,type);
    if (!node) return xr_xir_compile_type_expression_shape(proof->budget, proof->environment.types, type, proof->environment.parameter_count);

    if (node) {
        uint32_t count = proof->environment.types->count;
        if (!proof->type_seen) {

            const uint32_t capacity = count < CONSTRAINT_PROOF_BLOCK_CAPACITY ? count : CONSTRAINT_PROOF_BLOCK_CAPACITY;
            XrXirStatus status = proof_memory(proof, capacity, count);
            if (status != XR_XIR_OK) return status;
            /* Each query initializes a byte before its first seen lookup. */
            proof->type_seen = (unsigned char *)(proof->active->tasks + proof->active->capacity);
        }
        uint32_t index = (uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (index >= proof->initialized_prefix) {
            uint32_t end = index + 1, bytes = end - proof->initialized_prefix;
            /* Charge the real zero writes and prefix update before either. */

            memset(proof->type_seen + proof->initialized_prefix, 0, bytes);
            proof->initialized_prefix = end;
        }
        if (proof->type_seen[index]) return XR_XIR_OK;
        proof->type_seen[index] = 1;
    }
    ConstraintObligation task = {0}; task.type_use = true; task.subject = type;
    return proof_enqueue(proof,task);
}
static XrXirStatus proof_type_edge(ConstraintProof *proof, uint32_t earlier, XrXirType type) {
    if (xr_xir_type_node(proof->environment.types,type) &&
        (uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE >= earlier) return XR_XIR_BAD_TYPE;
    return proof_type(proof,type);
}
static XrXirStatus proof_arguments(ConstraintProof *proof, const XirMetadataDomain *declaration_domain,
    XrXirDeclarationContext owner, const XrXirType *arguments, uint32_t count) {
    XrXirConstraintEnvironment formal = {0};
    XrXirStatus status = constraint_environment(declaration_domain,owner,&formal);
    if (status != XR_XIR_OK) return status;
    if (formal.parameter_count != count || (!!arguments != !!count)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t a = 0; a < count; ++a) {
        if (constraint_native_unit(declaration_domain->types,owner,a,count,arguments[a])) {
            const XrXirConstraint *fact=constraint_fact(&formal,a);
            if (fact->markers || fact->interface_count || fact->interfaces) return XR_XIR_BAD_TYPE;
            /* The authenticated zero-payload binder has no conformance requirement. */
            status=proof_type(proof,arguments[a]);
            if (status!=XR_XIR_OK) return status;
            continue;
        }
        if (!xr_xir_constraint_argument_shape(proof->environment.types,arguments[a],proof->environment.parameter_count))
            return XR_XIR_BAD_TYPE;
        uint32_t borrowed=0;
        status=xr_xir_compile_view_type_flags(proof->budget,proof->environment.types,arguments[a],&borrowed);
        if (status!=XR_XIR_OK) return status;
        if (borrowed) return XR_XIR_BAD_TYPE;
        ConstraintObligation task = {0}; task.declaration_domain = declaration_domain;
        task.requirement = *constraint_fact(&formal,a); task.arguments = arguments;
        task.argument_count = count; task.subject = arguments[a];
        status = proof_enqueue(proof,task);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
/* These are ordinary goals in this operation's FIFO, never seeded facts.
 * Conditional method constraints use the witness reader's actual substituted
 * arguments (or no arguments for a genuinely closed method). */
static XrXirStatus proof_hashable_goals(void *owner,XrXirType type) {
    ConstraintProof *proof=owner;
    XirMetadataProofContext context={proof->environment.domain,proof->environment.owner};
    XirHashableTargets targets={0};
    XrXirStatus status=xir_hashable_witness_targets(proof->budget,&context,type,proof->read,
        proof->environment.control,&targets);
    for(uint32_t i=0;status==XR_XIR_OK && i<2;++i)
        status=proof_arguments(proof,proof->environment.domain,
            (XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,targets.functions[i],0},
            targets.arguments,targets.argument_count);
    return status;
}
static XrXirStatus proof_nominal(ConstraintProof *proof, const XirMetadataDomain *module,
    const XrXirTypeNode *node) {
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    if (!table || node->nominal.declaration >= table->count) return XR_XIR_BAD_TYPE;
    /* Runtime identity-only pools have no declaration constraints. Their
     * source Checked obligations are checked by independent provenance. */
    if (!table->declarations) return table->identities ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    return proof_arguments(proof,module,(XrXirDeclarationContext){XR_XIR_CONTEXT_NOMINAL,node->nominal.declaration,0},
        node->nominal.arguments,node->nominal.argument_count);
}
static XrXirStatus proof_type_task(ConstraintProof *proof, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(proof->environment.types,type);
    if (!node) return type == XR_XIR_UNIT ||
        xr_xir_constraint_argument_shape(proof->environment.types,type,proof->environment.parameter_count) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    if (node->parameter_span > proof->environment.parameter_count) return XR_XIR_BAD_TYPE;
    uint32_t index = (uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirStatus status = XR_XIR_OK;
    /* Descriptor shapes have been admitted. Each edge and local nominal
     * obligation is visited once in this authentic context. TYPE deduplication
     * schedules shared subexpressions; conformance obligations are never facts
     * until the complete requirement queue succeeds. */
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        status = proof_nominal(proof,proof->context->domain,node);
        for (uint32_t a = 0; status == XR_XIR_OK && a < node->nominal.argument_count; ++a)
            status = proof_type_edge(proof,index,node->nominal.arguments[a]);
    } else if (node->kind == XR_XIR_TYPE_ATOMIC) {
        status=constraint_atomic(&proof->environment,node->element,XR_XIR_CONSTRAINT_ATOMIC_VALUE);
        if (status==XR_XIR_OK) status=proof_type_edge(proof,index,node->element);
    } else if (node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_ITERATOR) {
        uint32_t markers=XR_XIR_CONSTRAINT_ERROR |
            (node->kind==XR_XIR_TYPE_TASK ? XR_XIR_CONSTRAINT_SENDABLE : 0);
        status = constraint_markers(&proof->environment,node->result,markers,proof->budget,proof->read);
        if (status == XR_XIR_OK) status = proof_type_edge(proof,index,node->result);
        if (status == XR_XIR_OK && node->kind == XR_XIR_TYPE_TASK)
            status = constraint_markers(&proof->environment,node->element,XR_XIR_CONSTRAINT_SENDABLE|XR_XIR_CONSTRAINT_COPYABLE,
                proof->budget,proof->read);
        if (status == XR_XIR_OK) status = proof_type_edge(proof,index,node->element);
    } else if (xr_xir_type_kind_is_channel_endpoint(node->kind)) {
        status = constraint_markers(&proof->environment, node->element, XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_COPYABLE,
            proof->budget,proof->read);
        if (status == XR_XIR_OK) status = proof_type_edge(proof, index, node->element);
    } else if (node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET) {
        status = constraint_hashable(&proof->environment, node->element, proof->budget,proof->read);
        if (status == XR_XIR_OK) status = constraint_copies(&proof->environment, type, proof->budget);
        if (status == XR_XIR_OK) status = proof_type_edge(proof, index, node->element);
        if (status == XR_XIR_OK && node->kind == XR_XIR_TYPE_MAP)
            status = proof_type_edge(proof, index, node->result);
    } else if (node->kind == XR_XIR_TYPE_ARRAY) {
        status = constraint_copies(&proof->environment, type, proof->budget);
        if (status == XR_XIR_OK) status = proof_type_edge(proof, index, node->element);
    } else if (node->kind == XR_XIR_TYPE_FIXED_ARRAY || node->kind == XR_XIR_TYPE_CELL || node->kind == XR_XIR_TYPE_NULLABLE ||
               node->kind == XR_XIR_TYPE_SLICE || node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR ||
               node->kind == XR_XIR_TYPE_MUT_SLICE || node->kind == XR_XIR_TYPE_ITERATOR)
        status = proof_type_edge(proof,index,node->element);
    else if (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) {
        if (node->parameter_count && !node->parameters) return XR_XIR_BAD_STRUCTURE;
        if(node->kind==XR_XIR_TYPE_DATA_UNION && !xr_xir_data_union_shape(proof->environment.types,type))return XR_XIR_BAD_TYPE;
        if (node->kind == XR_XIR_TYPE_UNION)
            status=constraint_markers(&proof->environment,type,XR_XIR_CONSTRAINT_ERROR,proof->budget,proof->read);
        if (node->kind == XR_XIR_TYPE_CALLABLE) {
            status = constraint_markers(&proof->environment,node->element,XR_XIR_CONSTRAINT_ERROR,proof->budget,proof->read);
            if (status == XR_XIR_OK) status = proof_type_edge(proof,index,node->element);
            if (status == XR_XIR_OK) status = proof_type_edge(proof,index,node->result);
        }
        for (uint32_t a = 0; status == XR_XIR_OK && a < node->parameter_count; ++a)
            status = proof_type_edge(proof,index,node->parameters[a].type);
    } else return XR_XIR_BAD_TYPE;
    return status;
}
static XrXirStatus proof_match(ConstraintProof *proof, const ConstraintObligation *task,
    const XrXirInterfaceApplication *required, const XrXirInterfaceClosure *closure,
    const XrXirInterfaceApplication *fact) {

    if (required->declaration != fact->declaration || required->argument_count != fact->argument_count)
        return XR_XIR_BAD_TYPE;
    const XrXirTypes *from = task->requirement_types ? task->requirement_types : task->declaration_domain->types;
    const XrXirTypes *to = xr_xir_interface_closure_types(closure);
    for (uint32_t a = 0; a < fact->argument_count; ++a) {
        XirTypeMatchRead match = {from,to,task->arguments,task->argument_count,
            required->arguments[a],fact->arguments[a],proof->read,false};
        XrXirStatus status = from && to && from->nominals != to->nominals ?
            xir_type_match_read_identities(proof->budget,&match,proof->environment.control,&proof->nominal_work) :
            xir_type_match_read(proof->budget,&match);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus proof_concrete_closure(ConstraintProof *proof, const ConstraintObligation *task,
    const XrXirTypeNode *node, XrXirInterfaceClosure **output) {
    XrXirStatus allocation_status = XR_XIR_OK;
    const XrXirDeclarations *declarations = task->declaration_domain->declarations;
    const XrXirImplementationTable *table = declarations ? declarations->implementations : NULL;
    if (!table) return XR_XIR_BAD_TYPE;
    if (!table->count || !table->records) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_nominal_identity_match(task->declaration_domain->types,
        proof->environment.types,node->nominal.declaration,&proof->nominal_work,proof->environment.control);
    if (status != XR_XIR_OK) return status;
    uint32_t count = 0;
    for (uint32_t i = 0; i < table->count; ++i) {

        count += table->records[i].nominal_declaration == node->nominal.declaration;
    }
    if (!count) return XR_XIR_BAD_TYPE;
    uint64_t bytes = (uint64_t)count * sizeof(XrXirInterfaceApplication);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirInterfaceApplication *roots = xir_read_scratch_alloc(proof->budget,proof->read,(size_t)bytes,false,&allocation_status);
    if (!roots) {  return allocation_status; }
    uint32_t at = 0;
    for (uint32_t i = 0; i < table->count; ++i)
        if (table->records[i].nominal_declaration == node->nominal.declaration)
            roots[at++] = table->records[i].application;
    XrXirInterfaceClosureRequest request = {task->declaration_domain->types,proof->environment.types,
        roots,count,node->nominal.arguments,node->nominal.argument_count,proof->environment.parameter_count};
    status = xir_interface_closure_read_substitute(proof->budget, &request, output,proof->read);

    xir_read_scratch_release(proof->read,roots);
    if (status == XR_XIR_OK) status = proof_nominal(proof,task->declaration_domain,node);
    return status;
}
#include "xxir_constraint_rows.inc.c"
static XrXirStatus proof_requirement_task(ConstraintProof *proof, const ConstraintObligation *task) {
    if (!xr_xir_constraint_argument_shape(proof->environment.types,task->subject,proof->environment.parameter_count))
        return XR_XIR_BAD_TYPE;
    XrXirStatus status = xr_xir_compile_constraint_structure(proof->budget, task->requirement_types ? task->requirement_types : task->declaration_domain->types, task->requirement, task->argument_count);
    if (status != XR_XIR_OK) return status;
    uint32_t markers = task->requirement.markers;
    const uint32_t comparison = markers & (XR_XIR_CONSTRAINT_EQUAL | XR_XIR_CONSTRAINT_COMPARABLE);
    const XrXirTypeNode *compared = comparison ? xr_xir_type_node(proof->environment.types, task->subject) : NULL;
    if (compared && (compared->kind == XR_XIR_TYPE_NOMINAL || compared->kind == XR_XIR_TYPE_TUPLE ||
            (comparison == XR_XIR_CONSTRAINT_EQUAL &&
            (compared->kind == XR_XIR_TYPE_ARRAY || compared->kind == XR_XIR_TYPE_NULLABLE)))) {
        status = constraint_markers(&proof->environment, task->subject, comparison, proof->budget, proof->read);
        if (status == XR_XIR_BAD_TYPE)
            status = proof_comparison_rows(proof, task, comparison & XR_XIR_CONSTRAINT_COMPARABLE ?
                XR_XIR_CONSTRAINT_COMPARABLE : XR_XIR_CONSTRAINT_EQUAL);
        if (status != XR_XIR_OK) return status;
        markers &= ~comparison;
    }
    status = constraint_markers(&proof->environment,task->subject,markers,proof->budget,proof->read);
    if (status != XR_XIR_OK || !task->requirement.interface_count) return status;
    /* A type parameter has only the bounds that it declares. */
    const bool closed = !xr_xir_type_is_parameter(task->subject);
    uint32_t left = task->requirement.interface_count, function;
    for (uint32_t r = 0; closed && r < task->requirement.interface_count; ++r) {
        if (!requirement_by_rows(task, r, &function)) continue;
        status = proof_by_rows(proof, task, function);
        if (status != XR_XIR_OK) return status;
        --left;
    }
    if (!left) return XR_XIR_OK;
    if (task->subject==XR_XIR_I64 || task->subject==XR_XIR_STRING) {
        for (uint32_t r=0;r<task->requirement.interface_count;++r)
            if (!requirement_by_rows(task, r, &function) &&
                !xir_stringable_conformance(task->requirement_types ? task->requirement_types : task->declaration_domain->types,task->declaration_domain->declarations,
                task->requirement.interfaces[r],task->subject,&proof->stringable))
                return proof->stringable.status==XR_XIR_OK?XR_XIR_BAD_TYPE:proof->stringable.status;
        return XR_XIR_OK;
    }
    XrXirInterfaceClosure *closure = NULL;
    uint32_t id = (uint32_t)task->subject;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirConstraint *facts = constraint_fact(&proof->environment,id-XR_XIR_TYPE_PARAMETER_BASE);
        status = xr_xir_compile_constraint_structure(proof->budget, proof->environment.types, *facts, proof->environment.parameter_count);
        if (status == XR_XIR_OK) {
            XrXirInterfaceClosureRoots roots = {proof->environment.types ? proof->environment.types->interfaces : NULL,
                proof->environment.types,facts->interfaces,facts->interface_count,proof->environment.parameter_count};
            status = xir_interface_closure_read_build(proof->budget, &roots, &closure,proof->read);

        }
    } else {
        const XrXirTypeNode *node = xr_xir_type_node(proof->environment.types,task->subject);
        status = node && node->kind == XR_XIR_TYPE_NOMINAL ?
            proof_concrete_closure(proof,task,node,&closure) : XR_XIR_BAD_TYPE;
    }
    for (uint32_t r = 0; status == XR_XIR_OK && r < task->requirement.interface_count; ++r) {
        if (closed && requirement_by_rows(task, r, &function)) continue;
        bool matched = false;
        for (uint32_t a = 0; a < xr_xir_interface_closure_application_count(closure); ++a) {
            XrXirStatus match = proof_match(proof,task,&task->requirement.interfaces[r],closure,
                xr_xir_interface_closure_application(closure,a));
            if (match == XR_XIR_OK) { matched = true; break; }
            if (match != XR_XIR_BAD_TYPE) { status = match; break; }
        }
        if (status == XR_XIR_OK && !matched) status = XR_XIR_BAD_TYPE;
    }
    xr_xir_compile_interface_closure_free(closure);  return status;
}
static XrXirStatus proof_drain(ConstraintProof *proof, XrXirStatus status) {
    for (ConstraintObligation *task = proof->first; status == XR_XIR_OK && task; task = task->next) {

        status = task->type_use ? proof_type_task(proof,task->subject) : proof_requirement_task(proof,task);
    }
    /* Only a completely drained FIFO can start another binder. Storage remains
     * owned until operation disposal; no pending obligation supplies a fact. */
    if (status == XR_XIR_OK) proof->first = proof->last = NULL;
    return status;
}
static XrXirStatus proof_run(ConstraintProof *proof, XrXirStatus status) {
    status = proof_drain(proof,status);
    proof_dispose(proof); return status;
}
static XrXirStatus proof_conformance_seed(ConstraintProof *proof) {
    const XirMetadataDomain *module = proof->context->domain;
    XrXirDeclarationContext owner = proof->context->owner;
    const XrXirImplementationTable *table = module && module->declarations ? module->declarations->implementations : NULL;
    const XrXirNominalTable *nominals = module && module->types ? module->types->nominals : NULL;
    const XrXirInterfaceTable *interfaces = module && module->types ? module->types->interfaces : NULL;
    if (!table || !table->records || owner.declaration >= table->count || !nominals || !nominals->declarations ||
        !interfaces || !interfaces->declarations) return XR_XIR_BAD_STRUCTURE;
    const XrXirImplementation *record = &table->records[owner.declaration];
    if (record->nominal_declaration >= nominals->count || !record->bindings || owner.member >= record->binding_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirImplementationBinding *binding = &record->bindings[owner.member];
    if (binding->requirement.declaration >= interfaces->count || binding->function >= module->function_count ||
        !module->declarations->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *interface = &interfaces->declarations[binding->requirement.declaration];
    if (!interface->methods || binding->member >= interface->method_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceMethod *method = &interface->methods[binding->member];
    const XrXirNominalDeclaration *nominal = &nominals->declarations[record->nominal_declaration];
    if (nominal->parameter_count > 65536 || method->own_parameter_count > 65536-nominal->parameter_count ||
        (nominal->parameter_count && !nominal->constraints)) return XR_XIR_BAD_STRUCTURE;
    uint32_t count = nominal->parameter_count+method->own_parameter_count;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[binding->function];
    if (identity->nominal_owner != record->nominal_declaration+1 || identity->method_kind != XR_XIR_READ_METHOD ||
        identity->member_access != XR_XIR_MEMBER_PUBLIC || 
        (module->generics ? module->generics[binding->function].parameter_count : 0) != count) return XR_XIR_BAD_TYPE;
    XrXirInterfaceClosureRoots roots = {interfaces,module->types,&binding->requirement,1,nominal->parameter_count};
    XrXirStatus status = xir_interface_closure_read_build(proof->budget, &roots, &proof->seed_closure,proof->read);
    if (status != XR_XIR_OK) return status;
    const XrXirInterfaceRequirement *required = NULL;
    for (uint32_t r = 0; r < xr_xir_interface_closure_requirement_count(proof->seed_closure); ++r) {

        const XrXirInterfaceRequirement *candidate = xr_xir_interface_closure_requirement(proof->seed_closure,r);
        if (!candidate->application && candidate->origin_interface == binding->requirement.declaration &&
            candidate->member == binding->member) required = candidate;
    }
    if (!required) return XR_XIR_BAD_STRUCTURE;
    proof->seed_types = *xr_xir_interface_closure_types(proof->seed_closure);
    proof->seed_types.interfaces = interfaces;
    proof->environment = (XrXirConstraintEnvironment){.types=&proof->seed_types,.constraints=nominal->constraints,
        .parameter_count=count,.own_constraints=required->constraints,.parent_count=nominal->parameter_count,
        .domain=module,.owner=owner};
    return XR_XIR_OK;
}
static XrXirStatus proof_begin(ConstraintProof *proof, const XirMetadataProofContext *context, XrXirCompileContext *budget, XirConstraintScratch *scratch,XirReadScratch *read) {
    if (!context || !budget) return XR_XIR_BAD_STRUCTURE;
    *proof = (ConstraintProof){0}; proof->context = context; proof->budget = budget;proof->read=read;
    proof->nominal_work = budget->limits.instructions;
    proof->stringable=xir_stringable_read(NULL);
    proof->local.resources = budget->resources;
    proof->scratch = scratch ? scratch : &proof->local;
    proof->borrowed_scratch = scratch != NULL;
    if (proof->scratch->resources != budget->resources) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=context->owner.kind==XR_XIR_CONTEXT_CONFORMANCE_METHOD?
        proof_conformance_seed(proof):constraint_environment(context->domain,context->owner,&proof->environment);
    if(status==XR_XIR_OK) {
        proof->environment.hashable_goals=proof_hashable_goals;
        proof->environment.hashable_owner=proof;
    }
    return status;
}
static bool proof_result_binder(const XirMetadataArguments *use, uint32_t parameter) {
    return use->declaration.kind == XR_XIR_CONTEXT_FUNCTION && use->declaration_domain->generics &&
        xr_xir_binder_kind(&use->declaration_domain->generics[use->declaration.declaration],parameter) ==
            XR_XIR_BINDER_RESULT_VARIABLE;
}
static XrXirStatus proof_prepare_arguments(ConstraintProof *proof,
    const XirMetadataArguments *use, const XrXirConstraintEnvironment *formal) {
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t a = 0; status == XR_XIR_OK && a < use->argument_count; ++a) {
        bool result = proof_result_binder(use,a);
        const XrXirConstraint *fact = constraint_fact(formal,a);
        if (result && (fact->markers || fact->interface_count || fact->interfaces)) status = XR_XIR_BAD_TYPE;
        else if (result && use->arguments[a] == XR_XIR_UNIT) continue;
        else if (!constraint_native_unit(use->declaration_domain->types,use->declaration,a,use->argument_count,use->arguments[a]) &&
            !xr_xir_constraint_argument_shape(proof->environment.types,use->arguments[a],proof->environment.parameter_count))
            status = XR_XIR_BAD_TYPE;
        else {
            uint32_t borrowed=0;
            status=xr_xir_compile_view_type_flags(proof->budget,proof->environment.types,use->arguments[a],&borrowed);
            if (status==XR_XIR_OK && borrowed) status=XR_XIR_BAD_TYPE;
            if (status==XR_XIR_OK) status = proof_type(proof,use->arguments[a]);
        }
    }
    return status;
}
static XrXirStatus proof_selected_requirement(ConstraintProof *proof,
    const XirMetadataArguments *use, const XrXirConstraintEnvironment *formal, uint32_t parameter) {
    if (proof_result_binder(use,parameter)) return XR_XIR_OK;
    if (constraint_native_unit(use->declaration_domain->types,use->declaration,parameter,use->argument_count,use->arguments[parameter])) {
        const XrXirConstraint *fact=constraint_fact(formal,parameter);
        if (fact->markers || fact->interface_count || fact->interfaces) return XR_XIR_BAD_TYPE;
        return proof_type(proof,use->arguments[parameter]);
    }
    ConstraintObligation task = {0}; task.declaration_domain = use->declaration_domain;
    task.requirement = *constraint_fact(formal,parameter); task.arguments = use->arguments;
    task.argument_count = use->argument_count; task.subject = use->arguments[parameter];
    return proof_enqueue(proof,task);
}
static XrXirStatus proof_argument_selection(const XrXirCompileContext *compile_context,
    const XirMetadataProofContext *context, const XirMetadataArguments *use, uint32_t first, bool all, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus entry=xir_receive_poll(control);if (entry!=XR_XIR_OK) return entry;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    /* An empty whole-vector operation checks its formal shape but preserves the
     * old empty caller loop: no authentic seed, allocation or requirement run. */
    if (all && use && !use->argument_count) {
        XrXirConstraintEnvironment formal = {0};
        if (!use->declaration_domain || use->arguments) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = constraint_environment(use->declaration_domain,use->declaration,&formal);
        return status == XR_XIR_OK && formal.parameter_count ? XR_XIR_BAD_STRUCTURE : status;
    }
    ConstraintProof proof = {0};
    XrXirStatus status = proof_begin(&proof,context,budget,NULL,NULL);
    proof.stringable=xir_stringable_read(control);
    proof.environment.control=control;
    if (status==XR_XIR_OK) status=proof.stringable.status;
    if (status != XR_XIR_OK || !use || !use->declaration_domain)
        return proof_run(&proof,status == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : status);
    XrXirConstraintEnvironment formal = {0};
    status = constraint_environment(use->declaration_domain,use->declaration,&formal);
    if (status != XR_XIR_OK) return proof_run(&proof,status);
    if (use->argument_count != formal.parameter_count || first >= use->argument_count || !use->arguments)
        return proof_run(&proof,XR_XIR_BAD_STRUCTURE);
    status = proof_prepare_arguments(&proof,use,&formal);
    uint32_t end = all ? use->argument_count : first + 1;
    for (uint32_t a = first; status == XR_XIR_OK && a < end; ++a) {
        status = proof_selected_requirement(&proof,use,&formal,a);
        /* Keep the first TYPE roots + selected requirement FIFO unchanged. All
         * derived obligations finish before the next binder is even enqueued. */
        status = proof_drain(&proof,status);
    }
    return proof_run(&proof,status);
}
static XrXirStatus metadata_constraints_prove(const XrXirCompileContext *context,
    const XirMetadataProofContext *proof,const XirMetadataArguments *use,uint32_t parameter) {
    return proof_argument_selection(context,proof,use,parameter,false,NULL);
}
XR_FUNC XrXirStatus xir_metadata_constraint_arguments_prove(const XrXirCompileContext *compile_context,
    const XirMetadataProofContext *context, const XirMetadataArguments *use) {
    return proof_argument_selection(compile_context,context,use,0,true,NULL);
}
XR_FUNC XrXirStatus xir_metadata_type_use_verify_scratch(const XrXirCompileContext *compile_context,
    const XirMetadataProofContext *context, XrXirType type, XirConstraintScratch *scratch) {
    if (!xir_compile_context_valid(compile_context) || !scratch ||
        scratch->resources != compile_context->resources) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    ConstraintProof proof = {0}; XrXirStatus status = proof_begin(&proof,context,budget,scratch,NULL);
    if (status == XR_XIR_OK) status = proof_type(&proof,type);
    return proof_run(&proof,status);
}
static XrXirStatus metadata_type_use_verify(const XrXirCompileContext *compile_context,
    const XirMetadataProofContext *context, XrXirType type) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirConstraintScratch scratch = {compile_context->resources,NULL};
    XrXirStatus status = xir_metadata_type_use_verify_scratch(compile_context,context,type,&scratch);
    xr_xir_constraint_scratch_free(&scratch); return status;
}
static XrXirStatus metadata_type_storage_prove(const XrXirCompileContext *compile_context, const XirMetadataProofContext *context, XrXirType type) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    ConstraintProof proof = {0};
    XrXirStatus status = proof_begin(&proof,context,budget,NULL,NULL);
    if (status == XR_XIR_OK && (type == XR_XIR_NEVER || !xr_xir_constraint_argument_shape(proof.environment.types,type,
        proof.environment.parameter_count))) status = XR_XIR_BAD_TYPE;
    if (status == XR_XIR_OK) status = proof_type(&proof,type);
    return proof_run(&proof,status);
}
static XrXirStatus metadata_markers_run(const XrXirCompileContext *compile_context, const XirMetadataProofContext *context, XrXirType type, uint32_t markers,XirConstraintScratch *scratch,XirReadScratch *read,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus polled=xir_receive_poll(control);if(polled!=XR_XIR_OK)return polled;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    ConstraintProof proof = {0}; XrXirStatus status = proof_begin(&proof,context,budget,scratch,read);
    proof.environment.control=control;
    proof.stringable=xir_stringable_read(control);
    if(status==XR_XIR_OK)status=proof.stringable.status;
    if (status != XR_XIR_OK) return proof_run(&proof,status);
    if (type != XR_XIR_UNIT && !xr_xir_constraint_argument_shape(proof.environment.types,type,proof.environment.parameter_count))
        return proof_run(&proof,XR_XIR_BAD_TYPE);
    status = proof_type(&proof,type);
    if (status == XR_XIR_OK) status = constraint_markers(&proof.environment,type,markers,budget,proof.read);
    return proof_run(&proof,status);
}
XR_FUNC XrXirStatus xir_metadata_type_markers_prove(const XrXirCompileContext *context,
    const XirMetadataProofContext *proof,XrXirType type,uint32_t markers) {
    return metadata_markers_run(context,proof,type,markers,NULL,NULL,NULL);
}
XR_FUNC XrXirStatus xir_metadata_type_markers_read(const XrXirCompileContext *context,
    const XirMetadataProofContext *proof,XrXirType type,uint32_t markers,XirReadScratch *memory) {
    if(!xir_compile_context_valid(context) || !memory || memory->resources!=context->resources)
        return XR_XIR_BAD_STRUCTURE;
    XirConstraintScratch scratch={context->resources,NULL};
    XrXirStatus status=metadata_markers_run(context,proof,type,markers,&scratch,memory,NULL);
    constraint_scratch_free(&scratch,memory);return status;
}
XR_FUNC XrXirStatus xir_compile_enum_sendable_flags(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t *output,uint32_t count) {
    if (!xir_compile_context_valid(context) || count!=(types?types->count:0) ||
        (count && (!types->nodes || !output))) return XR_XIR_BAD_STRUCTURE;
    const XirMetadataDomain domain={.types=types};
    const XirMetadataProofContext proof={&domain,{XR_XIR_CONTEXT_CLOSED,0,0}};
    XirReadScratch memory={context->resources,NULL,0};
    XrXirStatus status=XR_XIR_OK;
    for (uint32_t i=0;i<count && status==XR_XIR_OK;++i) {
        output[i]=0;
        XrXirType type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i);
        if (!xr_xir_type_is_enum(types,type)) continue;
        for (;;) {
            status=xir_read_scratch_begin(context,&memory);
            if (status!=XR_XIR_OK) break;
            status=xir_metadata_type_markers_read(context,&proof,type,
                XR_XIR_CONSTRAINT_SENDABLE,&memory);
            if (status!=XR_XIR_BUDGET || !memory.required) break;
            status=xir_read_scratch_grow(context,&memory);
            if (status!=XR_XIR_OK) break;
        }
        if (status==XR_XIR_OK) output[i]=1;
        else if (status==XR_XIR_BAD_TYPE) status=XR_XIR_OK;
    }
    xir_read_scratch_free(&memory);
    return status;
}
static XrXirStatus metadata_interface_prove(const XrXirCompileContext *compile_context, const XirMetadataProofContext *context, const XirMetadataDomain *declaration_domain, XrXirType subject, XrXirInterfaceApplication application) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    ConstraintProof proof = {0}; XrXirStatus status = proof_begin(&proof,context,budget,NULL,NULL);
    if (status != XR_XIR_OK || !declaration_domain)
        return proof_run(&proof,status == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : status);
    uint32_t count = proof.environment.parameter_count;
    uint64_t bytes = (uint64_t)count * sizeof(XrXirType);
    if (bytes > SIZE_MAX) return proof_run(&proof,XR_XIR_BUDGET);

    XrXirType *arguments = count ? xir_compile_alloc(compile_context, (size_t)bytes, &allocation_status) : NULL;
    if (count && !arguments) {  return proof_run(&proof,allocation_status); }
    for (uint32_t a = 0; a < count; ++a) arguments[a] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + a);
    XrXirTypes actual = proof.environment.types ? *proof.environment.types : (XrXirTypes){0};
    actual.interfaces = declaration_domain->types ? declaration_domain->types->interfaces : NULL;
    ConstraintObligation task = {0}; task.declaration_domain = declaration_domain;
    task.requirement_types = &actual; task.requirement = (XrXirConstraint){0,&application,1};
    task.subject = subject; task.arguments = arguments; task.argument_count = count;
    status = proof_type(&proof,subject);
    for (uint32_t a = 0; status == XR_XIR_OK && a < application.argument_count; ++a) {
        if (!application.arguments) { status = XR_XIR_BAD_STRUCTURE; break; }
        status = proof_type(&proof,application.arguments[a]);
    }
    if (status == XR_XIR_OK) status = proof_enqueue(&proof,task);
    status = proof_run(&proof,status); xr_compile_resources_free(arguments);  return status;
}
static XrXirStatus metadata_application_use(const XirMetadataProofContext *context,
    XrXirInterfaceApplication app,XrXirCompileContext *budget) {
    for (uint32_t a=0;a<app.argument_count;++a) {
        XirMetadataArguments use={context->domain,{XR_XIR_CONTEXT_INTERFACE,app.declaration,0},
            app.arguments,app.argument_count};
        XrXirStatus status=metadata_constraints_prove(budget,context,&use,a);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_metadata_context_constraints_verify(const XrXirCompileContext *compile_context, const XirMetadataProofContext *context) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    XrXirConstraintEnvironment environment = {0};
    if (!context || !budget) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = constraint_environment(context->domain,context->owner,&environment);
    if (status != XR_XIR_OK) return status;
    for (uint32_t p = 0; p < environment.parameter_count; ++p) {
        XrXirConstraint constraint = *constraint_fact(&environment,p);
        status = xr_xir_compile_constraint_structure(budget, environment.types, constraint, environment.parameter_count);
        if (status != XR_XIR_OK) return status;
        if (!constraint.interface_count) continue;
        for (uint32_t a = 0; a < constraint.interface_count; ++a) {
            status = metadata_application_use(context,constraint.interfaces[a],budget);
            if (status != XR_XIR_OK) return status;
        }
        XrXirInterfaceClosure *closure = NULL;
        XrXirInterfaceClosureRoots roots = {environment.types ? environment.types->interfaces : NULL,
            environment.types,constraint.interfaces,constraint.interface_count,environment.parameter_count};
        status = xr_xir_compile_interface_closure_build(budget, &roots, &closure);
        xr_xir_compile_interface_closure_free(closure);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_constraints_prove_controlled(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,const XrXirConstraintUse *use,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    XirMetadataDomain declaration=xir_metadata_domain_from_module(use ? use->declaration_module : NULL);
    XirMetadataArguments arguments={use && use->declaration_module ? &declaration : NULL,
        use ? use->declaration : (XrXirDeclarationContext){0},
        use ? use->arguments : NULL,use ? use->argument_count : 0};
    return proof_argument_selection(compile_context,context ? &proof : NULL,
        use ? &arguments : NULL,use ? use->parameter : 0,false,control);
}

XR_FUNC XrXirStatus xr_xir_compile_constraints_prove(const XrXirCompileContext *context,
    const XrXirProofContext *proof,const XrXirConstraintUse *use) {
    return xir_compile_constraints_prove_controlled(context,proof,use,NULL);
}

XR_FUNC XrXirStatus xr_xir_compile_constraint_arguments_prove(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,const XirConstraintArguments *use) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    XirMetadataDomain declaration=xir_metadata_domain_from_module(use ? use->declaration_module : NULL);
    XirMetadataArguments arguments={use && use->declaration_module ? &declaration : NULL,
        use ? use->declaration : (XrXirDeclarationContext){0},
        use ? use->arguments : NULL,use ? use->argument_count : 0};
    return xir_metadata_constraint_arguments_prove(compile_context,context ? &proof : NULL,
        use ? &arguments : NULL);
}

XR_FUNC XrXirStatus xr_xir_compile_type_use_verify_scratch(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,XrXirType type,XirConstraintScratch *scratch) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    if (!scratch || scratch->resources!=compile_context->resources) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return xir_metadata_type_use_verify_scratch(compile_context,context ? &proof : NULL,type,scratch);
}

XR_FUNC XrXirStatus xr_xir_compile_type_use_verify(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,XrXirType type) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return metadata_type_use_verify(compile_context,context ? &proof : NULL,type);
}

XR_FUNC XrXirStatus xr_xir_compile_type_storage_prove(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,XrXirType type) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return metadata_type_storage_prove(compile_context,context ? &proof : NULL,type);
}

XR_FUNC XrXirStatus xir_compile_type_markers_prove_controlled(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,XrXirType type,uint32_t markers,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return metadata_markers_run(compile_context,context ? &proof : NULL,type,markers,NULL,NULL,control);
}
XR_FUNC XrXirStatus xr_xir_compile_type_markers_prove(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,XrXirType type,uint32_t markers) {
    return xir_compile_type_markers_prove_controlled(compile_context,context,type,markers,NULL);
}

XR_FUNC XrXirStatus xr_xir_compile_interface_prove(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context,const XrXirModule *declaration_module,
    XrXirType subject,XrXirInterfaceApplication application) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    XirMetadataDomain declaration=xir_metadata_domain_from_module(declaration_module);
    return metadata_interface_prove(compile_context,context ? &proof : NULL,
        declaration_module ? &declaration : NULL,subject,application);
}

XR_FUNC XrXirStatus xr_xir_compile_context_constraints_verify(const XrXirCompileContext *compile_context,
    const XrXirProofContext *context) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return xir_metadata_context_constraints_verify(compile_context,context ? &proof : NULL);
}

static XrXirStatus proof_application_use(const XrXirProofContext *context,
    XrXirInterfaceApplication app,XrXirCompileContext *budget) {
    XirMetadataDomain domain={0};
    XirMetadataProofContext proof=xir_metadata_context_from_raw(context,&domain);
    return metadata_application_use(context ? &proof : NULL,app,budget);
}
/* Keeps the first failure of a declaration pass and passes its status on. */
static XrXirStatus proof_site(XrXirConstraintSite *site, XrXirStatus status, XrXirDeclarationContext owner,
    XrXirConstraintSitePart part, uint32_t member, XrXirType type, uint32_t markers) {
    if (status != XR_XIR_OK && site && site->part == XR_XIR_SITE_NONE)
        *site = (XrXirConstraintSite){part,owner,member,type,markers};
    return status;
}
static XrXirStatus proof_nominal_declaration(const XrXirModule *module, uint32_t index, XrXirCompileContext *budget,
    XirConstraintScratch *scratch, XrXirConstraintSite *site) {
    XrXirProofContext context = {module,{XR_XIR_CONTEXT_NOMINAL,index,0}};
    const XrXirNominalDeclaration *d = &module->types->nominals->declarations[index];
    XrXirStatus status = xr_xir_compile_context_constraints_verify(budget, &context);
    if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_WHOLE,0,XR_XIR_UNIT,0);
    for (uint32_t f = 0; f < d->field_count; ++f) {
        XrXirType type = d->fields[f].type;
        status = d->kind == XR_XIR_NOMINAL_CLASS ? xr_xir_compile_type_storage_prove(budget, &context, type) :
            xr_xir_compile_type_use_verify_scratch(budget, &context, type, scratch);
        if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_FIELD,f,type,0);
        /* Each use of a weak reference says what it names, and proves that. */
        if (d->kind==XR_XIR_NOMINAL_CLASS && (d->flags & XR_XIR_NOMINAL_SENDABLE) &&
            !xir_prelude_class_declared(d, &xir_weak_class))
            status=xr_xir_compile_type_markers_prove(budget,&context,type,XR_XIR_CONSTRAINT_SENDABLE);
        if (status != XR_XIR_OK)
            return proof_site(site,status,context.owner,XR_XIR_SITE_FIELD,f,type,XR_XIR_CONSTRAINT_SENDABLE);
        /* A copy of the value would copy the field with it. */
        if (d->kind != XR_XIR_NOMINAL_CLASS && !(d->flags & XR_XIR_NOMINAL_MOVE_ONLY) &&
            xr_xir_type_move_only(module->types, type) != XR_XIR_UNIT)
            return proof_site(site,XR_XIR_BAD_TYPE,context.owner,XR_XIR_SITE_FIELD,f,type,XR_XIR_CONSTRAINT_COPYABLE);
    }
    return XR_XIR_OK;
}
static XrXirStatus proof_interface_declaration(const XrXirModule *module, uint32_t index, XrXirCompileContext *budget,
    XirConstraintScratch *scratch, XrXirConstraintSite *site) {
    XrXirProofContext context = {module,{XR_XIR_CONTEXT_INTERFACE,index,0}};
    const XrXirInterfaceDeclaration *d = &module->types->interfaces->declarations[index];
    XrXirStatus status = xr_xir_compile_context_constraints_verify(budget, &context);
    for (uint32_t p = 0; status == XR_XIR_OK && p < d->parent_count; ++p)
        status = proof_application_use(&context,d->parents[p],budget);
    for (uint32_t m = 0; status == XR_XIR_OK && m < d->method_count; ++m) {
        context.owner = (XrXirDeclarationContext){XR_XIR_CONTEXT_INTERFACE_METHOD,index,m};
        status = xr_xir_compile_context_constraints_verify(budget, &context);
        if (status != XR_XIR_OK) break;
        status = xr_xir_compile_type_use_verify_scratch(budget, &context, d->methods[m].signature, scratch);
        if (status != XR_XIR_OK)
            return proof_site(site,status,context.owner,XR_XIR_SITE_RESULT,m,d->methods[m].signature,0);
    }
    return status;
}
/* Static methods carry nominal binders without an implicit receiver type.
 * Prove the inherited requirements in the actual function environment; neither
 * the nominal declaration nor a matching binder index grants those facts. */
static XrXirStatus proof_static_owner(const XrXirProofContext *context, XrXirCompileContext *budget) {
    XrXirStatus allocation_status = XR_XIR_OK;
    const XrXirModule *module = context->module;
    if (!module->declarations || xir_effect_evidence_is_closed(module)) return XR_XIR_OK;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[context->owner.declaration];
    if (identity->method_kind != XR_XIR_STATIC_METHOD) return XR_XIR_OK;
    if (!module->types->nominals->declarations) return XR_XIR_OK;
    const XrXirNominalDeclaration *owner = &module->types->nominals->declarations[identity->nominal_owner-1];
    uint32_t count = owner->parameter_count;
    if (!count) return XR_XIR_OK;

    bool required = false;
    for (uint32_t a = 0; a < count; ++a)
        required |= owner->constraints[a].markers != 0 || owner->constraints[a].interface_count != 0;
    if (!required) return XR_XIR_OK;
    uint64_t bytes = (uint64_t)count*sizeof(XrXirType);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirType *arguments = xir_compile_alloc(budget, (size_t)bytes, &allocation_status);
    if (!arguments) {  return allocation_status; }
    for (uint32_t a = 0; a < count; ++a) arguments[a] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+a);
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t a = 0; status == XR_XIR_OK && a < count; ++a) {
        if (!owner->constraints[a].markers && !owner->constraints[a].interface_count) continue;
        XrXirConstraintUse use = {module,{XR_XIR_CONTEXT_NOMINAL,identity->nominal_owner-1,0},a,arguments,count};
        status = xr_xir_compile_constraints_prove(budget, context, &use);
    }
    xr_compile_resources_free(arguments);  return status;
}
typedef enum XirDeclarationProofStage {
    XIR_DECLARATION_VALUES,
    XIR_DECLARATION_COMPLETE
} XirDeclarationProofStage;
static XrXirStatus proof_function_declaration(const XrXirModule *module, uint32_t index, XrXirCompileContext *budget,
    XirConstraintScratch *scratch, XirDeclarationProofStage stage, XrXirConstraintSite *site) {
    XrXirProofContext context = {module,{XR_XIR_CONTEXT_FUNCTION,index,0}};
    const XrXirFunction *function = &module->functions[index];
    if (function->parameter_count && !function->parameters) return XR_XIR_BAD_STRUCTURE;
    if (stage==XIR_DECLARATION_COMPLETE && function->error_type==XR_XIR_UNIT)
        return proof_site(site,XR_XIR_BAD_TYPE,context.owner,XR_XIR_SITE_ERROR,0,XR_XIR_UNIT,0);
    XrXirStatus status = xr_xir_compile_method_signature_verify(budget, module, index);
    if (status == XR_XIR_OK) status = xr_xir_compile_context_constraints_verify(budget, &context);
    if (status == XR_XIR_OK) status = proof_static_owner(&context,budget);
    if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_WHOLE,0,XR_XIR_UNIT,0);
    for (uint32_t p = 0; p < function->parameter_count; ++p) {
        status = xr_xir_compile_type_use_verify_scratch(budget, &context, function->parameters[p], scratch);
        if (status != XR_XIR_OK)
            return proof_site(site,status,context.owner,XR_XIR_SITE_PARAMETER,p,function->parameters[p],0);
    }
    status = xr_xir_compile_type_use_verify_scratch(budget, &context, function->result, scratch);
    if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_RESULT,0,function->result,0);
    XrXirType error = function->error_type;
    if (error != XR_XIR_NEVER && error != XR_XIR_UNIT) {
        status = xr_xir_compile_type_use_verify_scratch(budget, &context, error, scratch);
        if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_ERROR,0,error,0);
    }
    if (error != XR_XIR_UNIT) {
        status = xr_xir_compile_type_markers_prove(budget, &context, error, XR_XIR_CONSTRAINT_ERROR);
        if (status != XR_XIR_OK)
            return proof_site(site,status,context.owner,XR_XIR_SITE_ERROR,0,error,XR_XIR_CONSTRAINT_ERROR);
    }
    const XrXirGeneric *g = module->generics ? &module->generics[index] : NULL;
    for (uint32_t a = 0; g && a < g->argument_count; ++a) {
        XrXirType argument = g->arguments[a];
        status = xr_xir_type_is_cell(module->types,argument) ? XR_XIR_BAD_TYPE : argument == XR_XIR_UNIT ?
            xr_xir_compile_result_unit_use(budget, module, index, a) :
            xr_xir_compile_type_use_verify_scratch(budget, &context, argument, scratch);
        if (status != XR_XIR_OK) return proof_site(site,status,context.owner,XR_XIR_SITE_GENERIC,a,argument,0);
    }
    return XR_XIR_OK;
}
/* One declaration operation owns bytes; each type-use query rebuilds facts. */
static XrXirStatus declaration_constraints_verify_scratch(XrXirCompileContext *budget,
    const XrXirModule *module, XirConstraintScratch *scratch, XirDeclarationProofStage stage, XrXirConstraintSite *site) {
    XrXirStatus status = XR_XIR_OK;
    const XrXirNominalTable *nominals = module->types ? module->types->nominals : NULL;
    const XrXirInterfaceTable *interfaces = module->types ? module->types->interfaces : NULL;
    for (uint32_t d = 0; status == XR_XIR_OK && nominals && nominals->declarations && d < nominals->count; ++d)
        status = proof_nominal_declaration(module,d,budget,scratch,site);
    for (uint32_t d = 0; status == XR_XIR_OK && interfaces && d < interfaces->count; ++d)
        status = proof_site(site,proof_interface_declaration(module,d,budget,scratch,site),
            (XrXirDeclarationContext){XR_XIR_CONTEXT_INTERFACE,d,0},XR_XIR_SITE_WHOLE,0,XR_XIR_UNIT,0);
    for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f)
        status = proof_function_declaration(module,f,budget,scratch,stage,site);
    XrXirProofContext closed = {module,{XR_XIR_CONTEXT_CLOSED,0,0}};
    for (uint32_t n = 0; status == XR_XIR_OK && module->types && n < module->types->count; ++n) {
        if (module->types->nodes[n].parameter_span || module->types->nodes[n].kind != XR_XIR_TYPE_NOMINAL) continue;
        XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+n);
        status = proof_site(site,xr_xir_compile_type_use_verify_scratch(budget, &closed, type, scratch),
            (XrXirDeclarationContext){XR_XIR_CONTEXT_CLOSED,n,0},XR_XIR_SITE_WHOLE,0,type,0);
    }
    return status;
}
XrXirStatus xr_xir_compile_declaration_constraints_verify(const XrXirCompileContext *compile_context, const XrXirModule *module,
    XrXirConstraintSite *site) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!module || !budget || (module->function_count && !module->functions)) return XR_XIR_BAD_STRUCTURE;
    XirConstraintScratch scratch = {budget->resources,NULL};
    XrXirStatus status = declaration_constraints_verify_scratch(budget,module,&scratch,XIR_DECLARATION_COMPLETE,site);
    xr_xir_constraint_scratch_free(&scratch); return status;
}
XrXirStatus xr_xir_compile_declaration_value_constraints_verify(const XrXirCompileContext *compile_context, const XrXirModule *module,
    XrXirConstraintSite *site) {
    if (!xir_compile_context_valid(compile_context) || !module ||
        (module->function_count && !module->functions)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext budget=*compile_context;
    XirConstraintScratch scratch={budget.resources,NULL};
    XrXirStatus status=declaration_constraints_verify_scratch(&budget,module,&scratch,XIR_DECLARATION_VALUES,site);
    xr_xir_constraint_scratch_free(&scratch);return status;
}
static XrXirStatus proof_slot(XrXirCompileContext *budget, const XrXirModule *module, uint32_t index,
    XirConstraintScratch *scratch, uint32_t *markers) {
    XrXirProofContext closed = {module,{XR_XIR_CONTEXT_CLOSED,0,0}};
    const XrXirDeclarations *declarations = module->declarations;
    const XrXirSlot *slot = &declarations->slots[index];
    *markers = 0;
    XrXirStatus status = xr_xir_compile_type_use_verify_scratch(budget, &closed, slot->type, scratch);
    /* Actual birth storage remains Instance-bound, including immutable
     * non-Sendable values. It cannot execute without published receiving;
     * ordinary library constants retain their cross-execution obligation. */
    if (status != XR_XIR_OK || slot->mutable || slot->module == declarations->root_module ||
        declarations->modules[slot->module].storage==XR_XIR_MODULE_BIRTH_STORAGE) return status;
    *markers = XR_XIR_CONSTRAINT_SENDABLE;
    return xr_xir_compile_type_markers_prove(budget, &closed, slot->type, XR_XIR_CONSTRAINT_SENDABLE);
}
XrXirStatus xr_xir_compile_module_constraints_verify(const XrXirCompileContext *compile_context, const XrXirModule *module) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!module || !budget || (module->function_count && !module->functions)) return XR_XIR_BAD_STRUCTURE;
    XirConstraintScratch scratch = {budget->resources,NULL};
    /* Every function has an error declaration, including a scalar-only module. */
    XrXirStatus status = declaration_constraints_verify_scratch(budget,module,&scratch,XIR_DECLARATION_COMPLETE,NULL);
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t markers = 0;
    for (uint32_t s = 0; status == XR_XIR_OK && declarations && s < declarations->slot_count; ++s)
        status = proof_slot(budget, module, s, &scratch, &markers);
    xr_xir_constraint_scratch_free(&scratch); return status;
}
XrXirStatus xr_xir_compile_slot_constraints_verify(const XrXirCompileContext *compile_context, const XrXirModule *module,
    uint32_t slot, uint32_t *markers) {
    if (!xir_compile_context_valid(compile_context) || !module || !markers || !module->declarations ||
        slot >= module->declarations->slot_count) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext budget = *compile_context;
    XirConstraintScratch scratch = {budget.resources,NULL};
    XrXirStatus status = proof_slot(&budget, module, slot, &scratch, markers);
    xr_xir_constraint_scratch_free(&scratch); return status;
}
