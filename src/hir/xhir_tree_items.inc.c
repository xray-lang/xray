/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_items.inc.c - Declarations and modules
 *
 * KEY CONCEPT:
 *   Declaring gives a definition its name and members. Building fills in its
 *   written types, attributes and body once every name in reach is known.
 */

/* ---- Declaring ---- */

static XrHirDefId declare_binding(HirBuilder *b, const char *name, const AstNode *origin, XrHirSpan range,
    uint32_t flags) {
    /* A module-level name was declared before any body was built. */
    XrHirDefId found = xr_hir_tree_name_find(b->tree, b->module_def, text_of(b, name));
    if (origin && b->function == b->module_def && def_at(b, found)->flags & XR_HIR_DEF_AMBIGUOUS)
        for (XrHirDefId at = def_at(b, b->module_def)->first; at; at = def_at(b, at)->next)
            if (def_at(b, at)->origin == origin->node_id && def_at(b, at)->name == def_at(b, found)->name)
                found = at;
    const XrHirDefinition *row = def_at(b, found);
    if (found && origin && row->origin == origin->node_id && row->kind == XR_HIR_DEF_BINDING)
        return found;
    XrHirDefId definition = define(b, XR_HIR_DEF_BINDING, b->function, name, origin, range);
    def_at(b, definition)->flags = flags;
    bind_local(b, definition);
    return definition;
}

static void declare_member(HirBuilder *b, XrHirDefId owner, XrHirDefId member) {
    /* A setter shares the name of its getter. */
    XrHirDefId known = xr_hir_tree_name_find(b->tree, owner, def_at(b, member)->name);
    uint32_t accessors = XR_HIR_DEF_GETTER | XR_HIR_DEF_SETTER;
    if (known && (def_at(b, known)->flags & accessors) && (def_at(b, member)->flags & accessors) &&
        (def_at(b, known)->flags & accessors) != (def_at(b, member)->flags & accessors))
        return;
    declare_in(b, owner, member);
}

/* Keep the symbol for diagnostics. An operator belongs to this type but
 * does not introduce a name for field or method lookup. */
static void declare_operator(HirBuilder *b, XrHirDefId owner, XrHirDefId member, uint8_t code) {
    XrHirDefinition *row = def_at(b, member);
    row->flags = XR_HIR_DEF_STATIC | XR_HIR_DEF_NO_SUSPEND;
    row->operator_code = code;
    uint8_t comparison;
    switch (code) {
    case XR_HIR_EQUAL + 1: comparison = XR_HIR_HAS_EQUAL; break;
    case XR_HIR_LESS + 1: comparison = XR_HIR_HAS_LESS; break;
    case XR_HIR_ADD + 1: case XR_HIR_SUBTRACT + 1: case XR_HIR_MULTIPLY + 1:
    case XR_HIR_DIVIDE + 1: case XR_HIR_REMAINDER + 1: case XR_HIR_NEGATE + 1:
        if (!def_at(b, owner)->arithmetic) def_at(b, owner)->arithmetic = code;
        return;
    default: fail(b, XR_COMPILE_RESOURCE_BAD_ARGUMENT); return;
    }
    if (def_at(b, owner)->comparisons & comparison)
        row->operator_issue = XR_HIR_OPERATOR_DUPLICATE;
    def_at(b, owner)->comparisons |= comparison;
}

static void declare_methods(HirBuilder *b, XrHirDefId owner, AstNode *const *methods, int count) {
    for (int i = 0; i < count && healthy(b); ++i) {
        const AstNode *syntax = methods[i];
        if (!syntax)
            continue;
        bool body = syntax->type == AST_METHOD_DECL;
        const MethodDeclNode *method = &syntax->as.method_decl;
        const char *name = body ? method->name : syntax->as.interface_method.name;
        XrHirDefId member = define(b, body && method->is_constructor ? XR_HIR_DEF_CONSTRUCTOR : XR_HIR_DEF_METHOD,
            owner, name, syntax, name_span(syntax->line, syntax->column, name));
        if (body && method->operator_kind) {
            declare_operator(b, owner, member, (uint8_t)(operator_of((AstNodeType)method->operator_kind) + 1));
            continue;
        }
        if (body)
            def_at(b, member)->flags = (method->is_static ? XR_HIR_DEF_STATIC : 0u) |
                (method->is_private ? XR_HIR_DEF_PRIVATE : 0u) | (method->is_protected ? XR_HIR_DEF_PROTECTED : 0u) |
                (method->is_override ? XR_HIR_DEF_OVERRIDE : 0u) | (method->is_getter ? XR_HIR_DEF_GETTER : 0u) |
                (method->is_setter ? XR_HIR_DEF_SETTER : 0u) |
                (method->is_static_constructor ? XR_HIR_DEF_TYPE_INIT : 0u);
        declare_member(b, owner, member);
    }
}

static void declare_fields(HirBuilder *b, XrHirDefId owner, const ClassDeclNode *decl) {
    for (int i = 0; i < decl->field_count && healthy(b); ++i) {
        const AstNode *syntax = decl->fields[i];
        if (!syntax)
            continue;
        const FieldDeclNode *field = &syntax->as.field_decl;
        XrHirDefId member = define(b, XR_HIR_DEF_FIELD, owner, field->name, syntax,
            name_span(syntax->line, syntax->column, field->name));
        def_at(b, member)->flags = (field->is_private ? XR_HIR_DEF_PRIVATE : 0u) |
            (field->is_protected ? XR_HIR_DEF_PROTECTED : 0u) | (field->is_static ? XR_HIR_DEF_STATIC : 0u) |
            (field->is_const ? 0u : XR_HIR_DEF_MUTABLE) |
            (field->is_flexible ? XR_HIR_DEF_FLEXIBLE : 0u) |
            (field->is_unsafe ? XR_HIR_DEF_UNSAFE : 0u);
        declare_member(b, owner, member);
    }
}

static void declare_variants(HirBuilder *b, XrHirDefId owner, const EnumDeclNode *decl) {
    for (int i = 0; i < decl->member_count && healthy(b); ++i) {
        const AstNode *syntax = decl->members[i];
        if (!syntax)
            continue;
        const EnumMemberNode *variant = &syntax->as.enum_member;
        XrHirDefId member = define(b, XR_HIR_DEF_VARIANT, owner, variant->name, syntax,
            name_span(syntax->line, syntax->column, variant->name));
        declare_member(b, owner, member);
        for (int f = 0; f < variant->payload_count && healthy(b); ++f) {
            const char *name = variant->payload_names ? variant->payload_names[f] : NULL;
            XrNameSpan at = variant->payload_name_spans ? variant->payload_name_spans[f] : (XrNameSpan){0, 0};
            declare_member(b, member, define(b, XR_HIR_DEF_FIELD, member, name, syntax,
                name_span(at.line, at.column, name)));
        }
    }
}

static const char *item_name(const AstNode *syntax) {
    switch (syntax->type) {
    case AST_FUNCTION_DECL: case AST_FUNCTION_EXPR: return syntax->as.function_decl.name;
    case AST_CLASS_DECL: case AST_STRUCT_DECL: case AST_UNION_DECL: return syntax->as.class_decl.name;
    case AST_ENUM_DECL: return syntax->as.enum_decl.name;
    case AST_INTERFACE_DECL: return syntax->as.interface_decl.name;
    default: return syntax->as.type_alias.name;
    }
}

/* A definition and its members, not yet visible anywhere. */
static XrHirDefId declare_item(HirBuilder *b, const AstNode *syntax, XrHirDefId parent) {
    XrHirDefKind kind = XR_HIR_DEF_ALIAS;
    switch (syntax->type) {
    case AST_FUNCTION_DECL: case AST_FUNCTION_EXPR: kind = XR_HIR_DEF_FUNCTION; break;
    case AST_CLASS_DECL: kind = XR_HIR_DEF_CLASS; break;
    case AST_STRUCT_DECL: kind = XR_HIR_DEF_STRUCT; break;
    case AST_UNION_DECL: kind = XR_HIR_DEF_UNION; break;
    case AST_ENUM_DECL: kind = XR_HIR_DEF_ENUM; break;
    case AST_INTERFACE_DECL: kind = XR_HIR_DEF_INTERFACE; break;
    default: break;
    }
    const char *name = item_name(syntax);
    XrHirDefId definition = define(b, kind, parent, name, syntax, name_span(syntax->line, syntax->column, name));
    uint32_t flags = syntax->is_exported ? XR_HIR_DEF_EXPORTED : 0;
    const ClassDeclNode *decl = &syntax->as.class_decl;
    if (kind == XR_HIR_DEF_CLASS || kind == XR_HIR_DEF_STRUCT || kind == XR_HIR_DEF_UNION) {
        flags |= (decl->is_open ? XR_HIR_DEF_OPEN : 0u) | (decl->is_packed ? XR_HIR_DEF_PACKED : 0u) |
            (kind == XR_HIR_DEF_STRUCT && decl->is_move_only ? XR_HIR_DEF_MOVE_ONLY : 0u);
        declare_fields(b, definition, decl);
        declare_methods(b, definition, decl->methods, decl->method_count);
    } else if (kind == XR_HIR_DEF_ENUM) {
        flags |= syntax->as.enum_decl.is_move_only ? XR_HIR_DEF_MOVE_ONLY : 0u;
        declare_variants(b, definition, &syntax->as.enum_decl);
        declare_methods(b, definition, syntax->as.enum_decl.methods, syntax->as.enum_decl.method_count);
    } else if (kind == XR_HIR_DEF_INTERFACE) {
        declare_methods(b, definition, syntax->as.interface_decl.methods, syntax->as.interface_decl.method_count);
    }
    def_at(b, definition)->flags |= flags;
    return definition;
}

static void declare_pattern(HirBuilder *b, const AstNode *syntax, const XrDestructurePattern *pattern, uint32_t flags) {
    if (!pattern || pattern->type == PATTERN_SKIP)
        return;
    if (pattern->type != PATTERN_IDENTIFIER) {
        for (int i = 0; i < pattern->as.array.element_count && healthy(b); ++i)
            declare_pattern(b, syntax, pattern->as.array.elements[i], flags);
        return;
    }
    const char *name = pattern->as.identifier.name;
    XrHirDefId definition = define(b, XR_HIR_DEF_BINDING, b->module_def, name, syntax,
        name_span(pattern->line, pattern->column, name));
    def_at(b, definition)->flags = flags;
    declare_in(b, b->module_def, definition);
}

static void declare_imports(HirBuilder *b, const AstNode *syntax) {
    const ImportStmtNode *import = &syntax->as.import_stmt;
    int count = import->member_count ? import->member_count : 1;
    for (int i = 0; i < count && healthy(b); ++i) {
        const ImportMember *member = import->member_count ? &import->members[i] : NULL;
        const char *name = member ? (member->alias ? member->alias : member->name) : import->alias;
        XrNameSpan at = member ? (member->alias ? member->alias_span : member->name_span) :
            import->alias_span.line ? import->alias_span : import->module_name_span;
        XrHirDefId local = define(b, XR_HIR_DEF_IMPORT, b->module_def, name, syntax,
            name_span(at.line, at.column, name));
        if (member ? member->alias != NULL : import->alias_span.line > 0)
            def_at(b, local)->flags |= XR_HIR_DEF_RENAMED;
        declare_in(b, b->module_def, local);
    }
}

/* Forwarded names are public without being visible in this module. */
static void declare_exports(HirBuilder *b, const AstNode *syntax) {
    const ExportStmtNode *export = &syntax->as.export_stmt;
    for (int i = 0; i < export->reexport_count && healthy(b); ++i) {
        const ReexportMember *member = &export->reexport_members[i];
        XrHirDefId forward = define(b, XR_HIR_DEF_IMPORT, b->module_def,
            member->alias ? member->alias : member->name, syntax, (XrHirSpan){0});
        def_at(b, forward)->flags = XR_HIR_DEF_EXPORTED | XR_HIR_DEF_FORWARD |
            (member->alias ? XR_HIR_DEF_RENAMED : 0u);
        declare_in(b, b->module_def, forward);
    }
}

static void enter_module(HirBuilder *b, uint32_t module) {
    b->module = module;
    b->module_def = b->function = module_definition(b, module);
    b->receiver = b->alternatives = 0;
    b->loop = NULL;
}

static const ProgramNode *program_of(const HirBuilder *b, uint32_t module) {
    static const ProgramNode none = {0};
    const AstNode *program = b->input->modules[module].program;
    return program ? &program->as.program : &none;
}

static void declare_module(HirBuilder *b, uint32_t module) {
    enter_module(b, module);
    const ProgramNode *program = program_of(b, module);
    for (int i = 0; i < program->count && healthy(b); ++i) {
        const AstNode *syntax = program->statements[i];
        if (!syntax)
            continue;
        uint32_t flags = XR_HIR_DEF_MODULE_LEVEL | (syntax->is_exported ? XR_HIR_DEF_EXPORTED : 0u);
        switch (syntax->type) {
        case AST_FUNCTION_DECL: case AST_CLASS_DECL: case AST_STRUCT_DECL: case AST_UNION_DECL:
        case AST_ENUM_DECL: case AST_INTERFACE_DECL: case AST_TYPE_ALIAS:
            declare_in(b, b->module_def, declare_item(b, syntax, b->module_def));
            break;
        case AST_VAR_DECL: case AST_CONST_DECL: {
            const char *name = syntax->as.var_decl.name;
            XrHirDefId definition = define(b, XR_HIR_DEF_BINDING, b->module_def, name, syntax,
                name_span(syntax->line, syntax->column, name));
            def_at(b, definition)->flags = flags | (syntax->as.var_decl.is_const ? 0u : XR_HIR_DEF_MUTABLE) |
                (syntax->as.var_decl.borrows ? XR_HIR_DEF_BORROWED : 0u);
            declare_in(b, b->module_def, definition);
            break;
        }
        case AST_DESTRUCTURE_DECL:
            declare_pattern(b, syntax, syntax->as.destructure_decl.pattern,
                flags | (syntax->as.destructure_decl.is_const ? 0u : XR_HIR_DEF_MUTABLE));
            break;
        case AST_IMPORT_STMT: declare_imports(b, syntax); break;
        case AST_EXPORT_STMT: declare_exports(b, syntax); break;
        default: break;
        }
    }
}

/* ---- Imports and aliases ---- */

static XrHirDefId imported_module(HirBuilder *b, const char *specifier) {
    uint32_t target = UINT32_MAX;
    if (!specifier || !b->input->import ||
        !b->input->import(b->input->owner, b->module, specifier, &target))
        return 0;
    return module_definition(b, target);
}

static void link_module(HirBuilder *b, uint32_t module) {
    enter_module(b, module);
    XrHirDefId at = def_at(b, b->module_def)->first;
    const ProgramNode *program = program_of(b, module);
    for (int i = 0; i < program->count && healthy(b); ++i) {
        const AstNode *syntax = program->statements[i];
        bool import = syntax && syntax->type == AST_IMPORT_STMT;
        if (!syntax || (!import && syntax->type != AST_EXPORT_STMT))
            continue;
        const char *specifier = import ? syntax->as.import_stmt.module_name : syntax->as.export_stmt.from_path;
        XrHirDefId target = imported_module(b, specifier);
        if (!target)
            unresolved(b, 0, 0, XR_HIR_POISON_UNKNOWN_MODULE, text_of(b, specifier), span_of(syntax));
        while (at && def_at(b, at)->origin != syntax->node_id)
            at = def_at(b, at)->next;
        int members = import ? syntax->as.import_stmt.member_count : syntax->as.export_stmt.reexport_count;
        for (int m = 0; at && def_at(b, at)->origin == syntax->node_id; ++m, at = def_at(b, at)->next) {
            if (!members) {
                def_at(b, at)->target = target;
                continue;
            }
            const char *name = import ? syntax->as.import_stmt.members[m].name :
                syntax->as.export_stmt.reexport_members[m].name;
            XrHirTextId text = text_of(b, name);
            XrHirDefId found = !target ? 0 : b->input->modules[module].host ? find_in(b, target, text, false) :
                find_export(b, target, text, false);
            def_at(b, at)->target = found;
            if (target && !found) {
                const XrHirSpan range = def_at(b, at)->range;
                const XrNameSpan span = import ? syntax->as.import_stmt.members[m].name_span : (XrNameSpan){0};
                unresolved(b, 0, 0, XR_HIR_POISON_UNKNOWN_EXPORT, text, range);
                spell(b, target, text, false, import ? name_span(span.line, span.column, name) : range);
            }
        }
    }
}

/* An alias of a plain name stands for it, so `Alias.member` can be decided. */
static void link_aliases(HirBuilder *b, uint32_t module) {
    enter_module(b, module);
    const ProgramNode *program = program_of(b, module);
    for (int i = 0; i < program->count && healthy(b); ++i) {
        const AstNode *syntax = program->statements[i];
        if (!syntax || syntax->type != AST_TYPE_ALIAS)
            continue;
        XrHirDefId alias = find_in(b, b->module_def, text_of(b, syntax->as.type_alias.name), true);
        const XrTypeRef *type = syntax->as.type_alias.resolved_type;
        if (def_at(b, alias)->origin != syntax->node_id || !type ||
            (type->kind != XR_TREF_NAMED && type->kind != XR_TREF_GENERIC))
            continue;
        XrHirDefId target = find_type(b, type->name);
        if (target != alias)
            def_at(b, alias)->target = target;
    }
}

/* ---- Building ---- */

/* Gives the one-based row. */
static uint32_t attribute_row(HirBuilder *b, const XrAttribute *attribute) {
    XrHirTextId text = attribute ? text_of(b, attribute->str_arg) : 0;
    bool implements = attribute && attribute->kind == ATTR_BY_TYPE && text;
    XrHirSyntaxId types = implements ? type_list(b, attribute->types, attribute->type_count) : 0;
    XrHirDefId target = implements ? subject_of(b, find_name(b, text, false)) : 0;
    XrHirAttribute *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_ATTRIBUTES, 1);
    if (row && attribute)
        *row = (XrHirAttribute){attribute->kind, attribute->timeout > 0 ? (uint32_t)attribute->timeout : 0,
            attribute->flags, attribute->panic_code, text, types, target};
    return row ? row_count(b, XR_HIR_TABLE_ATTRIBUTES) : 0;
}

static void attribute_rows(HirBuilder *b, XrAttribute *const *attributes, int count, XrHirSignature *signature) {
    signature->first_attribute = row_count(b, XR_HIR_TABLE_ATTRIBUTES);
    for (int i = 0; i < count && healthy(b); ++i)
        (void)attribute_row(b, attributes ? attributes[i] : NULL);
    signature->attribute_count = count > 0 ? (uint32_t)count : 0;
}

static void type_attributes(HirBuilder *b, XrHirDefId owner, XrAttribute *const *attributes, int count,
                            XrHirSignature *signature) {
    attribute_rows(b, attributes, count, signature);
    for (int i = 0; attributes && i < count && healthy(b); ++i) {
        if (!attributes[i] || attributes[i]->kind != ATTR_DERIVE) continue;
        uint32_t flags = attributes[i]->flags;
        XrHirDefinition *row = def_at(b, owner);
        if ((flags & XR_DERIVE_JSON) && row->kind != XR_HIR_DEF_ENUM)
            row->flags |= XR_HIR_DEF_DERIVES_JSON;
        if (flags & XR_DERIVE_HASH) row->comparisons |= XR_HIR_DERIVES_HASH;
        if (flags & XR_DERIVE_EQ) row->comparisons |= XR_HIR_DERIVES_EQUAL;
        if (flags & XR_DERIVE_ORD) row->comparisons |= XR_HIR_DERIVES_LESS;
    }
}

static void origin_rows(HirBuilder *b, const AstBorrowOriginRef *origins, int count, XrHirSignature *signature) {
    signature->first_origin = row_count(b, XR_HIR_TABLE_ORIGINS);
    for (int i = 0; i < count && healthy(b); ++i) {
        XrHirTextId name = text_of(b, origins[i].name);
        XrHirBorrowOrigin *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_ORIGINS, 1);
        if (row)
            *row = (XrHirBorrowOrigin){origins[i].kind, name, (uint32_t)origins[i].line, (uint32_t)origins[i].column};
    }
    signature->origin_count = count > 0 ? (uint32_t)count : 0;
}

static void set_signature(HirBuilder *b, XrHirDefId definition, const XrHirSignature *signature) {
    XrHirSignature *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_SIGNATURES, 1);
    if (!row)
        return;
    *row = *signature;
    def_at(b, definition)->signature = row_count(b, XR_HIR_TABLE_SIGNATURES);
}

static void finish_binding(HirBuilder *b, const AstNode *syntax, XrHirDefId definition) {
    if (!syntax->as.var_decl.attr_count)
        return;
    XrHirSignature signature = {0};
    attribute_rows(b, syntax->as.var_decl.attributes, syntax->as.var_decl.attr_count, &signature);
    set_signature(b, definition, &signature);
}

/* Type parameters see each other in their constraints. */
static void type_parameters(HirBuilder *b, XrHirDefId owner, const AstNode *syntax, XrGenericParam *const *parameters,
    int count, XrHirSignature *signature) {
    XrHirDefId first = row_count(b, XR_HIR_TABLE_DEFINITIONS) + 1;
    signature->first_type_parameter = count > 0 ? first : 0;
    signature->type_parameter_count = count > 0 ? (uint32_t)count : 0;
    for (int i = 0; i < count && healthy(b); ++i) {
        const XrGenericParam *parameter = parameters ? parameters[i] : NULL;
        bind_local(b, define(b, XR_HIR_DEF_TYPE_PARAMETER, owner, parameter ? parameter->name : NULL, syntax,
            parameter ? name_span(parameter->at.line, parameter->at.column, parameter->name) : (XrHirSpan){0}));
    }
    for (int i = 0; i < count && healthy(b); ++i) {
        const XrGenericParam *parameter = parameters ? parameters[i] : NULL;
        XrHirSyntaxId constraints = parameter ? type_list(b, parameter->constraints, parameter->constraint_count) : 0;
        def_at(b, first + (uint32_t)i)->type = constraints;
    }
}

/* `where`-style requirements: a list of named rows, each holding its bounds. */
static XrHirSyntaxId condition_list(HirBuilder *b, XrGenericParam *const *conditions, int count) {
    if (count <= 0 || !conditions)
        return 0;
    XrHirSyntaxId list = open_type(b, XR_HIR_SYNTAX_LIST);
    uint32_t mark = children_begin(b);
    for (int i = 0; i < count && healthy(b); ++i) {
        XrHirSyntaxId named = open_type(b, XR_HIR_SYNTAX_NAMED);
        XrHirSpan at = name_span(conditions[i]->at.line, conditions[i]->at.column, conditions[i]->name);
        name_type(b, named, conditions[i]->name, at, at);
        if (named && healthy(b))
            type_at(b, named)->range = at;
        uint32_t inner = children_begin(b);
        for (int c = 0; c < conditions[i]->constraint_count && healthy(b); ++c)
            add_child(b, type_syntax(b, conditions[i]->constraints[c]));
        add_child(b, close_type(b, named, inner));
    }
    return close_type(b, list, mark);
}

typedef struct HirCallable {
    XrParamNode *const *parameters; int parameter_count;
    XrGenericParam *const *types; int type_count;
    XrGenericParam *const *conditions; int condition_count;
    XrAttribute *const *attributes; int attribute_count;
    const AstBorrowOriginRef *origins; int origin_count;
    XrBorrowOriginSyntaxState origin_syntax;
    const XrTypeRef *result;
    const XrThrowsClause *throws;
    const XrFunctionModifiers *modifiers;
    const AstNode *body;
    AstNode *const *base; int base_count;
    uint32_t flags, extern_flags;
    const char *extern_abi;
    bool receiver;
    XrParamMode receiver_mode;
    XrNameSpan receiver_at;
    const XrAttribute *native;
} HirCallable;

static HirCallable callable_of(const AstNode *syntax) {
    if (syntax->type == AST_METHOD_DECL) {
        const MethodDeclNode *m = &syntax->as.method_decl;
        return (HirCallable){.parameters = m->params, .parameter_count = m->param_count, .types = m->type_params,
            .type_count = m->type_param_count, .conditions = m->conditions, .condition_count = m->condition_count,
            .attributes = m->attributes, .attribute_count = m->attr_count, .origins = m->borrow_origins,
            .origin_count = m->borrow_origin_count, .origin_syntax = m->borrow_origin_syntax,
            .result = m->return_type, .throws = &m->throws_clause, .modifiers = m->modifiers, .body = m->body,
            .base = m->base_args, .base_count = m->base_arg_count,
            .receiver = !m->is_static && !m->is_static_constructor, .receiver_mode = m->receiver_mode,
            .receiver_at = m->receiver_mode_span};
    }
    if (syntax->type == AST_INTERFACE_METHOD) {
        const InterfaceMethodNode *m = &syntax->as.interface_method;
        return (HirCallable){.parameters = m->params, .parameter_count = m->param_count, .types = m->type_params,
            .type_count = m->type_param_count, .attributes = m->attributes, .attribute_count = m->attr_count,
            .origins = m->borrow_origins, .origin_count = m->borrow_origin_count,
            .origin_syntax = m->borrow_origin_syntax, .result = m->return_type, .throws = &m->throws_clause,
            .modifiers = m->modifiers, .receiver = true, .receiver_mode = m->receiver_mode,
            .receiver_at = m->receiver_mode_span};
    }
    const FunctionDeclNode *f = &syntax->as.function_decl;
    return (HirCallable){.parameters = f->params, .parameter_count = f->param_count, .types = f->type_params,
        .type_count = f->type_param_count, .attributes = f->attributes, .attribute_count = f->attr_count,
        .origins = f->borrow_origins, .origin_count = f->borrow_origin_count, .origin_syntax = f->borrow_origin_syntax,
        .result = f->return_type, .throws = &f->throws_clause, .modifiers = f->modifiers, .body = f->body,
        .flags = f->is_extern ? XR_HIR_DEF_EXTERN : 0u,
        .extern_flags = f->extern_flags, .extern_abi = f->extern_abi, .native = f->native};
}

/* The thread that a declaration asks its callers for. */
static uint32_t thread_flags(const HirCallable *callable) {
    if (xr_function_is_main(callable->modifiers) || callable->extern_flags & XR_EXTERN_MAIN ||
        (callable->native && callable->native->flags & XR_NATIVE_ENTRY_MAIN))
        return XR_HIR_DEF_MAIN;
    return xr_function_is_pinned(callable->modifiers) || callable->extern_flags & XR_EXTERN_PINNED ?
        XR_HIR_DEF_PINNED : 0u;
}

/* What a test runner calls. It can fail with an error that a library declares. */
static bool is_test(const HirCallable *callable) {
    for (int i = 0; i < callable->attribute_count; ++i) {
        const XrAttribute *attribute = callable->attributes ? callable->attributes[i] : NULL;
        if (attribute && attribute->kind >= ATTR_TEST && attribute->kind <= ATTR_AFTER_ALL)
            return true;
    }
    return false;
}

/* What the declaration itself forbids: to wait, or to allocate memory. The
 * operators never wait either, and a library function chosen by its type
 * arguments stands in for one of them. */
static uint32_t strict_flags(const HirCallable *callable) {
    uint32_t flags = 0;
    for (int i = 0; i < callable->attribute_count; ++i) {
        const XrAttribute *attribute = callable->attributes ? callable->attributes[i] : NULL;
        const uint32_t words = !attribute ? 0 : attribute->kind == ATTR_BY_TYPE ? XR_STRICT_SUSPEND :
            attribute->kind == ATTR_STRICT ? attribute->flags : 0;
        flags |= (words & XR_STRICT_SUSPEND ? XR_HIR_DEF_NO_SUSPEND : 0u) |
            (words & XR_STRICT_ALLOC ? XR_HIR_DEF_NO_ALLOC : 0u);
    }
    return flags;
}

/* A default sees the parameters before it and not the ones after. The node
 * stands at the written mode, and the definition at the name. */
static XrHirId build_parameter(HirBuilder *b, const AstNode *owner, const XrParamNode *parameter) {
    XrHirId node = open_hidden(b, XR_HIR_NODE_PARAMETER, owner);
    XrHirSpan at = name_span(parameter->line, parameter->column, parameter->name);
    if (healthy(b) && node)
        ((XrHirSpan *)b->tree->tables[XR_HIR_TABLE_SPANS].rows)[node - 1] =
            position_span(parameter->mode_span.line, parameter->mode_span.column);
    XrHirSyntaxId type = type_syntax(b, parameter->type);
    XrHirId initial = build(b, parameter->default_value), parts = 0;
    XrHirDefId definition = define(b, XR_HIR_DEF_PARAMETER, b->function, parameter->name, owner, at);
    XrHirDefinition *row = def_at(b, definition);
    row->mode = (uint8_t)parameter->passing_mode;
    row->flags = (parameter->is_rest ? XR_HIR_DEF_REST : 0u) | (initial ? XR_HIR_DEF_OPTIONAL : 0u);
    row->type = type;
    row->node = node;
    node_at(b, node)->data = definition;
    bind_local(b, definition);
    if (parameter->pattern) {
        parts = open_hidden(b, XR_HIR_NODE_DESTRUCTURE, owner);
        set_span(b, parts, (XrHirSpan){(uint32_t)parameter->pattern->line, (uint32_t)parameter->pattern->column,
            (uint32_t)parameter->pattern->end_line, (uint32_t)parameter->pattern->end_column});
        XrHirId whole = open_hidden(b, XR_HIR_NODE_REFERENCE, owner);
        node_at(b, whole)->data = definition;
        uint32_t mark = children_begin(b);
        add_child(b, whole);
        b->whole = whole;
        destructure_elements(b, parts, parameter->pattern, owner, true, 0);
        b->whole = 0;
        children_end(b, parts, mark);
    }
    return close_node(b, node, initial, parts, 0, 2);
}

static XrHirId build_base_call(HirBuilder *b, const AstNode *syntax, const HirCallable *callable) {
    if (callable->base_count <= 0)
        return 0;
    XrHirId node = open_hidden(b, XR_HIR_NODE_CALL, syntax), callee = open_hidden(b, XR_HIR_NODE_SUPER, syntax);
    HirArguments arguments = {callable->base, NULL, NULL, callable->base_count};
    return finish_call(b, node, callee, 0, &arguments);
}

static XrHirId build_function(HirBuilder *b, const AstNode *syntax, XrHirDefId definition) {
    const HirCallable callable = callable_of(syntax);
    XrHirId node = syntax->type == AST_FUNCTION_EXPR ? open_hidden(b, XR_HIR_NODE_FUNCTION, syntax) :
        open_node(b, XR_HIR_NODE_FUNCTION, syntax);
    node_at(b, node)->data = definition;
    XrHirDefinition *row = def_at(b, definition);
    row->node = node;
    row->flags |= callable.flags | (xr_function_is_unsafe(callable.modifiers) ? XR_HIR_DEF_UNSAFE : 0u) |
        (xr_function_is_suspend(callable.modifiers) ? XR_HIR_DEF_SUSPENDS : 0u) |
        strict_flags(&callable) | thread_flags(&callable);
    XrHirDefId outer_function = b->function, outer_receiver = b->receiver;
    HirLoop *outer_loop = b->loop;
    uint32_t outer_alternatives = b->alternatives, scope = scope_begin(b), mark = children_begin(b);
    XrHirSignature signature = {.origin_syntax = callable.origin_syntax,
        .throws_position = {position_span(callable.throws->line, 1).line,
            position_span(callable.throws->column, 1).line},
        .extern_flags = callable.extern_flags};
    type_parameters(b, definition, syntax, callable.types, callable.type_count, &signature);
    b->function = definition;
    b->loop = NULL;
    b->alternatives = 0;
    if (syntax->type == AST_METHOD_DECL || syntax->type == AST_INTERFACE_METHOD) {
        b->receiver = callable.receiver ?
            define(b, XR_HIR_DEF_RECEIVER, definition, "this", syntax,
                position_span(callable.receiver_at.line, callable.receiver_at.column)) : 0;
        def_at(b, b->receiver)->mode = (uint8_t)callable.receiver_mode;
    }
    add_child(b, 0);
    add_child(b, 0);
    for (int i = 0; i < callable.parameter_count && healthy(b); ++i)
        add_child(b, callable.parameters[i] ? build_parameter(b, syntax, callable.parameters[i]) : 0);
    signature.receiver = b->receiver && syntax->type != AST_FUNCTION_DECL && syntax->type != AST_FUNCTION_EXPR ?
        b->receiver : 0;
    signature.native = callable.native ? attribute_row(b, callable.native) : 0;
    signature.result = type_syntax(b, callable.result);
    signature.throws_type = type_syntax(b, callable.throws->type);
    signature.conditions = condition_list(b, callable.conditions, callable.condition_count);
    signature.extern_abi = text_of(b, callable.extern_abi);
    attribute_rows(b, callable.attributes, callable.attribute_count, &signature);
    if (is_test(&callable))
        (void)find_ambient(b, text_of(b, "TestFailure"), true);
    origin_rows(b, callable.origins, callable.origin_count, &signature);
    set_signature(b, definition, &signature);
    XrHirId base = build_base_call(b, syntax, &callable), body = build(b, callable.body);
    if (healthy(b)) {
        b->pending[mark] = body;
        b->pending[mark + 1] = base;
    }
    children_end(b, node, mark);
    scope_end(b, scope);
    b->function = outer_function;
    b->receiver = outer_receiver;
    b->loop = outer_loop;
    b->alternatives = outer_alternatives;
    return node;
}

/* Members were declared in the order they are built here. */
static XrHirDefId next_member(HirBuilder *b, XrHirDefId *at, const AstNode *syntax) {
    while (*at && def_at(b, *at)->origin != syntax->node_id)
        *at = def_at(b, *at)->next;
    return *at;
}

static XrHirId build_member_item(HirBuilder *b, const AstNode *syntax, XrHirDefId definition) {
    XrHirId node = open_node(b, XR_HIR_NODE_MEMBER, syntax);
    node_at(b, node)->data = definition;
    def_at(b, definition)->node = node;
    XrHirSyntaxId type = 0;
    XrHirId initial = 0;
    if (syntax->type == AST_FIELD_DECL) {
        type = type_syntax(b, syntax->as.field_decl.field_type);
        initial = build(b, syntax->as.field_decl.initializer);
    } else if (syntax->type == AST_ENUM_MEMBER) {
        const EnumMemberNode *variant = &syntax->as.enum_member;
        XrHirDefId field = def_at(b, definition)->first;
        for (int i = 0; i < variant->payload_count && healthy(b); ++i, field = def_at(b, field)->next) {
            XrHirSyntaxId payload = type_syntax(b, variant->payload_types ? variant->payload_types[i] : NULL);
            def_at(b, field)->type = payload;
        }
    }
    def_at(b, definition)->type = type;
    return close_node(b, node, initial, 0, 0, 1);
}

static void record_comparison(HirBuilder *b, XrHirDefId member, XrHirSignature *owner) {
    const uint8_t code = def_at(b, member)->operator_code;
    if (code == XR_HIR_EQUAL + 1 && !owner->comparisons.equal)
        owner->comparisons.equal = member;
    if (code == XR_HIR_LESS + 1 && !owner->comparisons.less)
        owner->comparisons.less = member;
}

static void build_members(HirBuilder *b, XrHirDefId *at, AstNode *const *members, int count, XrHirSignature *owner) {
    for (int i = 0; i < count && healthy(b); ++i) {
        const AstNode *syntax = members[i];
        if (!syntax)
            continue;
        XrHirDefId member = next_member(b, at, syntax);
        record_comparison(b, member, owner);
        bool callable = syntax->type == AST_METHOD_DECL || syntax->type == AST_INTERFACE_METHOD;
        add_child(b, callable ? build_function(b, syntax, member) : build_member_item(b, syntax, member));
        *at = def_at(b, member)->next;
    }
}

static XrHirSyntaxId base_type(HirBuilder *b, const ClassDeclNode *decl, const AstNode *syntax) {
    if (!decl->super_name)
        return 0;
    XrHirSyntaxId type = open_type(b, XR_HIR_SYNTAX_NAMED);
    XrHirTextId name = text_of(b, decl->super_name);
    XrHirDefId owner = decl->super_module ? subject_of(b, find_name(b, text_of(b, decl->super_module), false)) : 0;
    XrHirDefId target = decl->super_module ? find_export(b, owner, name, true) : find_name(b, name, true);
    set_type_name(b, type, decl->super_module, decl->super_name);
    if (healthy(b) && type) {
        XrHirTypeSyntax *base = type_at(b, type);
        base->line = (uint32_t)decl->super_span.line;
        base->column = (uint32_t)decl->super_span.column;
        base->range = name_span(decl->super_name_span.line, decl->super_name_span.column, decl->super_name);
        base->target = target;
        XrHirDefId parent = target ? subject_of(b, target) : 0;
        if (parent && def_at(b, parent)->kind == XR_HIR_DEF_CLASS)
            def_at(b, parent)->flags |= XR_HIR_DEF_HAS_CHILD;
        if (!target) {
            const XrNameSpan before = decl->super_span, at = decl->super_name_span;
            unresolved(b, 0, type, XR_HIR_POISON_UNKNOWN_NAME, name, span_of(syntax));
            spell_type(b, text_of(b, decl->super_module), name_span(before.line, before.column, decl->super_module),
                text_of(b, decl->super_name), name_span(at.line, at.column, decl->super_name), true);
        }
    }
    return type;
}

/* A written order is available only where equality is also available.
 * Keep that conjunction on the method so direct calls, generated comparison
 * functions and exported declarations use the same requirements. */
static void order_conditions(HirBuilder *b, const XrHirSignature *owner) {
    if (!healthy(b) || !owner->comparisons.equal || !owner->comparisons.less) return;
    const uint32_t equal = def_at(b, owner->comparisons.equal)->signature;
    const uint32_t less = def_at(b, owner->comparisons.less)->signature;
    if (!equal || !less) return;
    XrHirSignature *rows = b->tree->tables[XR_HIR_TABLE_SIGNATURES].rows;
    const XrHirSyntaxId extra = rows[equal - 1].conditions;
    if (!extra) return;
    const XrHirSyntaxId existing = rows[less - 1].conditions;
    if (!existing) {
        rows[less - 1].conditions = extra;
        return;
    }
    const XrHirTypeSyntax left = *type_at(b, existing), right = *type_at(b, extra);
    const uint32_t mark = children_begin(b);
    const uint32_t *links = b->tree->tables[XR_HIR_TABLE_LINKS].rows;
    for (uint32_t i = 0; i < left.count && healthy(b); ++i) add_child(b, links[left.first + i]);
    for (uint32_t i = 0; i < right.count && healthy(b); ++i) add_child(b, links[right.first + i]);
    close_type(b, existing, mark);
}

static XrHirId build_type_item(HirBuilder *b, const AstNode *syntax, XrHirDefId definition) {
    XrHirId node = open_node(b, XR_HIR_NODE_TYPE, syntax);
    node_at(b, node)->data = definition;
    def_at(b, definition)->node = node;
    XrHirDefId at = def_at(b, definition)->first;
    uint32_t scope = scope_begin(b), mark = children_begin(b);
    XrHirSignature signature = {0};
    if (syntax->type == AST_TYPE_ALIAS) {
        const TypeAliasNode *alias = &syntax->as.type_alias;
        type_parameters(b, definition, syntax, alias->type_params, alias->type_param_count, &signature);
        XrHirSyntaxId type = type_syntax(b, alias->resolved_type);
        def_at(b, definition)->type = type;
    } else if (syntax->type == AST_ENUM_DECL) {
        const EnumDeclNode *decl = &syntax->as.enum_decl;
        type_parameters(b, definition, syntax, decl->type_params, decl->type_param_count, &signature);
        signature.interfaces = type_list(b, decl->interfaces, decl->interface_count);
        type_attributes(b, definition, decl->attributes, decl->attr_count, &signature);
        build_members(b, &at, decl->members, decl->member_count, &signature);
        signature.leading = b->pending_count - mark;
        build_members(b, &at, decl->methods, decl->method_count, &signature);
    } else if (syntax->type == AST_INTERFACE_DECL) {
        const InterfaceDeclNode *decl = &syntax->as.interface_decl;
        type_parameters(b, definition, syntax, decl->type_params, decl->type_param_count, &signature);
        signature.interfaces = type_list(b, decl->extends, decl->extends_count);
        build_members(b, &at, decl->methods, decl->method_count, &signature);
    } else {
        const ClassDeclNode *decl = &syntax->as.class_decl;
        type_parameters(b, definition, syntax, decl->type_params, decl->type_param_count, &signature);
        signature.base = base_type(b, decl, syntax);
        b->base = signature.base ? type_at(b, signature.base)->target : 0;
        signature.interfaces = type_list(b, decl->interfaces, decl->interface_count);
        signature.alignment = decl->explicit_align;
        type_attributes(b, definition, decl->attributes, decl->attr_count, &signature);
        build_members(b, &at, decl->fields, decl->field_count, &signature);
        signature.leading = b->pending_count - mark;
        build_members(b, &at, decl->methods, decl->method_count, &signature);
    }
    b->base = 0;
    order_conditions(b, &signature);
    set_signature(b, definition, &signature);
    children_end(b, node, mark);
    scope_end(b, scope);
    return node;
}

static uint32_t add_import(HirBuilder *b, const char *specifier, XrHirImport row) {
    row.specifier = text_of(b, specifier);
    row.module = imported_module(b, specifier);
    XrHirImport *added = xr_hir_tree_append(b->tree, XR_HIR_TABLE_IMPORTS, 1);
    if (added)
        *added = row;
    return row_count(b, XR_HIR_TABLE_IMPORTS);
}

static uint32_t import_row(HirBuilder *b, const ImportStmtNode *import, XrHirDefId definition) {
    uint32_t first = row_count(b, XR_HIR_TABLE_MEMBERS) + 1;
    for (int i = 0; i < import->member_count && healthy(b); ++i)
        member_row(b, import->members[i].name, import->members[i].name_span);
    XrHirSpan end = position_span(import->specifier_end.line, import->specifier_end.column);
    return add_import(b, import->module_name, (XrHirImport){.end_line = end.line, .end_column = end.column,
        .first_definition = definition, .first_member = import->member_count ? first : 0,
        .member_count = (uint32_t)import->member_count});
}

static uint32_t export_row(HirBuilder *b, const ExportStmtNode *export, XrHirDefId definition) {
    uint32_t first = row_count(b, XR_HIR_TABLE_MEMBERS) + 1;
    for (int i = 0; i < export->reexport_count && healthy(b); ++i)
        member_row(b, export->reexport_members[i].name, (XrNameSpan){0, 0});
    return add_import(b, export->from_path, (XrHirImport){.first_definition = export->reexport_count ? definition : 0,
        .first_member = export->reexport_count ? first : 0, .member_count = (uint32_t)export->reexport_count,
        .whole = export->is_reexport_all});
}

/* `definition` is zero for a statement that declares nothing by itself, and
 * the first one of an import or export. */
static XrHirId build_item(HirBuilder *b, const AstNode *syntax, XrHirDefId definition) {
    switch (syntax->type) {
    case AST_FUNCTION_DECL: return build_function(b, syntax, definition);
    case AST_IMPORT_STMT: case AST_EXPORT_STMT: {
        bool import = syntax->type == AST_IMPORT_STMT;
        XrHirId node = open_node(b, import ? XR_HIR_NODE_IMPORT : XR_HIR_NODE_EXPORT, syntax);
        uint32_t row = import ? import_row(b, &syntax->as.import_stmt, definition) :
            export_row(b, &syntax->as.export_stmt, definition);
        node_at(b, node)->data = row;
        return node;
    }
    case AST_GLOBAL_ASM: {
        XrHirId node = open_node(b, XR_HIR_NODE_ASSEMBLY, syntax);
        XrHirTextId text = text_of(b, syntax->as.global_asm.text);
        node_at(b, node)->data = text;
        return node;
    }
    default: return build_type_item(b, syntax, definition);
    }
}

static void build_module(HirBuilder *b, uint32_t module) {
    enter_module(b, module);
    const ProgramNode *program = program_of(b, module);
    uint32_t first = row_count(b, XR_HIR_TABLE_NODES) + 1, first_type = row_count(b, XR_HIR_TABLE_TYPES) + 1;
    XrHirId root = open_node(b, XR_HIR_NODE_MODULE, b->input->modules[module].program);
    node_at(b, root)->data = b->module_def;
    if (program->entry_main.line) {
        node_at(b, root)->flags |= XR_HIR_FLAG_MAIN;
        set_span(b, root, (XrHirSpan){(uint32_t)program->entry_main.line, (uint32_t)program->entry_main.column, 0, 0});
    }
    def_at(b, b->module_def)->node = root;
    uint32_t mark = children_begin(b);
    XrHirDefId at = def_at(b, b->module_def)->first;
    for (int i = 0; i < program->count && healthy(b); ++i) {
        const AstNode *syntax = program->statements[i];
        if (!syntax)
            continue;
        bool declares = syntax->type == AST_FUNCTION_DECL || syntax->type == AST_CLASS_DECL ||
            syntax->type == AST_STRUCT_DECL || syntax->type == AST_UNION_DECL || syntax->type == AST_ENUM_DECL ||
            syntax->type == AST_INTERFACE_DECL || syntax->type == AST_TYPE_ALIAS ||
            syntax->type == AST_IMPORT_STMT || (syntax->type == AST_EXPORT_STMT && syntax->as.export_stmt.reexport_count);
        add_child(b, declares ? build_item(b, syntax, next_member(b, &at, syntax)) : build(b, syntax));
    }
    children_end(b, root, mark);
    XR_DCHECK(!healthy(b) || (!b->shadow_count && !b->pending_count && !b->depth), "a module leaves no open scope");
    if (healthy(b)) {
        XrHirModule *row = (XrHirModule *)b->tree->tables[XR_HIR_TABLE_MODULES].rows + module;
        row->root = root;
        row->first_node = first;
        row->node_count = row_count(b, XR_HIR_TABLE_NODES) + 1 - first;
        row->first_type = first_type;
        row->type_count = row_count(b, XR_HIR_TABLE_TYPES) + 1 - first_type;
    }
}

#include "xhir_tree_outline.inc.c"

/* Names of the language itself. A library module declares some of them again,
 * as it does others that are not here, and its declaration then counts. */
typedef struct HirAmbient {
    XrHirDefKind kind;
    const char *owner, *name;
    bool constraint; /* what a type parameter can ask for, and nothing else */
} HirAmbient;

static const HirAmbient ambient_names[] = {
#define XR_BUILTIN_PRELUDE_TYPE(name, arity) {XR_HIR_DEF_BUILTIN_TYPE, NULL, name, false},
#define XR_BUILTIN_TYPE(name, arity) {XR_HIR_DEF_BUILTIN_TYPE, NULL, name, false},
#define XR_BUILTIN_IFACE(name, arity) {XR_HIR_DEF_BUILTIN_TYPE, NULL, name, true},
#define XR_BUILTIN_PREDICATE(name, arity, identity) {XR_HIR_DEF_BUILTIN_TYPE, NULL, name, true},
#define XR_BUILTIN_PRELUDE_FUNCTION(name) {XR_HIR_DEF_BUILTIN_FUNCTION, NULL, name, false},
#include "../../stdlib/prelude/builtin_symbols.def"
#define XR_EXACT_SCALAR(id, name, native) {XR_HIR_DEF_BUILTIN_TYPE, NULL, name, false},
#include "../shared/xr_exact_scalar_registry.def"
#undef XR_EXACT_SCALAR
    {XR_HIR_DEF_BUILTIN_TYPE, NULL, "bool", false}, {XR_HIR_DEF_BUILTIN_TYPE, NULL, "rune", false},
    {XR_HIR_DEF_BUILTIN_TYPE, NULL, "string", false}, {XR_HIR_DEF_BUILTIN_TYPE, NULL, "Channel", false},
    {XR_HIR_DEF_BUILTIN_TYPE, NULL, "MutSlice", false}, {XR_HIR_DEF_BUILTIN_TYPE, NULL, "Never", false},
    {XR_HIR_DEF_BUILTIN_TYPE, NULL, "Sendable", true},
    {XR_HIR_DEF_BUILTIN_FUNCTION, NULL, "typeName", false}, {XR_HIR_DEF_BUILTIN_FUNCTION, NULL, "produce", false},
    {XR_HIR_DEF_BUILTIN_FUNCTION, NULL, "merge", false},
    {XR_HIR_DEF_BUILTIN_NAMESPACE, NULL, "JSON", false},
    {XR_HIR_DEF_BUILTIN_TYPE, "JSON", "PathError", false},
#define XR_BUILTIN_NAMESPACE_TYPE(owner, name, arity) {XR_HIR_DEF_BUILTIN_TYPE, owner, name, false},
#include "../../stdlib/prelude/builtin_symbols.def"
};

/* Exports the compiler supplies for a library module that does not write them. */
static const HirAmbient library_exports[] = {
    {XR_HIR_DEF_BUILTIN_TYPE, "sys", "Thread", false},
    {XR_HIR_DEF_NATIVE, "mem", "withSliceMut", false},
};

#define AMBIENT_COUNT(rows) (sizeof(rows) / sizeof(*(rows)))

static XrHirDefId declare_ambient(HirBuilder *b, XrHirDefKind kind, XrHirDefId owner, const char *name) {
    XrHirDefId definition = define(b, kind, owner, name, NULL, (XrHirSpan){0});
    declare_in(b, owner, definition);
    return definition;
}

static void declare_builtins(HirBuilder *b) {
    b->module = UINT32_MAX;
    for (size_t i = 0; i < xr_core_intrinsic_count(); ++i)
        (void)declare_ambient(b, XR_HIR_DEF_BUILTIN_FUNCTION, 0, xr_core_intrinsic_at(i)->source_name);
    for (size_t i = 0; i < AMBIENT_COUNT(ambient_names); ++i) {
        const HirAmbient *row = &ambient_names[i];
        XrHirDefId owner = row->owner ? xr_hir_tree_name_find(b->tree, 0, text_of(b, row->owner)) : 0;
        (void)declare_ambient(b, row->kind, owner, row->name);
    }
}

static bool is_library(const HirBuilder *b, uint32_t module, const char *name) {
    const char *library = b->input->modules[module].library;
    return library && !strcmp(library, name);
}

static void declare_library_exports(HirBuilder *b, uint32_t module) {
    enter_module(b, module);
    for (size_t i = 0; i < AMBIENT_COUNT(library_exports); ++i)
        if (is_library(b, module, library_exports[i].owner)) {
            XrHirDefId export = declare_ambient(b, library_exports[i].kind, b->module_def, library_exports[i].name);
            def_at(b, export)->flags |= XR_HIR_DEF_EXPORTED;
        }
}

/* Declare and link the modules that the owner has added. */
static void receive_modules(HirBuilder *b) {
    uint32_t first = row_count(b, XR_HIR_TABLE_MODULES), count = b->input->module_count;
    if (first >= count || !xr_hir_tree_append(b->tree, XR_HIR_TABLE_MODULES, count - first))
        return;
    for (uint32_t m = first; m < count && healthy(b); ++m) {
        b->module = m;
        XrHirDefId definition = define(b, XR_HIR_DEF_MODULE, 0, b->input->modules[m].name, NULL, (XrHirSpan){0});
        ((XrHirModule *)b->tree->tables[XR_HIR_TABLE_MODULES].rows)[m].definition = definition;
    }
    for (uint32_t m = first; m < count && healthy(b); ++m) {
        declare_module(b, m);
        if (b->input->modules[m].outline)
            declare_outline(b, b->input->modules[m].outline);
        declare_library_exports(b, m);
    }
    for (uint32_t m = first; m < count && healthy(b); ++m)
        link_module(b, m);
    for (uint32_t m = first; m < count && healthy(b); ++m)
        link_aliases(b, m);
    for (uint32_t m = first; m < count && healthy(b); ++m)
        fill_outline(b, m);
}
