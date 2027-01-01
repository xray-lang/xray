/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_outline.inc.c - The names and types of a module without source
 *
 * KEY CONCEPT:
 *   A program sees the same rows for such a module as for one that was parsed,
 *   but no bodies. The types are given instead of written, so nothing about
 *   them is resolved here. What cannot be told stays unknown.
 */
#include "../types/xty_pool.h"
#include "../types/xty_comparison.h"

enum { HIR_OUTLINE_LIMIT = 32 }; /* type arguments or parts of one type */

static XrHirTextId literal_text(HirBuilder *b, XrXirLiteral literal) {
    return literal.length ? xr_hir_tree_intern(b->tree, literal.bytes, literal.length) : 0;
}

static XrHirDefId define_outline(HirBuilder *b, XrHirDefKind kind, XrHirDefId parent, XrXirLiteral name,
    uint32_t flags) {
    XrHirTextId text = literal_text(b, name);
    XrHirDefId definition = define(b, kind, parent, NULL, NULL, (XrHirSpan){0});
    def_at(b, definition)->name = text;
    def_at(b, definition)->flags = flags;
    return definition;
}

/* The module that carries a name in these types. */
static XrHirDefId outline_module(HirBuilder *b, const XrHirOutline *outline, XrXirLiteral name) {
    for (uint32_t m = 0; m < row_count(b, XR_HIR_TABLE_MODULES); ++m) {
        const XrHirOutline *other = b->input->modules[m].outline;
        if (other && other->types == outline->types && other->module.length == name.length &&
            !memcmp(other->module.bytes, name.bytes, name.length))
            return module_definition(b, m);
    }
    return 0;
}

static XrHirDefId outline_nominal(HirBuilder *b, const XrHirOutline *outline, uint32_t declaration) {
    const XrXirNominalTable *table = outline->types->nominals;
    if (!table || declaration >= table->count)
        return 0;
    const XrXirNominalDeclaration *row = &table->declarations[declaration];
    return xr_hir_tree_name_find(b->tree, outline_module(b, outline, row->module), literal_text(b, row->name));
}

static XrHirDefId outline_interface(HirBuilder *b, const XrHirOutline *outline, uint32_t declaration) {
    const XrXirInterfaceTable *table = outline->types->interfaces;
    if (!table || declaration >= table->count)
        return 0;
    const XrXirInterfaceDeclaration *row = &table->declarations[declaration];
    return xr_hir_tree_name_find(b->tree, outline_module(b, outline, row->module), literal_text(b, row->name));
}

/* The same type in the pool of the tree, or zero. */
static XrHirTypeId outline_type(HirBuilder *b, const XrHirOutline *outline, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *row = xr_xir_type_node(outline->types, type);
    if (!row)
        return xr_hir_type_id(type);
    const uint32_t slots = xr_xir_type_parameter_slots(row), count = row->nominal.argument_count;
    if (!healthy(b) || depth == HIR_DEPTH_LIMIT || slots > HIR_OUTLINE_LIMIT || count > HIR_OUTLINE_LIMIT)
        return 0;
    XrXirCallableParameter parameters[HIR_OUTLINE_LIMIT];
    XrXirType arguments[HIR_OUTLINE_LIMIT];
    XrXirTypeNode node = *row;
    XrHirTypeId element = outline_type(b, outline, row->element, depth + 1);
    XrHirTypeId result = outline_type(b, outline, row->result, depth + 1);
    bool known = element && result;
    for (uint32_t p = 0; known && p < slots; ++p) {
        XrHirTypeId part = outline_type(b, outline, row->parameters[p].type, depth + 1);
        parameters[p] = row->parameters[p];
        parameters[p].type = xr_hir_type_of(part);
        known = part != 0;
    }
    for (uint32_t a = 0; known && a < count; ++a) {
        XrHirTypeId part = outline_type(b, outline, row->nominal.arguments[a], depth + 1);
        arguments[a] = xr_hir_type_of(part);
        known = part != 0;
    }
    if (!known)
        return 0;
    if (row->kind == XR_XIR_TYPE_NOMINAL) {
        const XrXirNominalTable *table = outline->types->nominals;
        XrHirDefId named = outline_nominal(b, outline, row->nominal.declaration);
        return named ? xr_hir_pool_nominal(b->tree, named,
            (XrXirNominalKind)table->declarations[row->nominal.declaration].kind, arguments, count) : 0;
    }
    node.element = xr_hir_type_of(element);
    node.result = xr_hir_type_of(result);
    node.parameters = slots ? parameters : NULL;
    return xr_hir_pool_add(b->tree, node);
}

/* A row that stands where a written type would. */
static XrHirSyntaxId given_type(HirBuilder *b, const XrHirOutline *outline, XrXirType type, uint32_t flags) {
    XrHirTypeId known = outline_type(b, outline, type, 0);
    XrHirSyntaxId row = open_type(b, XR_HIR_SYNTAX_KNOWN);
    if (row) {
        type_at(b, row)->detail = known;
        type_at(b, row)->flags = flags;
    }
    return row;
}

static XrHirSyntaxId given_name(HirBuilder *b, const XrHirOutline *outline, XrHirDefId target,
    const XrXirType *arguments, uint32_t count) {
    XrHirSyntaxId row = open_type(b, XR_HIR_SYNTAX_NAMED);
    if (row) {
        type_at(b, row)->name = def_at(b, target)->name;
        type_at(b, row)->target = target;
    }
    uint32_t mark = children_begin(b);
    for (uint32_t a = 0; a < count && healthy(b); ++a)
        add_child(b, given_type(b, outline, arguments[a], 0));
    return close_type(b, row, mark);
}

/* The interfaces that an interface extends, or that a type implements. */
static XrHirSyntaxId given_interfaces(HirBuilder *b, const XrHirOutline *outline,
    const XrXirInterfaceDeclaration *extends, uint32_t nominal) {
    const XrXirImplementationTable *made = extends ? NULL : outline->implementations;
    const uint32_t count = extends ? extends->parent_count : made ? made->count : 0;
    XrHirSyntaxId list = 0;
    uint32_t mark = children_begin(b);
    for (uint32_t i = 0; i < count && healthy(b); ++i) {
        if (made && made->records[i].nominal_declaration != nominal)
            continue;
        const XrXirInterfaceApplication *row = made ? &made->records[i].application : &extends->parents[i];
        list = list ? list : open_type(b, XR_HIR_SYNTAX_LIST);
        add_child(b, given_name(b, outline, outline_interface(b, outline, row->declaration), row->arguments,
            row->argument_count));
    }
    return close_type(b, list, mark);
}

/* A constraint that the language knows. */
static XrHirSyntaxId given_marker(HirBuilder *b, const char *name) {
    const char *dot = strchr(name, '.');
    XrHirDefId space = dot ? xr_hir_tree_name_find(b->tree, 0,
        xr_hir_tree_intern(b->tree, name, (size_t)(dot - name))) : 0;
    XrHirDefId target = xr_hir_tree_name_find(b->tree, space, text_of(b, dot ? dot + 1 : name));
    XrHirSyntaxId row = open_type(b, XR_HIR_SYNTAX_NAMED);
    if (row) {
        type_at(b, row)->name = text_of(b, name);
        type_at(b, row)->target = target;
    }
    return row;
}

static void add_bounds(HirBuilder *b, const XrHirOutline *outline, const XrXirConstraint *constraint) {
    static const struct { uint32_t marker; const char *name; } known[] = {
        {XR_XIR_CONSTRAINT_SENDABLE, "Sendable"}, {XR_XIR_CONSTRAINT_ERROR, "Error"},
        {XR_XIR_CONSTRAINT_EQUAL, "Equal"}, {XR_XIR_CONSTRAINT_ATOMIC_VALUE, "AtomicValue"},
        {XR_XIR_CONSTRAINT_ATOMIC_NUMBER, "AtomicNumber"}, {XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN, "AtomicBoolean"},
        {XR_XIR_CONSTRAINT_HASHABLE, "Hashable"}, {XR_XIR_CONSTRAINT_JSON_ENCODABLE, "JSON.Encodable"},
        {XR_XIR_CONSTRAINT_JSON_DECODABLE, "JSON.Decodable"}, {XR_XIR_CONSTRAINT_COPYABLE, "Copyable"},
        {XR_XIR_CONSTRAINT_INTEGER, "Integer"}, {XR_XIR_CONSTRAINT_CLASS, "Class"},
        {XR_XIR_CONSTRAINT_COMPARABLE, "Comparable"},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(*known) && healthy(b); ++i)
        if (constraint->markers & known[i].marker)
            add_child(b, given_marker(b, known[i].name));
    for (uint32_t i = 0; i < constraint->interface_count && healthy(b); ++i) {
        const XrXirInterfaceApplication *row = &constraint->interfaces[i];
        add_child(b, given_name(b, outline, outline_interface(b, outline, row->declaration), row->arguments,
            row->argument_count));
    }
}

static bool is_bound(const XrXirConstraint *constraint) {
    return constraint->markers || constraint->interface_count;
}

static void outline_parameters(HirBuilder *b, const XrHirOutline *outline, XrHirDefId owner,
    const XrXirConstraint *constraints, uint32_t count, XrHirSignature *signature) {
    const XrHirDefId first = row_count(b, XR_HIR_TABLE_DEFINITIONS) + 1;
    signature->first_type_parameter = count ? first : 0;
    signature->type_parameter_count = count;
    for (uint32_t i = 0; i < count && healthy(b); ++i)
        (void)define_outline(b, XR_HIR_DEF_TYPE_PARAMETER, owner, (XrXirLiteral){NULL, 0}, 0);
    for (uint32_t i = 0; constraints && i < count && healthy(b); ++i) {
        if (!is_bound(&constraints[i]))
            continue;
        XrHirSyntaxId list = open_type(b, XR_HIR_SYNTAX_LIST);
        uint32_t mark = children_begin(b);
        add_bounds(b, outline, &constraints[i]);
        def_at(b, first + i)->type = close_type(b, list, mark);
    }
}

/* What a method asks of the type parameters of its type beyond what these are
 * declared with. */
static XrHirSyntaxId given_conditions(HirBuilder *b, const XrHirOutline *outline, XrHirDefId owner,
    const XrXirConstraint *asked, const XrXirNominalDeclaration *declared) {
    const uint32_t row_of = def_at(b, owner)->signature;
    const XrHirDefId first = row_of ?
        ((const XrHirSignature *)b->tree->tables[XR_HIR_TABLE_SIGNATURES].rows)[row_of - 1].first_type_parameter : 0;
    XrHirSyntaxId list = 0;
    uint32_t mark = children_begin(b);
    for (uint32_t i = 0; asked && first && i < declared->parameter_count && healthy(b); ++i) {
        const XrXirConstraint *known = declared->constraints ? &declared->constraints[i] : NULL;
        if (!is_bound(&asked[i]) || (known && !(asked[i].markers & ~known->markers) &&
                asked[i].interface_count <= known->interface_count))
            continue;
        list = list ? list : open_type(b, XR_HIR_SYNTAX_LIST);
        XrHirSyntaxId row = open_type(b, XR_HIR_SYNTAX_NAMED);
        if (row)
            type_at(b, row)->target = first + i;
        uint32_t inner = children_begin(b);
        add_bounds(b, outline, &asked[i]);
        add_child(b, close_type(b, row, inner));
    }
    return close_type(b, list, mark);
}

/* A call finds the parameters under the node of the function. */
static void outline_function(HirBuilder *b, const XrHirOutline *outline, XrHirDefId definition,
    const XrHirOutlineFunction *function) {
    XrHirId node = open_hidden(b, XR_HIR_NODE_FUNCTION, NULL);
    node_at(b, node)->data = definition;
    def_at(b, definition)->node = node;
    XrHirSignature signature = {0};
    outline_parameters(b, outline, definition, function->constraints, function->type_parameters, &signature);
    if (function->nominal_owner)
        signature.conditions = given_conditions(b, outline, outline_nominal(b, outline, function->nominal_owner - 1),
            function->conditions, &outline->types->nominals->declarations[function->nominal_owner - 1]);
    if (function->receives) {
        signature.receiver = define(b, XR_HIR_DEF_RECEIVER, definition, "this", NULL, (XrHirSpan){0});
        def_at(b, signature.receiver)->mode = function->receiver;
    }
    uint32_t mark = children_begin(b);
    add_child(b, 0);
    add_child(b, 0);
    for (uint32_t p = 0; p < function->parameter_count && healthy(b); ++p) {
        const XrHirOutlineParameter *parameter = &function->parameters[p];
        const bool rest = function->rest && p + 1 == function->parameter_count;
        XrHirId place = open_hidden(b, XR_HIR_NODE_PARAMETER, NULL);
        XrHirDefId named = define_outline(b, XR_HIR_DEF_PARAMETER, definition, parameter->name,
            (rest ? XR_HIR_DEF_REST : 0u) | (parameter->optional ? XR_HIR_DEF_OPTIONAL : 0u));
        XrHirSyntaxId type = given_type(b, outline, rest ? xr_xir_array_element(outline->types, parameter->type) :
            parameter->type, parameter->escaping ? XR_HIR_SYNTAX_ESCAPING : 0u);
        def_at(b, named)->mode = parameter->mode;
        def_at(b, named)->type = type;
        def_at(b, named)->node = place;
        node_at(b, place)->data = named;
        add_child(b, close_node(b, place, 0, 0, 0, 2));
    }
    (void)children_end(b, node, mark);
    signature.result = function->result == XR_XIR_UNIT ? 0 : given_type(b, outline, function->result, 0);
    if (function->error != XR_XIR_NEVER)
        signature.throws_type = given_type(b, outline, function->error, 0);
    set_signature(b, definition, &signature);
}

static bool outline_owns(const XrHirOutline *outline, XrXirLiteral module) {
    return module.length == outline->module.length && !memcmp(module.bytes, outline->module.bytes, module.length);
}

/* The names other modules can see, and the types these can have. */
static void declare_outline(HirBuilder *b, const XrHirOutline *outline) {
    const XrXirNominalTable *nominals = outline->types ? outline->types->nominals : NULL;
    const XrXirInterfaceTable *interfaces = outline->types ? outline->types->interfaces : NULL;
    for (uint32_t n = 0; nominals && n < nominals->count && healthy(b); ++n) {
        const XrXirNominalDeclaration *row = &nominals->declarations[n];
        if (outline_owns(outline, row->module))
            declare_in(b, b->module_def, define_outline(b, row->kind == XR_XIR_NOMINAL_CLASS ? XR_HIR_DEF_CLASS :
                row->kind == XR_XIR_NOMINAL_STRUCT ? XR_HIR_DEF_STRUCT : XR_HIR_DEF_ENUM, b->module_def, row->name,
                (row->exported ? XR_HIR_DEF_EXPORTED : 0u) | (row->kind == XR_XIR_NOMINAL_CLASS &&
                    row->flags & XR_XIR_NOMINAL_OPEN ? XR_HIR_DEF_OPEN : 0u) |
                (row->flags & XR_XIR_NOMINAL_MOVE_ONLY ? XR_HIR_DEF_MOVE_ONLY : 0u) |
                (row->flags & XR_XIR_NOMINAL_DERIVE_JSON ? XR_HIR_DEF_DERIVES_JSON : 0u)));
    }
    for (uint32_t i = 0; interfaces && i < interfaces->count && healthy(b); ++i)
        if (outline_owns(outline, interfaces->declarations[i].module))
            declare_in(b, b->module_def, define_outline(b, XR_HIR_DEF_INTERFACE, b->module_def,
                interfaces->declarations[i].name, interfaces->declarations[i].exported ? XR_HIR_DEF_EXPORTED : 0));
    for (uint32_t f = 0; f < outline->function_count && healthy(b); ++f)
        if (!outline->functions[f].nominal_owner && !outline->functions[f].interface_owner)
            declare_in(b, b->module_def, define_outline(b, XR_HIR_DEF_FUNCTION, b->module_def,
                outline->functions[f].name, outline->functions[f].flags));
    for (uint32_t v = 0; v < outline->value_count && healthy(b); ++v)
        declare_in(b, b->module_def, define_outline(b, XR_HIR_DEF_BINDING, b->module_def, outline->values[v].name,
            XR_HIR_DEF_MODULE_LEVEL | XR_HIR_DEF_EXPORTED));
}

static void outline_field(HirBuilder *b, const XrHirOutline *outline, XrHirDefId owner, const XrXirNominalField *row,
    bool has_default) {
    XrHirDefId field = define_outline(b, XR_HIR_DEF_FIELD, owner, row->name,
        (row->flags & XR_XIR_FIELD_PRIVATE ? XR_HIR_DEF_PRIVATE : 0u) |
        (row->flags & XR_XIR_FIELD_PROTECTED ? XR_HIR_DEF_PROTECTED : 0u) |
        (row->flags & XR_XIR_FIELD_MUTABLE ? XR_HIR_DEF_MUTABLE : 0u) |
        (has_default ? XR_HIR_DEF_OPTIONAL : 0u));
    XrHirSyntaxId type = given_type(b, outline, row->type, 0);
    def_at(b, field)->type = type;
    declare_member(b, owner, field);
}

static void outline_members(HirBuilder *b, const XrHirOutline *outline, uint32_t nominal) {
    const XrXirNominalDeclaration *row = &outline->types->nominals->declarations[nominal];
    XrHirDefId definition = outline_nominal(b, outline, nominal);
    if (row->flags & XR_XIR_NOMINAL_DERIVE_EQUAL) def_at(b, definition)->comparisons |= XR_HIR_DERIVES_EQUAL;
    if (row->flags & XR_XIR_NOMINAL_DERIVE_LESS) def_at(b, definition)->comparisons |= XR_HIR_DERIVES_LESS;
    XrHirSignature signature = {0};
    outline_parameters(b, outline, definition, row->constraints, row->parameter_count, &signature);
    for (uint32_t v = 0; v < row->variant_count && healthy(b); ++v) {
        const XrXirNominalVariant *variant = &row->variants[v];
        XrHirDefId member = define_outline(b, XR_HIR_DEF_VARIANT, definition, variant->name, 0);
        declare_member(b, definition, member);
        for (uint32_t f = 0; f < variant->field_count && healthy(b); ++f)
            outline_field(b, outline, member, &row->fields[variant->field_begin + f], false);
    }
    /* The row of a class starts with the fields of the class it extends. */
    const uint32_t inherited = row->parent ? outline->types->nominals->declarations[row->parent - 1].field_count : 0;
    const uint32_t *defaults = outline->defaults ? outline->defaults[nominal] : NULL;
    for (uint32_t f = inherited; row->kind != XR_XIR_NOMINAL_ENUM && f < row->field_count && healthy(b); ++f)
        outline_field(b, outline, definition, &row->fields[f], defaults && defaults[f]);
    if (row->kind == XR_XIR_NOMINAL_CLASS && row->flags & XR_XIR_NOMINAL_JSON_DECODABLE)
        def_at(b, definition)->making = XR_HIR_MAKING_DECODABLE;
    if (row->parent) {
        XrHirDefId parent = outline_nominal(b, outline, row->parent - 1);
        if (parent) def_at(b, parent)->flags |= XR_HIR_DEF_HAS_CHILD;
        signature.base = given_name(b, outline, parent, NULL, 0);
    }
    signature.interfaces = given_interfaces(b, outline, NULL, nominal);
    set_signature(b, definition, &signature);
}

/* What the names stand for, once those of every module that came in are known. */
static void fill_outline(HirBuilder *b, uint32_t module) {
    const XrHirOutline *outline = b->input->modules[module].outline;
    if (!outline)
        return;
    enter_module(b, module);
    const XrXirNominalTable *nominals = outline->types ? outline->types->nominals : NULL;
    const XrXirInterfaceTable *interfaces = outline->types ? outline->types->interfaces : NULL;
    for (uint32_t n = 0; nominals && n < nominals->count && healthy(b); ++n)
        if (outline_owns(outline, nominals->declarations[n].module))
            outline_members(b, outline, n);
    for (uint32_t i = 0; interfaces && i < interfaces->count && healthy(b); ++i) {
        const XrXirInterfaceDeclaration *row = &interfaces->declarations[i];
        if (!outline_owns(outline, row->module))
            continue;
        XrHirDefId definition = outline_interface(b, outline, i);
        XrHirSignature signature = {0};
        outline_parameters(b, outline, definition, row->constraints, row->parameter_count, &signature);
        signature.interfaces = given_interfaces(b, outline, row, 0);
        set_signature(b, definition, &signature);
    }
    for (uint32_t f = 0; f < outline->function_count && healthy(b); ++f) {
        const XrHirOutlineFunction *row = &outline->functions[f];
        XrHirDefId owner = row->nominal_owner ? outline_nominal(b, outline, row->nominal_owner - 1) :
            row->interface_owner ? outline_interface(b, outline, row->interface_owner - 1) : 0;
        XrHirDefId definition = owner ? define_outline(b, row->constructor ? XR_HIR_DEF_CONSTRUCTOR :
            XR_HIR_DEF_METHOD, owner, row->name, row->flags) :
            xr_hir_tree_name_find(b->tree, b->module_def, literal_text(b, row->name));
        if (owner && row->operator_code && healthy(b)) {
            const uint32_t signature = def_at(b, owner)->signature;
            if (!signature) {
                fail(b, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
                return;
            }
            declare_operator(b, owner, definition, row->operator_code);
            if (!healthy(b)) return;
            XrHirSignature *signatures = b->tree->tables[XR_HIR_TABLE_SIGNATURES].rows;
            record_comparison(b, definition, &signatures[signature - 1]);
        } else if (owner)
            declare_member(b, owner, definition);
        outline_function(b, outline, definition, row);
    }
    for (uint32_t v = 0; v < outline->value_count && healthy(b); ++v) {
        XrHirDefId definition = xr_hir_tree_name_find(b->tree, b->module_def, literal_text(b, outline->values[v].name));
        XrHirSyntaxId type = given_type(b, outline, outline->values[v].type, 0);
        def_at(b, definition)->type = type;
    }
}

/* The reader's own declarations are already in its scope and win. A name
 * from outside is private to this reader, even for an exported constant. */
static void outer_values(HirBuilder *b) {
    const XrHirTreeInput *input = b->input;
    const XrHirDefId reader = module_definition(b, input->reader);
    for (uint32_t i = 0; i < input->outer_count && healthy(b); ++i) {
        if (input->control && i % HIR_POLL_INTERVAL == 0)
            fail(b, xr_compile_request_control_poll(input->control));
        if (!healthy(b)) return;
        const XrHirOuterValue *value = &input->outer[i];
        const XrHirDefId owner = module_definition(b, value->module);
        if (!owner || owner == reader || !input->modules[value->module].outline ||
            !value->name.bytes || !value->name.length) {
            fail(b, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
            return;
        }
        const XrHirTextId name = literal_text(b, value->name);
        if (!name || find_in(b, reader, name, false)) continue;
        const XrHirDefId existing = find_in(b, owner, name, false);
        XrHirDefId definition;
        if (existing) {
            if (def_at(b, existing)->kind != XR_HIR_DEF_BINDING || value->mutable) {
                fail(b, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
                return;
            }
            enter_module(b, input->reader);
            definition = define_outline(b, XR_HIR_DEF_IMPORT, reader, value->name, 0);
            def_at(b, definition)->target = existing;
        } else {
            enter_module(b, value->module);
            definition = define_outline(b, XR_HIR_DEF_BINDING, owner, value->name,
                XR_HIR_DEF_MODULE_LEVEL | (value->mutable ? XR_HIR_DEF_MUTABLE : 0u));
            XrHirSyntaxId type = given_type(b, input->modules[value->module].outline, value->type, 0);
            def_at(b, definition)->type = type;
        }
        declare_in(b, reader, definition);
    }
}
