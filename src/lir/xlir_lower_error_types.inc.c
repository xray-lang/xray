/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_error_types.inc.c - Error descriptions and initializer bounds
 *
 * KEY CONCEPT:
 *   Error reports retain the metadata needed to describe each possible payload.
 */
/* The failure snapshot keeps scalars and Strings and formats any other field. */
static bool lower_error_field(const Lower *c,XrXirType type) {
    XrLirType lowered=lower_type(c,type);
    return lowered==XR_LIR_STRING || lir_pod_scalar(lowered)<XR_POD_SCALAR_COUNT;
}
static bool lower_error_class(const Lower *c,XrXirType type) {
    if (!xr_xir_type_is_class(c->source->types,type)) return false;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description = {0};
    if (xr_xir_compile_type_description(context,c->source->types,type,&description) != XR_XIR_OK ||
        !description.instance || description.instance->argument_count ||
        (!description.definition && !description.identity) ||
        (description.definition ? description.definition->native.native_id : description.identity->native.native_id))
        return false;
    for (uint32_t n=0; n<description.field_count; ++n) {
        XrXirFieldDescription field = {0};
        if (xr_xir_compile_description_field(context,&description,n,&field) != XR_XIR_OK || !field.resolved ||
            (!lower_error_field(c,field.type) && !lower_is_fieldless_nominal_enum(c,field.type))) return false;
    }
    return true;
}
static bool lower_error_nominal(const Lower *c,XrXirType type,XrXirTypeDescription *description) {
    return xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),c->source->types,type,
        description)==XR_XIR_OK && description->instance && (description->nominal_kind==XR_XIR_NOMINAL_STRUCT ||
            (description->nominal_kind==XR_XIR_NOMINAL_ENUM && description->variant_count));
}
static bool lower_error_member(const Lower *c,const XrXirTypeDescription *description,uint32_t n,XrXirType *type) {
    XrXirFieldDescription field={0};
    if (xr_xir_compile_description_field(xr_xir_compile_artifact_context(c->request->closed),description,n,&field)!=XR_XIR_OK ||
        !field.resolved || field.type==XR_XIR_UNIT) return false;
    *type=field.type;
    return true;
}
static bool lower_error_questions(Lower *c) {
    const size_t count=c->source->types ? c->source->types->count : 0;
    c->error_parts=lower_alloc(c,count+1,sizeof(*c->error_parts));
    return c->error_parts != NULL;
}
/* Whether the question at hand meets TYPE for the first time. */
static bool lower_error_first_seen(const Lower *c,XrXirType type) {
    if (!xr_xir_type_node(c->source->types,type)) return true;
    LowerErrorPart *part=&c->error_parts[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE+1];
    const bool first=part->question!=c->error_parts->question;
    part->question=c->error_parts->question;
    return first;
}
/* The Nth type that the values of a container or a tuple are made of, or
 * Never after the last one. */
static XrXirType lower_error_part(const Lower *c,XrXirType type,uint32_t n) {
    const XrXirTypes *types=c->source->types;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    switch (node ? node->kind : XR_XIR_TYPE_NOMINAL) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_NULLABLE: return n ? XR_XIR_NEVER : node->element;
    case XR_XIR_TYPE_SET: return n ? XR_XIR_NEVER : xr_xir_set_element(types,type);
    case XR_XIR_TYPE_MAP: return !n ? xr_xir_map_key(types,type) : n==1 ? xr_xir_map_element(types,type) : XR_XIR_NEVER;
    case XR_XIR_TYPE_TUPLE: return n<node->parameter_count ? node->parameters[n].type : XR_XIR_NEVER;
    default: return XR_XIR_NEVER;
    }
}
/* An error can hold what a report can show: scalars, Strings, plain objects,
 * and the containers, tuples, structs and enums made of such values. One
 * question looks at a type once, and a type inside itself adds nothing. */
static bool lower_error_value(const Lower *c,XrXirType type) {
    if (lower_error_field(c,type) || lower_error_class(c,type)) return true;
    if (!lower_error_first_seen(c,type)) return true;
    uint32_t parts=0;
    for (XrXirType part; (part=lower_error_part(c,type,parts))!=XR_XIR_NEVER; ++parts)
        if (!lower_error_value(c,part)) return false;
    if (parts) return true;
    const XrXirTypeNode *node=xr_xir_type_node(c->source->types,type);
    if (node && node->kind==XR_XIR_TYPE_UNION) {
        for (uint32_t p=0;p<node->parameter_count;++p)
            if (!lower_error_value(c,node->parameters[p].type)) return false;
        return true;
    }
    XrXirTypeDescription description={0};
    if (!lower_error_nominal(c,type,&description)) return false;
    for (uint32_t n=0;n<description.field_count;++n) {
        XrXirType field;
        if (!lower_error_member(c,&description,n,&field) || !lower_error_value(c,field)) return false;
    }
    return true;
}
static LowerErrorKind lower_error_enum_kind(const Lower *c,XrXirType type) {
    XrXirTypeDescription description={0};
    if (!lower_error_nominal(c,type,&description) || description.nominal_kind!=XR_XIR_NOMINAL_ENUM)
        return LOWER_ERROR_OTHER;
    LowerErrorKind kind=LOWER_ERROR_PLAIN;
    ++c->error_parts->question;
    (void)lower_error_first_seen(c,type);
    for (uint32_t n=0;n<description.field_count;++n) {
        XrXirType field;
        if (!lower_error_member(c,&description,n,&field)) return LOWER_ERROR_OTHER;
        if (lower_error_field(c,field)) continue;
        if (!lower_error_value(c,field)) return LOWER_ERROR_FIELD;
        kind=LOWER_ERROR_STRUCTURED;
    }
    return kind;
}
/* The enums inside an error keep their names, which a report shows. */
static bool lower_name_error_parts(Lower *c,XrXirType type) {
    uint32_t parts=0;
    for (XrXirType part; (part=lower_error_part(c,type,parts))!=XR_XIR_NEVER; ++parts)
        if (!lower_name_error_parts(c,part)) return false;
    if (parts) return true;
    if (lower_is_fieldless_nominal_enum(c,type)) return true;
    const XrXirTypeNode *node=xr_xir_type_node(c->source->types,type);
    XrXirTypeDescription description={0};
    if (node && node->kind==XR_XIR_TYPE_UNION) return lower_record_error_bound(c,type);
    if (!node || node->kind!=XR_XIR_TYPE_NOMINAL || !lower_error_nominal(c,type,&description)) return true;
    if (description.nominal_kind==XR_XIR_NOMINAL_ENUM) return lower_record_error_bound(c,type);
    LowerErrorPart *part=&c->error_parts[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE+1];
    if (part->named) return true;
    part->named=true;
    for (uint32_t n=0;n<description.field_count;++n) {
        XrXirType field;
        if (lower_error_member(c,&description,n,&field) && !lower_name_error_parts(c,field)) return false;
    }
    return true;
}

static bool lower_is_reportable_error_enum(const Lower *c,XrXirType type) {
    LowerErrorKind kind=lower_error_enum_kind(c,type);
    return kind==LOWER_ERROR_PLAIN || kind==LOWER_ERROR_STRUCTURED;
}

static bool lower_is_reportable_error(const Lower *c,XrXirType type) {
    return lower_is_reportable_error_enum(c,type) || lower_is_error_union(c,type);
}

static bool lower_is_fieldless_nominal_enum(const Lower *c,XrXirType type) {
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description={0};
    return xr_xir_compile_type_description(context,c->source->types,type,&description)==XR_XIR_OK &&
        description.nominal_kind==XR_XIR_NOMINAL_ENUM && description.instance &&
        !description.instance->argument_count && description.variant_count && !description.field_count;
}

/* One enum that can leave a module initializer by itself or in a union. */
static bool lower_initializer_error_member(Lower *c, XrXirType member) {
    if (!lower_is_reportable_error_enum(c, member))
        return lower_unsupported(c, "module initializer error boundary");
    return lower_record_error_bound(c, member) && lower_receive_type(c, member);
}
static bool lower_initializer_error_union(Lower *c, const XrXirType *escaping, uint32_t count, XrLirType *error) {
    if (!count) return true;
    for (uint32_t n = 0; n < count; ++n)
        if (escaping[n] == XR_XIR_ERROR) {
            *error = XR_LIR_ERASED_ERROR;
            for (uint32_t m = 0; m < count; ++m)
                if (!lower_erased_member(c, escaping[m]))
                    return lower_unsupported(c, "module initializer error boundary");
            return true;
        }
    XrXirErrorUnion types = {0};
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirStatus status = xr_xir_compile_error_union(context, c->source->types, escaping, count, &types);
    if (status != XR_XIR_OK) {
        if (status == XR_XIR_OUT_OF_MEMORY) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate module initializer error union");
            return false;
        }
        return lower_unsupported(c, "module initializer error boundary");
    }
    if (!types.count) {
        if (!lower_initializer_error_member(c, types.scalar)) return false;
        *error = lower_type(c, types.scalar);
        return true;
    }

    XrLirType *members = lower_alloc(c, types.count, sizeof(*members));
    bool good = members != NULL;
    for (uint32_t n = 0; n < types.count && good; ++n) {
        good = lower_initializer_error_member(c, types.members[n].type);
        if (good) members[n] = lower_type(c, types.members[n].type);
    }
    /* A propagated explicit error union can be narrower than this boundary.
     * Materialize its carrier so the existing widening rule compares exact members. */
    for (uint32_t n = 0; n < count && good; ++n) {
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, escaping[n]);
        if (node && node->kind == XR_XIR_TYPE_UNION)
            good = lower_record_error_bound(c, escaping[n]) && lower_receive_type(c, escaping[n]);
    }
    if (good) good = lower_build(c, xr_lir_error_union_type(c->module, members, types.count, error));
    xr_free(members);
    xr_compile_resources_free(types.members);
    return good;
}

static bool lower_initializer_bound(Lower *c, uint32_t function, XrLirType *error) {
    const XrXirFunction *f=&c->source->functions[function];
    /* Ordinary initializers need no worklist. Only actual THROW operations
     * can contribute an error to the effective startup ABI. */
    bool throws=false;
    for (uint32_t n=0;n<f->instruction_count && !throws;++n) throws=f->instructions[n].op==XR_XIR_THROW;
    if (!throws || !f->block_count) return true;
    c->function=function;
    if (!lower_optional_errors(c,f) || !lower_catch_errors(c,f)) return false;

    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *queue = lower_alloc(c, f->block_count, sizeof(*queue));
    XrXirType *escaping = lower_alloc(c, f->block_count, sizeof(*escaping));
    uint32_t count = 0;
    bool good = seen && queue && escaping;
    if (good) { seen[0]=1; queue[0]=0; }
    c->function=function;
    for (uint32_t read=0,write=1;good && read<write;++read) {
        uint32_t block=queue[read];
        c->block=block;
        c->instruction=UINT32_MAX;
        const XrXirInstruction *term=lower_term(c,f,block);
        if (!term) { good=false; break; }
        c->instruction=f->blocks[block].first + f->blocks[block].count - 1;
        if (term->op == XR_XIR_THROW) escaping[count++] = lower_error_operand(c, f, term->args[0]);
        for (uint32_t n=0;good && n<lower_edge_count(c,f,term);++n) {
            uint32_t next=term->targets[n];
            if (next>=f->block_count) {
                lower_error(c,XR_LIR_VERIFY_ERROR,"invalid Checked initializer branch");
                good=false;
            } else if (!seen[next]) {
                seen[next]=1;
                queue[write++]=next;
            }
        }
    }
    if (good) good = lower_initializer_error_union(c, escaping, count, error);
    xr_free(escaping);
    xr_free(seen);
    xr_free(queue);
    return good;
}

static bool lower_initializer_errors(Lower *c) {
    const XrXirDeclarations *d=c->source->declarations;
    for (uint32_t n=0;n<c->initialization_count;++n) {
        uint32_t owner=c->module_order[n];
        XrLirType error = XR_LIR_TYPE_INVALID;
        if (!lower_initializer_bound(c, d->modules[owner].initializer, &error)) return false;
        if (!error) continue;
        if (!c->initializer_errors)
            c->initializer_errors=lower_alloc(c,d->module_count,sizeof(*c->initializer_errors));
        if (!c->initializer_errors) return false;
        c->initializer_errors[owner]=error;
    }
    return true;
}

static bool lower_error_kind_record(Lower *c,XrXirType type,LowerErrorKind *kind) {
    uint32_t index=type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!c->error_types[index]) {
        c->error_types[index]=(uint8_t)lower_error_enum_kind(c,type);
        XrXirTypeDescription description={0};
        if (c->error_types[index]==LOWER_ERROR_STRUCTURED && lower_error_nominal(c,type,&description))
            for (uint32_t n=0;n<description.field_count;++n) {
                XrXirType field;
                if (lower_error_member(c,&description,n,&field) && !lower_name_error_parts(c,field)) return false;
            }
    }
    *kind=(LowerErrorKind)c->error_types[index];
    return true;
}
static bool lower_record_error_bound(Lower *c,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(c->source->types,type);
    if (!node || (node->kind != XR_XIR_TYPE_NOMINAL && node->kind != XR_XIR_TYPE_UNION)) return true;
    if (!c->error_types) c->error_types=lower_alloc(c,c->source->types->count,1);
    if (!c->error_types) return false;
    uint32_t index=type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    LowerErrorKind part;
    if (node->kind == XR_XIR_TYPE_NOMINAL) return lower_error_kind_record(c,type,&part);
    if (c->error_types[index]) return true;
    /* Each member is an error enum in its own right, so it keeps the
     * named identity that reports print. */
    LowerErrorKind kind=node->parameter_count >= 2 && node->parameters ? LOWER_ERROR_UNION : LOWER_ERROR_OTHER;
    for (uint32_t p=0; p<node->parameter_count && kind!=LOWER_ERROR_OTHER; ++p) {
        XrXirType member=node->parameters[p].type;
        const XrXirTypeNode *shape=xr_xir_type_node(c->source->types,member);
        part=LOWER_ERROR_OTHER;
        if (shape && shape->kind==XR_XIR_TYPE_NOMINAL && !lower_error_kind_record(c,member,&part)) return false;
        if (part!=LOWER_ERROR_PLAIN && part!=LOWER_ERROR_STRUCTURED)
            kind=part==LOWER_ERROR_FIELD ? LOWER_ERROR_FIELD : LOWER_ERROR_OTHER;
    }
    c->error_types[index]=(uint8_t)kind;
    return true;
}

static bool lower_error_types(Lower *c) {
    /* A function type can name an error that no function throws, and an
     * Iterator names the error of its generator. */
    for (uint32_t t = 0; c->source->types && t < c->source->types->count; ++t) {
        const XrXirTypeNode *node = &c->source->types->nodes[t];
        if ((node->kind == XR_XIR_TYPE_CALLABLE && !lower_record_error_bound(c, node->element)) ||
            (node->kind == XR_XIR_TYPE_ITERATOR && !lower_record_error_bound(c, node->result))) return false;
    }
    for (uint32_t f=0;f<c->source->function_count;++f) {
        const XrXirFunction *body = &c->source->functions[f];
        if (c->initializer_owner[f] == UINT32_MAX &&
            !lower_record_error_bound(c, body->error_type)) return false;
        for (uint32_t n = 0; n < body->instruction_count; ++n) {
            const XrXirInstruction *op = &body->instructions[n];
            XrXirTaskResultType outcome = {0};
            if (op->op == XR_XIR_ENUM_NEW && xr_xir_task_result_type_info(c->source->types, op->type, &outcome) &&
                !lower_record_error_bound(c, outcome.error)) return false;
            if (op->op == XR_XIR_SCOPE_BEGIN && !lower_record_error_bound(c, lower_task_error(c, op->type))) return false;
            /* A snapshot or a catch can name an enum that no callee declares.
             * Record both sides before interning any of them as structural sums. */
            if (op->op == XR_XIR_ERROR_IS && !lower_record_error_bound(c, (XrXirType)op->immediate)) return false;
            if ((op->op == XR_XIR_ERROR_ERASE || op->op == XR_XIR_THROW) &&
                !lower_record_error_bound(c, xr_xir_operand_type(body, op->args[0]))) return false;
        }
    }
    return true;
}
