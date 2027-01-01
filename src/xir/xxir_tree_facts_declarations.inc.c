/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_declarations.inc.c - One declaration for each name that the program knows
 *
 * KEY CONCEPT:
 *   Modules with text come first, in the order of their definitions. Others add
 *   only what the text leads to, and a row can lead to the next one.
 */
static uint32_t facts_declare(SourceFacts *f, FactOrigin origin) {
    FactOrigin *row = facts_row(f, &f->origins, sizeof(*row));
    if (row) *row = origin;
    (void)facts_row(f, &f->declarations, sizeof(XrXirSourceDeclaration));
    (void)facts_row(f, &f->syntax, sizeof(XrXirSourceDeclarationSyntax));
    return facts_ok(f) ? f->origins.count : 0;
}
/* Whether a name can mean the definition. A name that is only passed on to
 * other modules is not one here, and the compiler keeps what it writes to
 * itself: whole modules, and values under names that nobody wrote. */
static bool facts_declares(const SourceFacts *f, const XrHirDefinition *row) {
    if (row->kind == XR_HIR_DEF_BINDING && !row->range.line) return false;
    if (row->module >= f->view->module_count || f->inputs[row->module].generated || row->kind == XR_HIR_DEF_MODULE)
        return false;
    return row->kind != XR_HIR_DEF_NATIVE && row->kind < XR_HIR_DEF_KIND_COUNT &&
        !(row->kind == XR_HIR_DEF_IMPORT && row->flags & XR_HIR_DEF_FORWARD) &&
        !(row->kind >= XR_HIR_DEF_BUILTIN_FUNCTION && row->kind <= XR_HIR_DEF_BUILTIN_NAMESPACE);
}
static uint32_t facts_intrinsic(SourceFacts *f, XrHirDefId definition) {
    const XrHirTextId name = facts_def(f, definition)->name;
    const XrCoreIntrinsicDesc *known = xr_core_intrinsic_by_source_name(facts_text(f, name), facts_text_length(f, name));
    return known ? facts_declare(f, (FactOrigin){.intrinsic = known}) : 0;
}
static uint32_t facts_builtin(SourceFacts *f, FactOrigin wanted);
static uint32_t facts_declaration(SourceFacts *f, XrHirDefId definition) {
    if (!definition || !facts_ok(f) || f->ids[definition]) return definition ? f->ids[definition] : 0;
    const XrHirDefinition *row = facts_def(f, definition);
    if (row->kind == XR_HIR_DEF_BUILTIN_FUNCTION && row->module == UINT32_MAX)
        return f->ids[definition] = facts_intrinsic(f, definition);
    const XrNativeTypeDeclaration *type = row->kind == XR_HIR_DEF_BUILTIN_TYPE && row->module == UINT32_MAX ?
        xr_native_declaration_by_name(facts_text(f, row->name)) : NULL;
    if (type) return f->ids[definition] = facts_builtin(f, (FactOrigin){.type = type});
    if (!facts_declares(f, row)) return 0;
    return f->ids[definition] = facts_declare(f, (FactOrigin){.definition = definition});
}
static void facts_declare_all(SourceFacts *f) {
    for (XrHirDefId d = 1; d <= f->view->definition_count && facts_ok(f); ++d)
        if (facts_has_text(f, facts_def(f, d)->module)) (void)facts_declaration(f, d);
}
/* A built-in type, one of its members, or what every enum value has. They are
 * few, so a search finds the row. */
static uint32_t facts_builtin(SourceFacts *f, FactOrigin wanted) {
    for (uint32_t id = 1; id <= f->origins.count; ++id) {
        const FactOrigin *row = FACT_AT(f, origins, FactOrigin, id);
        if (row->type == wanted.type && row->member == wanted.member && row->aspect == wanted.aspect &&
            row->definition == wanted.definition) return id;
    }
    return facts_declare(f, wanted);
}

/* ---- What a row says ---- */

static uint32_t facts_extra_module(SourceFacts *f, XrXirSourceQueryModule wanted) {
    for (uint32_t m = f->view->module_count; m < f->modules.count; ++m)
        if (!strcmp(FACT_AT(f, modules, XrXirSourceQueryModule, m + 1)->identity, wanted.identity)) return m;
    XrXirSourceQueryModule *row = facts_row(f, &f->modules, sizeof(*row));
    if (row) *row = wanted;
    return f->modules.count - 1;
}
static uint32_t facts_type_module(SourceFacts *f, const XrNativeTypeDeclaration *type) {
    return facts_extra_module(f, (XrXirSourceQueryModule){type->identity, type->source_path, type->source_fingerprint});
}
/* What the built-in name of a type without parameters stands for. */
static XrXirSourceType facts_scalar(const char *name) {
    static const XrXirType types[] = {XR_XIR_BOOL, XR_XIR_RUNE, XR_XIR_I8, XR_XIR_I16, XR_XIR_I32, XR_XIR_I64,
        XR_XIR_U8, XR_XIR_U16, XR_XIR_U32, XR_XIR_U64, XR_XIR_F32, XR_XIR_F64, XR_XIR_STRING};
    for (size_t i = 0; i < XR_COUNTOF(types); ++i)
        if (!strcmp(xr_xir_type_scalar_name(types[i]), name)) return (XrXirSourceType){.type = types[i], .known = true};
    return (XrXirSourceType){0};
}
static void facts_fill_builtin(SourceFacts *f, uint32_t id, FactOrigin origin) {
    XrXirSourceDeclaration row = {.id = id, .name = origin.type ? origin.type->name : NULL};
    XrXirSourceDeclarationSyntax fact = {.role = XR_XIR_SOURCE_SYNTAX_NAME};
    if (origin.intrinsic) {
        row.kind = XR_XIR_SOURCE_INTRINSIC;
        row.name = origin.intrinsic->source_name;
        row.native_identity = origin.intrinsic->id;
        row.range.module = facts_extra_module(f, (XrXirSourceQueryModule){.identity = "xray-core:prelude"});
        row.exported = true;
        row.parameter_names = xr_core_intrinsic_parameter_names(origin.intrinsic->id, &row.parameter_count);
        row.parameters = facts_take(f, row.parameter_count, sizeof(XrXirSourceType));
        row.parameter_modes = facts_take(f, row.parameter_count, sizeof(uint32_t));
        fact.role = XR_XIR_SOURCE_SYNTAX_NONE;
    } else if (origin.aspect) {
        row.kind = XR_XIR_SOURCE_INTRINSIC;
        row.name = origin.aspect;
        row.parent = facts_declaration(f, origin.definition);
        row.type = (XrXirSourceType){.type = strcmp(origin.aspect, "ordinal") ? XR_XIR_STRING : XR_XIR_I64, .known = true};
        row.signature = !strcmp(origin.aspect, "ordinal") ? ": i64" : !strcmp(origin.aspect, "name") ? ": string" : "() -> string";
        row.range.module = facts_def(f, origin.definition)->module;
        fact.role = XR_XIR_SOURCE_SYNTAX_NONE;
    } else {
        const uint32_t module = facts_type_module(f, origin.type);
        const XrNativeMemberDeclaration *member = origin.member;
        row.kind = member ? XR_XIR_SOURCE_MEMBER : XR_XIR_SOURCE_TYPE;
        row.native_identity = member ? member->id : origin.type->id;
        row.range = facts_name_at(module, member ? member->line : origin.type->line,
            member ? member->column : origin.type->column, (uint32_t)strlen(member ? member->name : origin.type->name));
        if (member) {
            row.name = member->name; /* owned: the static table of native types */
            row.signature = member->signature;
            row.parent = facts_builtin(f, (FactOrigin){.type = origin.type});
            row.parameter_count = member->parameter_count;
            row.parameters = facts_take(f, member->parameter_count, sizeof(XrXirSourceType));
            const char **names = facts_take(f, member->parameter_count, sizeof(*names));
            uint32_t *modes = facts_take(f, member->parameter_count, sizeof(*modes));
            for (uint32_t p = 0; names && modes && p < member->parameter_count; ++p) {
                names[p] = member->parameters[p].name;
                modes[p] = member->parameters[p].taken ? XR_PARAM_MOVE : XR_PARAM_READ;
            }
            row.parameter_names = names;
            row.parameter_modes = modes;
            row.mutable = member->receiver == XR_NATIVE_RECEIVER_REF;
            fact.role = XR_XIR_SOURCE_SYNTAX_NONE;
            fact.flags = member->is_static ? XR_XIR_SOURCE_SYNTAX_STATIC : 0;
        } else {
            row.type = facts_scalar(origin.type->name);
            row.generic_parameter_count = fact.type_parameter_count = origin.type->parameter_count;
            fact.type_parameters = origin.type->parameter_names;
            row.generic_constraints = facts_take(f, row.generic_parameter_count, sizeof(*row.generic_constraints));
        }
        fact.name = row.range;
    }
    if (!facts_ok(f)) return;
    *FACT_AT(f, declarations, XrXirSourceDeclaration, id) = row;
    *FACT_AT(f, syntax, XrXirSourceDeclarationSyntax, id) = fact;
}

static XrXirSourceDeclarationKind facts_kind(const SourceFacts *f, const XrHirDefinition *row) {
    switch ((XrHirDefKind)row->kind) {
    case XR_HIR_DEF_IMPORT: return XR_XIR_SOURCE_IMPORT; /* the import statement tells it from a module */
    case XR_HIR_DEF_FUNCTION: case XR_HIR_DEF_CONSTRUCTOR: return XR_XIR_SOURCE_FUNCTION;
    case XR_HIR_DEF_METHOD:
        return facts_def(f, row->parent)->kind == XR_HIR_DEF_INTERFACE ? XR_XIR_SOURCE_MEMBER : XR_XIR_SOURCE_FUNCTION;
    case XR_HIR_DEF_FIELD: case XR_HIR_DEF_VARIANT: return XR_XIR_SOURCE_MEMBER;
    case XR_HIR_DEF_TYPE_PARAMETER: return XR_XIR_SOURCE_TYPE_PARAMETER;
    case XR_HIR_DEF_PARAMETER: return XR_XIR_SOURCE_PARAMETER;
    /* A call of a constructor hands it no object. */
    case XR_HIR_DEF_RECEIVER:
        return facts_def(f, row->parent)->kind == XR_HIR_DEF_CONSTRUCTOR ? XR_XIR_SOURCE_BINDING : XR_XIR_SOURCE_PARAMETER;
    case XR_HIR_DEF_BINDING: return XR_XIR_SOURCE_BINDING;
    default: return XR_XIR_SOURCE_TYPE;
    }
}
static XrXirSourceSyntaxRole facts_role(const SourceFacts *f, XrHirDefId definition) {
    const uint32_t kind = facts_def(f, definition)->kind;
    if (!facts_has_text(f, facts_def(f, definition)->module)) return XR_XIR_SOURCE_SYNTAX_NONE;
    if (kind == XR_HIR_DEF_RECEIVER) return XR_XIR_SOURCE_SYNTAX_RECEIVER;
    if (kind == XR_HIR_DEF_METHOD || kind == XR_HIR_DEF_CONSTRUCTOR) return XR_XIR_SOURCE_SYNTAX_METHOD;
    if (facts_node(f, f->parents[facts_def(f, definition)->node])->kind == XR_HIR_NODE_CLOSURE) return XR_XIR_SOURCE_SYNTAX_CLOSURE;
    return facts_def(f, definition)->range.line ? XR_XIR_SOURCE_SYNTAX_NAME : XR_XIR_SOURCE_SYNTAX_NONE;
}

static void facts_fill_parameters(SourceFacts *f, XrHirDefId definition, XrXirSourceDeclaration *row) {
    const XrHirId node = facts_def(f, definition)->node;
    const XrHirDefId receiver = facts_signature(f, definition)->receiver;
    const bool text = facts_has_text(f, facts_def(f, definition)->module);
    const bool receives = receiver && facts_def(f, definition)->kind != XR_HIR_DEF_CONSTRUCTOR;
    const uint32_t written = facts_node(f, node)->kind == XR_HIR_NODE_FUNCTION ? facts_node(f, node)->count - 2 : 0;
    XrXirSourceType *types = facts_take(f, written + receives, sizeof(*types));
    const char **names = text ? NULL : facts_take(f, written + receives, sizeof(*names));
    uint32_t *modes = text ? NULL : facts_take(f, written + receives, sizeof(*modes));
    for (uint32_t p = 0; types && p < written + receives; ++p) {
        const XrHirDefId parameter = receives && !p ? receiver : facts_node(f, facts_child(f, node, p - receives + 2))->data;
        types[p] = facts_type(f, facts_def(f, parameter)->value, definition);
        if (names && modes) {
            names[p] = receives && !p ? NULL : facts_text(f, facts_def(f, parameter)->name);
            modes[p] = facts_def(f, parameter)->mode;
        }
        if (facts_def(f, parameter)->kind == XR_HIR_DEF_PARAMETER && facts_def(f, parameter)->flags & XR_HIR_DEF_REST)
            row->flags |= XR_XIR_SOURCE_DECL_REST;
    }
    row->parameters = types;
    row->parameter_count = written + receives;
    row->parameter_names = names;
    row->parameter_modes = modes;
}
static void facts_fill_callable(SourceFacts *f, XrHirDefId definition, XrXirSourceDeclaration *row) {
    const XrHirSignature *signature = facts_signature(f, definition);
    const XrXirTypeNode *closure = f->closures[definition] ?
        xr_xir_type_node(f->view->pool, xr_hir_type_of(f->closures[definition])) : NULL;
    XrHirTypeId result = signature->result ? f->view->types[signature->result - 1].type : xr_hir_type_id(XR_XIR_UNIT);
    XrHirTypeId error = signature->error;
    if (facts_def(f, definition)->kind == XR_HIR_DEF_CONSTRUCTOR)
        result = facts_def(f, facts_def(f, definition)->parent)->value;
    if (facts_role(f, definition) == XR_XIR_SOURCE_SYNTAX_CLOSURE) {
        result = closure ? xr_hir_type_id(closure->result) : 0;
        error = closure ? xr_hir_type_id(closure->element) : 0;
    }
    row->type = facts_type(f, result, definition);
    row->failure = facts_type(f, error, definition);
    facts_fill_parameters(f, definition, row);
}
static bool facts_mutable(const XrHirDefinition *row) {
    if (row->kind == XR_HIR_DEF_PARAMETER || row->kind == XR_HIR_DEF_RECEIVER) return row->mode != XR_PARAM_READ;
    return (row->kind == XR_HIR_DEF_BINDING || row->kind == XR_HIR_DEF_FIELD) && row->flags & XR_HIR_DEF_MUTABLE;
}
/* The names of all type parameters that the declaration sees, from the outermost in. */
static void facts_fill_type_parameters(SourceFacts *f, XrHirDefId definition, XrXirSourceDeclaration *row,
    XrXirSourceDeclarationSyntax *fact) {
    const uint32_t count = facts_seen_parameters(f, definition), own = facts_own_parameters(f, definition);
    if (!count) return;
    const char **names = facts_take(f, count, sizeof(*names));
    XrXirConstraint *constraints = facts_take(f, count, sizeof(*constraints));
    uint32_t end = count;
    bool named = true;
    for (XrHirDefId at = definition; names && constraints && at; at = facts_def(f, at)->parent) {
        const XrHirSignature *signature = facts_signature(f, at);
        end -= signature->type_parameter_count;
        for (uint32_t p = 0; p < signature->type_parameter_count; ++p) {
            const XrHirDefId parameter = signature->first_type_parameter + p;
            names[end + p] = facts_text(f, facts_def(f, parameter)->name);
            constraints[end + p] = facts_constraint(f, parameter);
            named &= names[end + p] != NULL;
        }
    }
    const XrHirDefId outer = facts_scope(f, facts_def(f, definition)->parent);
    row->generic_parent = count > own ? facts_declaration(f, outer) : 0;
    row->generic_parent_count = count - own;
    row->generic_parameter_count = count;
    row->generic_constraints = constraints;
    fact->type_parameters = named ? names : NULL;
    fact->type_parameter_count = named ? count : 0;
}
/* ---- Where declarations end ---- */

static XrXirSourceRange facts_extent(const SourceFacts *f, XrHirDefId definition) {
    const XrHirDefinition *row = facts_def(f, definition);
    const XrHirSpan *span = row->node ? &f->view->spans[row->node - 1] : NULL;
    const XrHirSpan *start = row->range.line ? &row->range : span;
    if (!span || !facts_has_text(f, row->module) || !span->end_line) return (XrXirSourceRange){.module = row->module};
    return (XrXirSourceRange){row->module, (int)start->line, (int)start->column, (int)span->end_line, (int)span->end_column};
}
static void facts_fill_definition(SourceFacts *f, uint32_t id, XrHirDefId definition) {
    const XrHirDefinition *d = facts_def(f, definition);
    XrXirSourceDeclaration row = {.id = id, .kind = facts_kind(f, d), .mutable = facts_mutable(d),
        .name = facts_text(f, d->name), .parent = facts_declaration(f, d->parent),
        .exported = !!(d->flags & XR_HIR_DEF_EXPORTED)};
    XrXirSourceDeclarationSyntax fact = {.role = facts_role(f, definition)};
    const uint32_t length = facts_text_length(f, d->name);
    /* The language also knows some types that the prelude is written with. */
    const XrNativeTypeDeclaration *native = facts_is_type(d->kind) && d->flags & XR_HIR_DEF_EXPORTED &&
        !f->inputs[d->module].row.path ? xr_native_declaration_by_name(row.name) : NULL;
    if (native) row.native_identity = native->id;
    if (d->kind == XR_HIR_DEF_IMPORT) row.target = facts_declaration(f, facts_meaning(f, definition));
    /* Nobody wrote the receiver down, and its method is where to look for it. */
    row.range = d->kind == XR_HIR_DEF_RECEIVER ? facts_extent(f, d->parent) :
        facts_name_at(d->module, d->range.line, d->range.column, length);
    if (fact.role == XR_XIR_SOURCE_SYNTAX_NAME || fact.role == XR_XIR_SOURCE_SYNTAX_METHOD) fact.name = row.range;
    if (facts_is_callable(d->kind)) facts_fill_callable(f, definition, &row);
    else row.type = facts_type(f, d->value, definition);
    if (facts_is_callable(d->kind) || facts_is_type(d->kind)) facts_fill_type_parameters(f, definition, &row, &fact);
    if (d->kind == XR_HIR_DEF_METHOD || d->kind == XR_HIR_DEF_CONSTRUCTOR)
        fact.flags |= d->flags & XR_HIR_DEF_STATIC ? XR_XIR_SOURCE_SYNTAX_STATIC : 0;
    if (facts_is_callable(d->kind) && d->flags & XR_HIR_DEF_UNSAFE) fact.flags |= XR_XIR_SOURCE_SYNTAX_UNSAFE;
    if (d->kind == XR_HIR_DEF_BINDING && !d->type && !d->whole && facts_node(f, d->node)->kind == XR_HIR_NODE_BIND &&
        facts_child(f, d->node, 0) && facts_node(f, facts_child(f, d->node, 0))->kind != XR_HIR_NODE_PROJECT)
        fact.flags |= XR_XIR_SOURCE_SYNTAX_INFERRED_BINDING;
    if (!facts_ok(f)) return;
    XrXirSourceDeclaration *output = FACT_AT(f, declarations, XrXirSourceDeclaration, id);
    /* What the statements said of the row before. */
    if (output->kind == XR_XIR_SOURCE_MODULE) row.kind = XR_XIR_SOURCE_MODULE;
    if (output->target) row.target = output->target;
    *output = row;
    *FACT_AT(f, syntax, XrXirSourceDeclarationSyntax, id) = fact;
}
/* Filling a row can add others behind it. */
static void facts_fill_declarations(SourceFacts *f) {
    for (uint32_t id = 1; id <= f->origins.count && facts_ok(f); ++id) {
        const FactOrigin origin = *FACT_AT(f, origins, FactOrigin, id);
        if (origin.definition && !origin.aspect) facts_fill_definition(f, id, origin.definition);
        else facts_fill_builtin(f, id, origin);
    }
}

static const XrXirSourceFunctionRange *facts_function_ranges(SourceFacts *f) {
    XrXirSourceFunctionRange *ranges =
        xr_xir_source_snapshot_allocate(f->snapshot, f->origins.count, sizeof(*ranges), &f->status);
    for (uint32_t id = 1; ranges && id <= f->origins.count; ++id) {
        const FactOrigin *origin = FACT_AT(f, origins, FactOrigin, id);
        if (origin->aspect || FACT_AT(f, declarations, XrXirSourceDeclaration, id)->kind != XR_XIR_SOURCE_FUNCTION) continue;
        ranges[id - 1].range = facts_extent(f, origin->definition);
        ranges[id - 1].known = ranges[id - 1].range.line > 0;
    }
    return ranges;
}
static const XrXirSourceTypeFact *facts_type_rows(SourceFacts *f) {
    static const uint8_t kinds[XR_HIR_DEF_KIND_COUNT] = {[XR_HIR_DEF_CLASS] = XR_XIR_SOURCE_TYPE_CLASS,
        [XR_HIR_DEF_STRUCT] = XR_XIR_SOURCE_TYPE_STRUCT, [XR_HIR_DEF_ENUM] = XR_XIR_SOURCE_TYPE_ENUM,
        [XR_HIR_DEF_INTERFACE] = XR_XIR_SOURCE_TYPE_INTERFACE};
    XrXirSourceTypeFact *facts = xr_xir_source_snapshot_allocate(f->snapshot, f->origins.count, sizeof(*facts), &f->status);
    for (uint32_t id = 1; facts && id <= f->origins.count; ++id) {
        const FactOrigin *origin = FACT_AT(f, origins, FactOrigin, id);
        const XrHirDefinition *row = facts_def(f, origin->aspect ? 0 : origin->definition);
        XrXirSourceTypeFact *fact = &facts[id - 1];
        fact->kind = kinds[row->kind];
        if (!fact->kind) continue;
        fact->table_index = row->kind == XR_HIR_DEF_INTERFACE ? f->interfaces[origin->definition] - 1 :
            row->nominal ? row->nominal - 1 : UINT32_MAX;
        fact->range = facts_extent(f, origin->definition);
        fact->range_known = fact->range.line > 0;
        if (!fact->range_known) fact->range = (XrXirSourceRange){0};
    }
    return facts;
}
