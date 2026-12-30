#include "../types/xty_native_opaque.h"
#include "../shared/xr_derive_flags.h"
#include "xxir_internal_storage.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_struct.inc.c - Nominal source declarations and value operations
 *
 * KEY CONCEPT:
 *   Source names resolve to the sole XIR declaration and type pool.
 */
typedef struct SourceNominalDeclaration {
    SourceGenericParameter **parameters;
    int parameter_count;
    SourceNode **methods;
    int method_count;
    SourceTypeRef **interfaces;
    int interface_count;
} SourceNominalDeclaration;
static bool source_nominal_declaration(SourceContext *ctx, SourceNode *node, SourceNominalDeclaration *output) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!node || !output) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nominal declaration is missing");
    if (source_item(ctx, node) == XR_HIR_DEF_ENUM) {
        SourceEnumDeclForm d = source_enum_decl_form(ctx, node);
        *output = (SourceNominalDeclaration){d.type_params,d.type_param_count,d.methods,
            d.method_count,d.interfaces,d.interface_count};
    } else if (source_item(ctx, node) == XR_HIR_DEF_STRUCT || source_item(ctx, node) == XR_HIR_DEF_CLASS) {
        SourceClassDeclForm d = source_class_decl_form(ctx, node);
        *output = (SourceNominalDeclaration){d.type_params,d.type_param_count,d.methods,
            d.method_count,d.interfaces,d.interface_count};
    } else return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"unsupported nominal declaration owner");
    if (output->parameter_count < 0 || output->parameter_count > 65536 ||
        (output->parameter_count && !output->parameters) || output->method_count < 0 ||
        (output->method_count && !output->methods) || output->interface_count < 0 ||
        (output->interface_count && !output->interfaces))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nominal declaration arrays are malformed");
    return true;
}
/* What a type name stands for, whether it is a type or not. */
static SourceName *source_type_symbol(SourceContext *ctx, const char *name) {
    if (!name) return NULL;
    const char *dot = source_text_find(ctx, name, '.');
    SourceName *symbol;
    if (dot) {
        size_t length = (size_t) (dot - name);
        char *prefix = source_alloc(ctx, length + 1, 1);
        if (!prefix) return NULL;
        if (!source_copy_bytes(ctx, NULL, prefix, name, length)) return NULL;
        symbol = visible_name(ctx, prefix);
        if (symbol && symbol->kind == SOURCE_MODULE) symbol = imported_declaration(ctx, symbol, dot + 1);
        else if (symbol && symbol == source_regex_name(ctx, prefix) && source_text_same(ctx, NULL, dot + 1, "Match"))
            symbol = find_name(ctx, ctx->names[symbol->module], dot + 1);
        else if (!symbol) symbol = source_json_nominal(ctx, prefix, dot + 1);
        else return NULL;
    } else {
        symbol = visible_name(ctx, name);
        if (!symbol) symbol = source_prelude_lookup(ctx, name);
        if (symbol && symbol->kind == SOURCE_IMPORT) symbol = imported_declaration(ctx, symbol, symbol->imported);
    }
    return symbol;
}
static SourceName *source_nominal_name(SourceContext *ctx, const char *name) {
    SourceName *symbol = source_type_symbol(ctx, name);
    return symbol && symbol->kind == SOURCE_NOMINAL ? symbol : NULL;
}
/* The specification prints the hint column of its built-in symbol table as the
 * compiler's own wording, so the text is read from that same definition file
 * instead of being repeated here. Only names the language deliberately does not
 * provide carry a hint; every other unresolved name keeps the generic text. */
static const char *source_undefined_builtin_hint(SourceContext *ctx, const char *name) {
    if (!name || !*name) return NULL;
    const char *hint = NULL;
#define XR_BUILTIN_UNDEFINED_HINT(spelling, text) \
    if (!hint && source_text_same(ctx, NULL, name, spelling)) hint = text;
#include "../../stdlib/prelude/builtin_symbols.def"
#undef XR_BUILTIN_UNDEFINED_HINT
    return hint;
}
/* What is wrong with a built-in name that alone is not the type of a value. */
static const char *source_builtin_type_refused(SourceContext *ctx, const char *name) {
    static const struct { const char *name; uint32_t arity; bool constraint; } builtins[] = {
        {"MutPtr", 1, false}, {"MutSlice", 1, false}, {"Ptr", 1, false}, {"Receiver", 1, false},
        {"Sender", 1, false}, {"Task", 2, false}, {"Sendable", 0, true},
#define XR_BUILTIN_PRELUDE_TYPE(spelling, count, native, prelude) {spelling, count, false},
#define XR_BUILTIN_IFACE(spelling, count) {spelling, count, true},
#define XR_BUILTIN_PREDICATE(spelling, count, identity) {spelling, count, true},
#include "../../stdlib/prelude/builtin_symbols.def"
    };
    for (size_t n = 0; n < sizeof(builtins) / sizeof(*builtins); ++n)
        if (source_text_same(ctx, NULL, name, builtins[n].name))
            return builtins[n].constraint ? SOURCE_INTERFACE_AS_TYPE :
                builtins[n].arity ? SOURCE_TYPE_ARGUMENTS_MISSING : NULL;
    return NULL;
}
static bool source_nominal_type(SourceContext *ctx, const char *name, XrXirType *type) {
    SourceName *symbol = source_nominal_name(ctx, name);
    if (!symbol) {
        /* An internal storage class is a legitimate type only inside the
         * standard module the generated table assigns it to. Naming it from
         * anywhere else fails with the visibility it actually has instead of
         * the generic unresolved-name text. */
        const XrInternalStorageType *storage = xir_internal_storage_lookup_name(name);
        if (storage) {
            char message[192];
            snprintf(message, sizeof message,
                "storage class '%s' is internal to the standard module '%s' and cannot be named here",
                storage->name, storage->module);
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, message);
        }
        const char *hint = source_undefined_builtin_hint(ctx, name);
        const SourceName *other = hint ? NULL : source_type_symbol(ctx, name);
        if (!hint && !other) hint = source_builtin_type_refused(ctx, name);
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, hint ? hint : !other ? "E0351: there is no type with this name here" :
            other->kind == SOURCE_INTERFACE ? SOURCE_INTERFACE_AS_TYPE :
            "this name is not a type");
    }
    if (ctx->nominals.declarations[symbol->index].parameter_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, SOURCE_TYPE_ARGUMENTS_MISSING);
    *type = symbol->type; return true;
}
static bool source_nominal_apply(SourceContext *ctx, SourceName *symbol, SourceTypeRef **arguments,
    uint32_t count, XrXirType *type) {
    if (!symbol || symbol->kind != SOURCE_NOMINAL)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "E0351: there is no type with this name here");
    if (count != ctx->nominals.declarations[symbol->index].parameter_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, SOURCE_TYPE_ARGUMENTS_COUNT);
    if (!count) { *type = symbol->type; return true; }
    if (!arguments || ctx->depth >= 128)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "the type arguments are nested too deeply");
    XrXirType *types = source_alloc(ctx, count, sizeof(*types));
    if (!types) return false;
    uint32_t declaration=symbol->index;
    bool task_result=ctx->nominals.declarations[declaration].native.native_id==XR_NATIVE_DECLARATION_TASK_RESULT;
    const XrXirConstraint *formal=ctx->nominals.declarations[declaration].constraints;
    if (!formal) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"nominal type binder is missing");
    uint32_t *markers=source_alloc(ctx,count,sizeof(*markers));
    if (!markers) return false;
    for (uint32_t i=0;i<count;++i) markers[i]=formal[i].markers;
    ++ctx->depth;
    for (uint32_t i=0;i<count;++i) {
        if (ctx->diagnostic.status!=XR_XIR_OK) {--ctx->depth;return false;}
        bool unit=task_result && !i && arguments[i] && source_type_kind(arguments[i]) == XR_HIR_SYNTAX_NULL;
        if (unit) types[i]=XR_XIR_UNIT;
        bool ok=unit || ((markers[i] & XR_XIR_CONSTRAINT_ERROR) ?
            source_error_type_ref(ctx,arguments[i],&types[i]) : source_type(ctx,arguments[i],&types[i]));
        if (!ok) {--ctx->depth;return false;}
    }
    --ctx->depth;source_retire_array(ctx,markers);
    XrXirTypeNode node = {0}; node.kind = XR_XIR_TYPE_NOMINAL;
    node.nominal = (XrXirNominalType) {declaration, types, count, NULL, 0};
    return source_intern_type(ctx, node, type);
}
static bool source_nominal_arguments(SourceContext *ctx, const char *name, SourceTypeRef **arguments,
    uint32_t count, XrXirType *type) {
    SourceName *symbol = source_nominal_name(ctx, name);
    if (!symbol) {
        const char *hint = source_undefined_builtin_hint(ctx, name);
        if (hint) return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, hint);
    }
    return source_nominal_apply(ctx, symbol, arguments, count, type);
}
static bool source_nominal_declare(SourceContext *ctx, SourceNode *node, const char *name,
    SourceGenericParameter **parameters, uint32_t count, uint32_t kind) {
    if (count && !parameters)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nominal type parameters are missing");
    SourceName *symbol = add_module_name(ctx, ctx->module, name, node);
    if (!symbol) return false;
    symbol->kind = SOURCE_NOMINAL; symbol->index = ctx->nominals.count++;
    symbol->module = ctx->module; ctx->nominal_sources[symbol->index] = symbol;
    XrXirNominalDeclaration *record = (XrXirNominalDeclaration *) &ctx->nominals.declarations[symbol->index];
    const char *module = ctx->modules[ctx->module].name;
    *record = (XrXirNominalDeclaration) {{module, (uint32_t) source_text_size(ctx, module)},
        {name, (uint32_t) source_text_size(ctx, name)}, source_is_exported(ctx, node), NULL, 0, NULL, 0, kind, NULL, 0, 0, {0}, 0};
    if (!source_prelude_bind(ctx, symbol, record)) return false;
    const uint8_t comparisons = source_definition(ctx, node)->comparisons;
    if (comparisons & XR_HIR_DERIVES_EQUAL) record->flags |= XR_XIR_NOMINAL_DERIVE_EQUAL;
    if (comparisons & XR_HIR_DERIVES_LESS) record->flags |= XR_XIR_NOMINAL_DERIVE_LESS;
    XrXirTypeNode type = {0}; type.kind = XR_XIR_TYPE_NOMINAL; type.nominal.declaration = symbol->index;
    XrXirConstraint *constraints = count ? source_alloc(ctx, count, sizeof(*constraints)) : NULL;
    XrXirType *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if (count && (!constraints || !arguments)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        SourceGenericParameter *parameter = parameters[i];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!parameter || !source_generic_parameter_form(ctx, parameter).name || !*source_generic_parameter_form(ctx, parameter).name)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"nominal type parameter is malformed");
        for (uint32_t j = 0; j < i; ++j) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameter).name, source_generic_parameter_form(ctx, parameters[j]).name))
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "two type parameters have the same name");
        }
        arguments[i] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i);
    }
    record->constraints = constraints; record->parameter_count = count;
    type.nominal.arguments = arguments; type.nominal.argument_count = count;
    if (!source_intern_type(ctx, type, &symbol->type) ||
        !source_query_declare(ctx, symbol, XR_XIR_SOURCE_TYPE, 0, source_query_range(ctx, node, name))) return false;
    if (record->native.native_id)
        ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration - 1].native_identity = record->native.native_id;
    ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration - 1].generic_parameter_count = count;
    ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration - 1].generic_constraints = constraints;
    SourceTypeScope saved = ctx->type_scope;
    ctx->type_scope = (SourceTypeScope){true,node,parameters,count,count ? symbol->declaration : 0,0};
    source_query_binding_type(ctx, symbol); ctx->type_scope = saved; return true;
}
static bool source_nominal_constraints(SourceContext *ctx) {
    SourceTypeScope saved = ctx->type_scope;
    uint32_t module = ctx->module;
    bool ok = true;
    for (uint32_t d = 0; d < ctx->nominals.count && ok; ++d) {
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library || xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id)) continue;
        SourceNominalDeclaration syntax;
        if (!source_nominal_declaration(ctx,owner->node,&syntax)) { ok=false; break; }
        SourceGenericParameter **parameters = syntax.parameters;
        const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[d];
        uint32_t count = declaration->parameter_count;
        ctx->module = owner->module;
        ctx->type_scope = (SourceTypeScope){true,owner->node,parameters,count,count ? owner->declaration : 0,0};
        XrXirConstraint *constraints = (XrXirConstraint *)declaration->constraints;
        for (uint32_t p = 0; p < count && ok; ++p)
            ok = source_parameter_constraints(ctx,owner->node,parameters[p],&constraints[p]);
    }
    ctx->type_scope = saved; ctx->module = module; return ok;
}
static bool source_struct_alignment(SourceContext *ctx,SourceNode *node,uint32_t alignment) {
    if (!alignment) return true;
    if (alignment & (alignment - 1))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"explicit struct alignment must be a power of two");
    if (alignment > XR_ALIGNMENT_LIMIT)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"explicit struct alignment exceeds the supported maximum");
    return true;
}
static bool source_closed_nominal_fields(SourceContext *, SourceNode *, XrXirType);
/* Follow every part of an inline value. Closing one generic field can
 * intern more types, so keep indices across substitutions. */
typedef struct SourceLayoutQueue {
    uint32_t *links;
    uint32_t capacity, head;
} SourceLayoutQueue;
static bool source_layout_enqueue(SourceContext *ctx, SourceLayoutQueue *queue, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node || !xr_xir_inline_value_node(node) || xr_xir_type_is_class(&ctx->types, type)) return true;
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (index >= queue->capacity) {
        uint32_t capacity = ctx->type_capacity;
        uint32_t *links = source_alloc(ctx, capacity, sizeof(*links));
        if (!links) return false;
        if (queue->capacity) memcpy(links, queue->links, queue->capacity * sizeof(*links));
        source_retire_array(ctx, queue->links);
        queue->links = links;
        queue->capacity = capacity;
    }
    if (!queue->links[index]) {
        queue->links[index] = queue->head;
        queue->head = index + 1;
    }
    return true;
}
static bool source_alignment_failure(SourceContext *ctx, XrXirStatus status, uint32_t declaration) {
    SourceName *symbol = declaration < ctx->nominals.count ? ctx->nominal_sources[declaration] : NULL;
    if (symbol) ctx->module = symbol->module;
    return source_fail(ctx, symbol ? symbol->node : NULL, status,
        status == XR_XIR_BAD_TYPE ? "explicit struct alignment is below the alignment its fields require" :
        "record alignment needs a complete field layout");
}
static bool source_check_instance_alignments(SourceContext *ctx, const XrXirArtifact *checked) {
    if (ctx->linkage_kind != XR_XIR_PROGRAM) return true;
    for (uint32_t d = 0; d < ctx->nominals.count; ++d) {
        const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[d];
        if (!decl->parameter_count || !(decl->flags & XR_XIR_NOMINAL_ALIGN_MASK)) continue;
        uint32_t failed;
        XrXirStatus status = xr_xir_check_instance_alignments(checked, &failed, ctx->request);
        if (status == XR_XIR_OK) return true;
        if (failed != UINT32_MAX) return source_alignment_failure(ctx, status, failed);
        return source_fail(ctx, NULL, status, "could not resolve generic record layouts");
    }
    return true;
}
static bool source_check_record_alignments(SourceContext *ctx) {
    SourceLayoutQueue queue = {.head = UINT32_MAX};
    for (uint32_t i = 0; i < ctx->types.count; ++i) {
        const XrXirTypeNode *node = &ctx->types.nodes[i];
        if (node->kind == XR_XIR_TYPE_NOMINAL && !node->parameter_span &&
            (ctx->nominals.declarations[node->nominal.declaration].flags & XR_XIR_NOMINAL_ALIGN_MASK) &&
            !source_layout_enqueue(ctx, &queue, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + i))) return false;
    }
    if (!queue.links) return true;
    while (queue.head != UINT32_MAX) {
        uint32_t i = queue.head - 1;
        queue.head = queue.links[i];
        XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + i);
        const XrXirTypeNode *node = &ctx->types.nodes[i];
        if (node->kind == XR_XIR_TYPE_NOMINAL) {
            uint32_t d = node->nominal.declaration;
            if (node->nominal.field_count != ctx->nominals.declarations[d].field_count &&
                !source_closed_nominal_fields(ctx, ctx->nominal_sources[d]->node, type)) return false;
            node = &ctx->types.nodes[i];
        }
        uint32_t count = xr_xir_inline_component_count(node);
        for (uint32_t f = 0; f < count; ++f)
            if (!source_layout_enqueue(ctx, &queue, xr_xir_inline_component(node, f))) return false;
    }
    source_retire_array(ctx, queue.links);
    uint32_t declaration;
    XrXirStatus status = xr_xir_check_record_alignments(&ctx->compile, &ctx->types, &declaration);
    if (status == XR_XIR_OK) return true;
    return source_alignment_failure(ctx, status, declaration);
}
static bool source_nominal_derives(const SourceContext *ctx, const SourceNode *node, uint32_t allowed) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    const XrHirAttribute *attribute = source_attributes(ctx, signature);
    return signature->attribute_count == 1 && attribute && attribute->kind == ATTR_DERIVE &&
        attribute->derive && !(attribute->derive & ~allowed);
}
static bool source_struct_declare(SourceContext *ctx, SourceNode *node) {
    SourceClassDeclForm decl = source_class_decl_form(ctx, node);
    if (decl.type_param_count < 0 || decl.type_param_count > 65536 || decl.super_name ||
        decl.is_packed || (decl.attr_count && !source_nominal_derives(ctx, node, XR_DERIVE_JSON | XR_DERIVE_EQ | XR_DERIVE_ORD)) ||
        decl.field_count < 0)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of struct declaration is not supported");
    if (!source_struct_alignment(ctx,node,decl.explicit_align)) return false;
    if (!source_nominal_declare(ctx, node, decl.name, decl.type_params,
        (uint32_t) decl.type_param_count, XR_XIR_NOMINAL_STRUCT)) return false;
    if (source_definition(ctx, node)->flags & XR_HIR_DEF_DERIVES_JSON)
        ((XrXirNominalDeclaration *)ctx->nominals.declarations)[ctx->nominals.count - 1].flags |= XR_XIR_NOMINAL_DERIVE_JSON;
    if (source_definition(ctx, node)->flags & XR_HIR_DEF_MOVE_ONLY)
        ((XrXirNominalDeclaration *)ctx->nominals.declarations)[ctx->nominals.count - 1].flags |= XR_XIR_NOMINAL_MOVE_ONLY;
    /* The clause is part of the declaration identity, so it lands with the
     * declaration rather than in one instantiation's layout. */
    if (decl.explicit_align)
        ((XrXirNominalDeclaration *)ctx->nominals.declarations)[ctx->nominals.count - 1].flags |=
            xr_xir_nominal_alignment_flags(decl.explicit_align);
    return true;
}
static bool source_sendable_marker(SourceContext *ctx,const SourceTypeRef *ref) {
    return ref && source_is_type_name(ref) && !source_type_ref_form(ctx, ref).nchildren && source_type_ref_form(ctx, ref).name &&
        source_text_same(ctx,NULL,source_type_ref_form(ctx, ref).name,"Sendable");
}
static bool source_class_open_refused(SourceContext *ctx, SourceNode *node, const char *reason) {
    char message[sizeof(ctx->diagnostic.message)];
    if (source_format(ctx, message, sizeof(message), "E0350: cannot declare '%s' open because %s",
            source_definition_name(ctx, node), reason) != XR_DIAG_OK &&
        source_format(ctx, message, sizeof(message), "E0350: cannot declare this class open because %s",
            reason) != XR_DIAG_OK)
        return source_fail(ctx, node, XR_XIR_BUDGET, "class diagnostic size exhausted");
    return source_fail(ctx, node, XR_XIR_BAD_TYPE, message);
}
static bool source_class_declare(SourceContext *ctx, SourceNode *node) {
    SourceClassDeclForm decl = source_class_decl_form(ctx, node);
    if ((!decl.super_name && decl.super_module) || decl.is_packed ||
        decl.explicit_align || (decl.attr_count && !source_nominal_derives(ctx, node, XR_DERIVE_JSON | XR_DERIVE_EQ | XR_DERIVE_ORD)) ||
        decl.type_param_count < 0 ||
        decl.type_param_count > 65536 || decl.field_count < 0 || decl.interface_count<0 ||
        (decl.interface_count && !decl.interfaces))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this form of class declaration is not supported");
    uint32_t constructors=0;
    bool private_init = false, throwing_init = false;
    for (int i=0;i<decl.method_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!source_is_method(ctx, decl.methods[i])) continue;
        SourceMethodDeclForm method = source_method_decl_form(ctx, decl.methods[i]);
        if (method.is_constructor) {
            ++constructors;
            private_init = method.is_private;
            throwing_init = method.throws_clause.type != NULL;
        }
    }
    if (constructors>1) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a class has at most one constructor");
    if (!source_nominal_declare(ctx,node,decl.name,decl.type_params,
        (uint32_t)decl.type_param_count,XR_XIR_NOMINAL_CLASS)) return false;
    uint32_t flags=decl.is_open?XR_XIR_NOMINAL_OPEN:0;
    if (source_definition(ctx, node)->flags & XR_HIR_DEF_DERIVES_JSON) flags |= XR_XIR_NOMINAL_DERIVE_JSON;
    if (source_definition(ctx, node)->making == XR_HIR_MAKING_DECODABLE) flags |= XR_XIR_NOMINAL_JSON_DECODABLE;
    for (int i=0;i<decl.interface_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_sendable_marker(ctx,decl.interfaces[i])) {
            if (flags & XR_XIR_NOMINAL_SENDABLE)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"the declaration names Sendable twice");
            flags|=XR_XIR_NOMINAL_SENDABLE;
        }
    }
    if (decl.is_open) {
        const char *reason = xr_hir_class_open_refusal(decl.type_param_count != 0,
            (flags & XR_XIR_NOMINAL_SENDABLE) != 0, private_init);
        if (!reason && throwing_init)
            reason = "a constructor that declares errors cannot be inherited yet";
        if (reason) return source_class_open_refused(ctx, node, reason);
    }
    ((XrXirNominalDeclaration *)ctx->nominals.declarations)[ctx->nominals.count-1].flags|=flags;
    return true;
}
#include "xxir_source_class_fields.inc.c"
static bool source_struct_fields(SourceContext *ctx) {
    uint32_t count=ctx->nominals.count;
    uint8_t *state=count?source_alloc(ctx,count,sizeof(*state)):NULL;
    SourceFieldFrame *stack=count?source_alloc(ctx,count,sizeof(*stack)):NULL;
    if(count&&(!state||!stack))return false;
    for(uint32_t m=0;m<(uint32_t)ctx->graph->spec_count;++m)
        for(SourceName *symbol=ctx->names[m];symbol;symbol=symbol->next) {
            if(symbol->kind!=SOURCE_NOMINAL || symbol->checked_library || !symbol->node ||
                (source_item(ctx, symbol->node) != XR_HIR_DEF_STRUCT && source_item(ctx, symbol->node) != XR_HIR_DEF_CLASS))continue;
            if(!source_nominal_fields(ctx,symbol,state,stack,count))return false;
        }
    return true;
}
static bool source_nominal_function_scope(SourceContext *ctx, uint32_t index, SourceName *symbol) {
    const XrXirNominalDeclaration *nominal = &ctx->nominals.declarations[symbol->index];
    ctx->bodies[index].type_owner = symbol->node;
    SourceNominalDeclaration declaration;
    if (!source_nominal_declaration(ctx,symbol->node,&declaration)) return false;
    ctx->bodies[index].type_parameters = declaration.parameters;
    ctx->bodies[index].type_parameter_count = nominal->parameter_count;
    ctx->bodies[index].generic_owner = nominal->parameter_count ? symbol->declaration : 0;
    ctx->generics[index].parameter_count = nominal->parameter_count;
    ctx->generics[index].constraints = nominal->constraints;
    ctx->has_generics |= nominal->parameter_count != 0;
    return true;
}
static bool source_struct_default_functions(SourceContext *ctx, uint32_t *next) {
    for (uint32_t m = 0; m < (uint32_t) ctx->graph->spec_count; ++m) {
        for (SourceName *symbol = ctx->names[m]; symbol; symbol = symbol->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (symbol->kind != SOURCE_NOMINAL || symbol->checked_library ||
                xir_native_opaque_storage(ctx->nominals.declarations[symbol->index].native.native_id) || !symbol->node || (source_item(ctx, symbol->node) != XR_HIR_DEF_STRUCT && source_item(ctx, symbol->node) != XR_HIR_DEF_CLASS)) continue;
            SourceClassDeclForm decl = source_class_decl_form(ctx, symbol->node);
            const XrXirNominalDeclaration *nominal = &ctx->nominals.declarations[symbol->index];
            uint32_t prefix=nominal->parent?ctx->nominals.declarations[nominal->parent-1].field_count:0;
            for (uint32_t own = 0; own < (uint32_t)decl.field_count; ++own) {
                uint32_t f=prefix+own;SourceNode *node = decl.fields[own];
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (!source_field_decl_form(ctx, node).initializer) continue;
                if (*next >= ctx->first_closure)
                    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "field initializer function range exhausted");
                uint32_t index = (*next)++;
                ctx->functions[index] = (XrXirFunction) {"$field_default", 14, NULL, 0,
                    nominal->fields[f].type, NULL, 0, NULL, 0, NULL, 0, XR_XIR_UNIT,0,NULL,0,NULL};
                ctx->bodies[index].infer_errors = ctx->bodies[index].infer_initializer = true;
                ctx->bodies[index].node = node; ctx->bodies[index].module = m;
                if (!source_nominal_function_scope(ctx,index,symbol)) return false;
                ctx->bodies[index].declaration = ctx->nominal_members[symbol->index][f];
                bool visible = nominal->exported && !(nominal->fields[f].flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED));
                ctx->identities[index] = (XrXirFunctionIdentity) {.module = m, .exported = visible,
                    .nominal_owner = symbol->index + 1, .method_kind = XR_XIR_MEMBER_HELPER};
                XrXirTypedNominalFunction origin={0};XrXirTypedNominalFunctionSource producer={index,ctx->bodies[index].declaration};
                XrXirStatus status=xr_xir_typed_body_nominal_function_source(ctx->typed_body,&producer,ctx->request,&origin);
                if(!source_hir_nominal_status(ctx,node,status,"field helper source declaration changed"))return false;
                XrXirTypedNominalFunctionInput input={.declaration=symbol->index,.function=index,.field=f,
                    .kind=XR_XIR_TYPED_NOMINAL_FIELD_DEFAULT,.source=origin};
                if(!source_hir_nominal_status(ctx,node,xr_xir_typed_body_nominal_bind(ctx->typed_body,&input,ctx->request),"field helper binding changed"))return false;
            }
        }
    }
    return true;
}
static bool source_struct_field(SourceContext *ctx,SourceNode *node,XrXirType type,
    const char *name,unsigned write,uint32_t *index,XrXirType *field_type) {
    XrXirTypedPlaceAction base;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_SELECT,.value=type,.type=type,.field=UINT32_MAX},&base)||
        !source_hir_place_emitted(ctx,&base,NULL,ctx->bodies[ctx->function].count))return false;
    XrXirTypedNominalShape shape={0};XrXirTypedNominalInfo info={0};
    if(!source_hir_nominal_shape(ctx,node,base.type,&shape,&info))return false;
    size_t length=source_text_size(ctx,name);if(length>UINT32_MAX)return source_fail(ctx,node,XR_XIR_BUDGET,"field name size exhausted");
    uint32_t field=0;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_nominal_find(ctx->typed_body,shape,(XrXirLiteral){name,(uint32_t)length},ctx->request,&field,&reason);
    /* Values reach a context key only through provide; say so instead of "unknown field". */
    if(status==XR_XIR_BAD_TYPE && source_text_same(ctx,node,name,"set") && source_context_key_type(ctx,type))
        return source_fail(ctx,node,status,"ContextKey has no set; bind a value with provide (key: value) { }");
    if(!source_hir_nominal_status(ctx,node,status,reason))return false;
    if(!xr_xir_field_visible(&ctx->nominals,info.declaration,field,ctx->identities[ctx->function].nominal_owner))
        return source_member_refused(ctx,node,"field",(XrXirLiteral){name,(uint32_t)length},
            xr_xir_field_declarer(&ctx->nominals,info.declaration,field)+1,
            info.fields[field].flags&XR_XIR_FIELD_PRIVATE?XR_XIR_MEMBER_PRIVATE:XR_XIR_MEMBER_PROTECTED);
    XrXirTypedPlaceAction selected;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_SELECT,.value=type,
        .type=info.fields[field].declared,.field=field,.access=write},&selected)||
        !source_hir_place_emitted(ctx,&selected,NULL,ctx->bodies[ctx->function].count))return false;
    XrXirTypedNominalField received={0};if(!source_hir_nominal_field(ctx,node,shape,field,&received))return false;
    XrXirTypedPlaceAction resolved;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_RESOLVED_FIELD,.value=type,
        .type=received.type,.field=field,.access=write},&resolved)||
        !source_hir_place_emitted(ctx,&resolved,NULL,ctx->bodies[ctx->function].count))return false;
    *index=resolved.field;*field_type=resolved.type;
    return source_query_target_token_reference(ctx,node,ctx->nominal_members[info.declaration][field],
        write==3?XR_XIR_SOURCE_READ_WRITE:write?XR_XIR_SOURCE_WRITE:XR_XIR_SOURCE_READ);
}
#include "xxir_source_struct_composition.inc.c"
static bool source_struct_construct(SourceContext *ctx,SourceNode *node,SourceNode *path,
    const char *const *names,SourceNode **values,int field_count,SourceTypeRef **type_args,int type_arg_count,SourceValue *value) {
    SourceName *symbol=NULL,*binding=NULL;
    if(path&&source_is_name(path)) {
        binding=visible_name(ctx,source_variable_form(ctx, path).name);symbol=source_nominal_name(ctx,source_variable_form(ctx, path).name);
    } else if(path&&source_is_member(ctx, path)&&source_member_access_form(ctx, path).object&&
              source_is_name(source_member_access_form(ctx, path).object)) {
        const char *space=source_variable_form(ctx, source_member_access_form(ctx, path).object).name;
        binding=visible_name(ctx,space);
        if(binding&&binding->kind==SOURCE_MODULE)symbol=imported_declaration(ctx,binding,source_member_access_form(ctx, path).name);
        else if(!binding)symbol=source_json_nominal(ctx,space,source_member_access_form(ctx, path).name);
    }
    if(!symbol||symbol->kind!=SOURCE_NOMINAL||symbol->index>=ctx->nominals.count||type_arg_count<0||field_count<0)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,!symbol&&!binding?"E0351: there is no type with this name here":
            "E0352: a struct literal needs the name of a struct");
    XrXirTypedNominalShape shape={0};XrXirTypedNominalInfo info={0};XrXirTypedBodyScope scope={0};
    if(!source_hir_nominal_shape(ctx,node,symbol->type,&shape,&info)||!source_hir_current_scope(ctx,&scope))return false;
    uint32_t explicit_count=0;
    if(field_count && (!names || !values))return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"struct literal components are missing");
    for(int f=0;f<field_count;++f)explicit_count+=names[f]!=NULL;
    XrXirTypedNominalPlan plan={0};const char *reason=NULL;
    XrXirTypedNominalPlanInput input={.shape=shape,.scope=scope,.origin=source_hir_origin(ctx,node,symbol->declaration),
        .count=explicit_count,.kind=XR_XIR_TYPED_NOMINAL_STRUCT_LITERAL,.application_pending=true};
    XrXirStatus status=xr_xir_typed_body_nominal_begin(ctx->typed_body,&input,ctx->request,&plan,&reason);
    if(!source_hir_nominal_status(ctx,node,status,reason))return false;
    XrXirType instance_type;
    if(!source_nominal_apply(ctx,symbol,type_args,(uint32_t)type_arg_count,&instance_type)||
        !source_hir_nominal_shape(ctx,node,instance_type,&shape,&info))return false;
    status=xr_xir_typed_body_nominal_apply(ctx->typed_body,plan,shape,ctx->request,&reason);
    if(!source_hir_nominal_status(ctx,node,status,reason))return false;
    XrXirTypedNominalPool pool=source_hir_nominal_pool(ctx);
    if(!source_struct_components(ctx,node,symbol,shape,plan,names,values,(uint32_t)field_count))return false;
    for(uint32_t f=0;f<info.count;++f) {
        bool missing=false;status=xr_xir_typed_body_nominal_missing(ctx->typed_body,plan,f,ctx->request,&missing,&reason);
        if (!source_hir_nominal_status(ctx, node, status, reason))
            return false;
        if (!missing)
            continue;
        SourceValue field;XrXirTypedBodyUse producer={0};
        if(!source_hir_nominal_helper(ctx,node,instance_type,f,&field,&producer))return false;
        status=xr_xir_typed_body_nominal_supply(ctx->typed_body,plan,&pool,f,(XrXirTypedNominalValue){.type=field.type,.value=field.id,.producer=producer},&reason);
        if(!source_hir_nominal_status(ctx,node,status,reason)||!source_query_target_selected_reference(ctx,source_query_range(ctx,node,NULL),
            (XrXirSourceRange){ctx->module,0,0,0,0},ctx->nominal_members[symbol->index][f],XR_XIR_SOURCE_READ))return false;
    }
    XrXirTypedNominalAction action;status=xr_xir_typed_body_nominal_complete(ctx->typed_body,plan,&pool,&action,&reason);
    return source_hir_nominal_status(ctx,node,status,reason)&&source_query_reference(ctx,path,binding,symbol,XR_XIR_SOURCE_TYPE_USE)&&
        source_hir_nominal_emit(ctx,node,&action,value);
}
static bool source_struct_literal(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    if (source_is(node, XR_HIR_NODE_AGGREGATE)) {
        SourceStructLiteralForm literal = source_struct_literal_form(ctx, node);
        return source_struct_construct(ctx, node, literal.type_path, literal.field_names,
            literal.field_values, literal.field_count, literal.type_args, literal.type_arg_count, value);
    }
    SourceEnumConstructForm literal = source_enum_construct_form(ctx, node);
    return source_struct_construct(ctx, node, literal.type_path, literal.field_names,
        literal.field_values, literal.field_count, NULL, 0, value);
}
static bool source_struct_get_value(SourceContext *ctx, SourceNode *node, SourceValue receiver, SourceValue *value) {
    uint32_t index; XrXirType type;
    if (!source_struct_field(ctx, node, receiver.type, source_member_access_form(ctx, node).name, false, &index, &type)) return false;
    return source_hir_nominal_get(ctx,node,receiver,index,0,value);
}
static SourceNode *source_obligation_field(const SourceContext *ctx, SourceName *owner, XrXirLiteral name);
/* What a class can hold. A field that an instance inherits stands in the class itself. */
static bool source_class_field_fits(SourceContext *ctx,SourceName *owner,XrXirLiteral name,XrXirType type) {
    if (xr_xir_type_span(&ctx->types,type)) return true;
    XrXirStatus status=xr_xir_compile_class_field_verify(&ctx->compile,&ctx->types,type);
    if (status==XR_XIR_OK) return true;
    SourceNode *field=source_obligation_field(ctx,owner,name);
    ctx->module=owner->module;
    return source_fail(ctx,field?field:owner->node,status,status==XR_XIR_BAD_TYPE ?
        "a class field of this type is not supported yet" : "class field capability budget or allocation failed");
}

/* This is a target carrier boundary after collection, not a generic premise.
 * Closed applications use their original ordered arguments. Symbolic fields
 * are proved by the ordinary NOMINAL/FUNCTION proof pass in Checked. */
static bool source_class_carriers(SourceContext *ctx) {
    for (uint32_t t=0;t<ctx->types.count;++t) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirType id=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t);
        if (!xr_xir_type_is_class(&ctx->types,id)) continue;
        XrXirTypedNominalShape shape={0};XrXirTypedNominalInfo info={0};
        if(!source_hir_nominal_shape(ctx,NULL,id,&shape,&info))return false;
        SourceName *symbol=ctx->nominal_sources[info.declaration];
        for (uint32_t f=0;f<info.count;++f) {
            XrXirTypedNominalField received={0};if(!source_hir_nominal_field(ctx,symbol->node,shape,f,&received))return false;
            XrXirType field=received.type;
            if (!source_class_field_fits(ctx,symbol,received.name,field)) return false;
        }
    }
    return true;
}

static bool source_class_field_capabilities(SourceContext *ctx) {
    for (uint32_t d=0;d<ctx->nominals.count;++d) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirNominalDeclaration *decl=&ctx->nominals.declarations[d];
        if (decl->kind!=XR_XIR_NOMINAL_CLASS) continue;
        SourceName *owner=ctx->nominal_sources[d];ctx->module=owner->module;
        for (uint32_t f=0;f<decl->field_count;++f) {
            if (!source_class_field_fits(ctx,owner,decl->fields[f].name,decl->fields[f].type)) return false;
        }
    }
    return true;
}
