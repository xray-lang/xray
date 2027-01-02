/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_class_fields.inc.c - Definition-owned parent field prefixes
 *
 * KEY CONCEPT:
 *   Parent fields keep their original query identity and complete type projection.
 */
typedef struct SourceFieldBuild {
    SourceName *symbol;
    SourceClassDeclForm *syntax;
    uint32_t prefix;
    XrXirNominalField *fields;
    XrXirType *types;
    uint32_t *members;
} SourceFieldBuild;
typedef struct SourceFieldFrame { SourceName *symbol,*parent; } SourceFieldFrame;
/* Say who may use a member, because a name that exists and is refused is
 * otherwise hard to tell from one that is missing. */
static bool source_member_refused(SourceContext *ctx,SourceNode *node,const char *kind,
    XrXirLiteral name,uint32_t owner,XrXirMemberAccess access) {
    const XrXirNominalDeclaration *declarer=&ctx->nominals.declarations[owner-1];
    const bool inherited=access==XR_XIR_MEMBER_PROTECTED && declarer->kind==XR_XIR_NOMINAL_CLASS;
    char message[sizeof(ctx->diagnostic.message)];
    if(source_format(ctx,message,sizeof(message),"E0377: %s '%.*s' is %s: only '%.*s' %s use it",kind,
            (int)name.length,(const char *)name.bytes,access==XR_XIR_MEMBER_PROTECTED?"protected":"private",
            (int)declarer->name.length,(const char *)declarer->name.bytes,
            inherited?"and the classes that extend it can":"itself can")!=XR_DIAG_OK)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0377: this member is not public");
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
}
static bool source_method_visible(const SourceContext *ctx,const XrXirFunctionIdentity *method) {
    return xr_xir_member_visible(&ctx->nominals,method->nominal_owner,
        (XrXirMemberAccess)method->member_access,ctx->identities[ctx->function].nominal_owner);
}
static bool source_method_refused(SourceContext *ctx,SourceNode *node,const SourceName *method) {
    const XrXirFunctionIdentity *identity=&ctx->identities[method->index];
    const XrXirFunction *function=&ctx->functions[method->index];
    return source_member_refused(ctx,node,identity->method_kind==XR_XIR_STATIC_METHOD?"static method":"method",
        (XrXirLiteral){function->name,function->name_length},identity->nominal_owner,
        (XrXirMemberAccess)identity->member_access);
}
/* Say which property of the parent stands against inheritance. */
/* Where a class names what it extends, or no place at all. */
static XrHirSpan source_class_base_site(SourceContext *ctx, const SourceName *symbol) {
    const XrHirSyntaxId clause = source_item_signature(ctx, symbol->node)->base;
    const XrHirTypeSyntax *site = clause ? &ctx->tree->view.types[clause - 1] : NULL;
    return site ? (XrHirSpan){site->line, site->column, 0, 0} : (XrHirSpan){0};
}
/* Fails where a class names what it extends. */
static bool source_class_base_refused(SourceContext *ctx, const SourceName *symbol, const char *message) {
    const XrHirSpan site = source_class_base_site(ctx, symbol);
    return source_fail_position(ctx, symbol->node, (int)site.line, (int)site.column, XR_XIR_BAD_TYPE, message);
}
static bool source_class_parent_open(SourceContext *ctx, SourceName *symbol, uint32_t parent) {
    const XrXirNominalDeclaration *base = &ctx->nominals.declarations[parent];
    if (base->kind != XR_XIR_NOMINAL_CLASS)
        return source_fail(ctx, symbol->node, XR_XIR_BAD_TYPE, "E0350: a class can only extend another class");
    const SourceName *owner = ctx->nominal_sources[parent];
    if (!owner || owner->module >= (uint32_t)ctx->graph->spec_count)
        return source_fail(ctx, symbol->node, XR_XIR_BAD_STRUCTURE, "the parent class has no declaring module");
    const XrModuleSpec *module = &ctx->graph->specs[owner->module];
    const bool library = module->authority.kind == XR_MODULE_IDENTITY_STDLIB ||
                         module->authority.kind == XR_MODULE_IDENTITY_PACKAGE || owner->checked_library;
    const bool can_extend = xr_hir_class_can_extend(owner->module == symbol->module,
        (base->flags & XR_XIR_NOMINAL_OPEN) != 0);
    /* Clients cannot change a closed library class. For editable parents a
     * comparison rules out inheritance even if the author adds 'open'. */
    if (owner->node && (can_extend || !library)) {
        const char *refusal = xr_hir_comparison_parent_refusal(source_definition(ctx, owner->node));
        if (refusal)
            return source_class_base_refused(ctx, symbol, refusal);
    }
    if (!can_extend) {
        char text[sizeof(ctx->diagnostic.message)];
        const char *message = text;
        int size = (int)base->name.length;
        const char *name = (const char *)base->name.bytes;
        const char *closed = library || !owner->node ? NULL :
            source_class_open_reason(ctx, owner->node, (base->flags & XR_XIR_NOMINAL_SENDABLE) != 0);
        if (closed) {
            if (source_format(ctx, text, sizeof(text), "E0350: class '%.*s' cannot be extended here because %s", size, name,
                    closed) != XR_DIAG_OK)
                message = "E0350: this class cannot be extended here";
        } else if (library) {
            if (source_format(ctx, text, sizeof(text),
                    "E0350: the library does not open class '%.*s' for inheritance. "
                    "Store a '%.*s' in a field and write your own methods", size, name, size, name) != XR_DIAG_OK)
                message = "E0350: the library does not open this class for inheritance. "
                          "Store it in a field and write your own methods";
        } else {
            const char *path = module->source_path ? module->source_path : module->logical_path;
            if (!path) path = module->canonical;
            if (!path) return source_fail(ctx, symbol->node, XR_XIR_BAD_STRUCTURE, "the parent class has no file");
            const char *file = path;
            for (const char *at = path; *at; ++at)
                if (*at == '/' || *at == '\\') file = at + 1;
            /* Keep the diagnostic and its remedy even if quoting the parent
             * twice would exceed the buffer. Never split a UTF-8 name. */
            if (source_format(ctx, text, sizeof(text),
                    "E0350: class '%.*s' can only be extended in '%s'. "
                    "To extend it here, declare it as 'export open class %.*s'", size, name, file, size, name) != XR_DIAG_OK &&
                source_format(ctx, text, sizeof(text),
                    "E0350: class '%.*s' can only be extended in '%s'. "
                    "To extend it here, use 'export open class'", size, name, file) != XR_DIAG_OK &&
                source_format(ctx, text, sizeof(text),
                    "E0350: this class can only be extended in '%s'. "
                    "To extend it here, use 'export open class'", file) != XR_DIAG_OK)
                message = "E0350: this class can only be extended in its declaring file. "
                          "To extend it here, use 'export open class'";
        }
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        const XrHirSyntaxId clause = source_item_signature(ctx, symbol->node)->base;
        const XrHirTypeSyntax *site = clause ? &ctx->tree->view.types[clause - 1] : NULL;
        const bool apart = site && site->line && (int)site->line != source_span(ctx, symbol->node).line;
        source_fail_position(ctx, symbol->node, apart ? (int)site->line : 0, apart ? (int)site->column : 0,
            XR_XIR_BAD_TYPE, message);
        if (owner->node && !closed) ctx->diagnostic.fix = source_fix_open(ctx, source_definition(ctx, owner->node));
        return false;
    }
    const char *reason = base->native.native_id ? "a class of the runtime cannot be extended" :
        xr_hir_class_open_refusal(base->parameter_count != 0, (base->flags & XR_XIR_NOMINAL_SENDABLE) != 0, false);
    return !reason || source_fail(ctx, symbol->node, XR_XIR_BAD_TYPE, reason);
}
static SourceTypeScope source_class_scope(const SourceName *symbol,const SourceClassDeclForm *syntax) {
    return (SourceTypeScope){true,symbol->node,syntax->type_params,(uint32_t)syntax->type_param_count,0};
}
static SourceName *source_class_parent(SourceContext *ctx,SourceName *symbol,SourceClassDeclForm *syntax) {
    if(!syntax->super_name)return NULL;
    SourceName *parent=NULL;
    const SourceTypeScope saved=ctx->type_scope;
    ctx->type_scope=source_class_scope(symbol,syntax);
    if(syntax->super_module) {
        SourceName *module=visible_name(ctx,syntax->super_module);
        const bool healthy=ctx->diagnostic.status==XR_XIR_OK;
        if(module && module->kind==SOURCE_MODULE)parent=imported_declaration(ctx,module,syntax->super_name);
        const XrHirSpan site=source_class_base_site(ctx,symbol);
        if(healthy && ctx->diagnostic.status!=XR_XIR_OK && site.line) {
            ctx->diagnostic.line=(int)site.line;
            ctx->diagnostic.column=(int)site.column;
        }
    } else parent=source_nominal_name(ctx,syntax->super_name);
    ctx->type_scope=saved;
    if(!parent || parent->kind!=SOURCE_NOMINAL || parent->index>=ctx->nominals.count) {
        /* A module that keeps the name to itself is reported by now. */
        const bool failed=ctx->diagnostic.status!=XR_XIR_OK;
        char message[256];
        snprintf(message,sizeof(message),"E0351: there is no class with this name here to extend: `%.80s`",syntax->super_name);
        source_class_base_refused(ctx,symbol,message);
        if(!failed && syntax->super_module)ctx->diagnostic.fix=source_fix_library(ctx,symbol->module,syntax->super_module);
        return NULL;
    }
    return source_class_parent_open(ctx,symbol,parent->index)?parent:NULL;
}
/* The name may be private to a class that this one never shows, so say whose it is. */
static bool source_field_hides(SourceContext *ctx,SourceNode *node,uint32_t declaration,uint32_t prior,const char *name) {
    const XrXirNominalDeclaration *base=&ctx->nominals.declarations[xr_xir_field_declarer(&ctx->nominals,declaration,prior)];
    char message[sizeof(ctx->diagnostic.message)];
    if(source_format(ctx,message,sizeof(message),
            "E0374: a derived field cannot hide an inherited member: '%.*s' already has a field '%s'",
            (int)base->name.length,(const char *)base->name.bytes,name)!=XR_DIAG_OK)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0374: a derived field cannot hide an inherited member");
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
}
static bool source_field_build_rows(SourceContext *ctx,SourceFieldBuild *build) {
    SourceName *symbol=build->symbol;SourceClassDeclForm *syntax=build->syntax;
    for(uint32_t own=0;own<(uint32_t)syntax->field_count;++own) {
        SourceNode *node=syntax->fields[own];uint32_t f=build->prefix+own;
        if(source_item(ctx, node) != XR_HIR_DEF_FIELD)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"field declaration is missing");
        SourceFieldDeclForm field = source_field_decl_form(ctx, node);
        if(!field.field_type || field.is_static || field.is_flexible)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this form of field declaration is not supported");
        if(!source_stored_type(ctx,field.field_type,&build->types[f]) || build->types[f]==XR_XIR_UNIT)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a field cannot have this type");
        if(source_type_holds_pointer(ctx,build->types[f]))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a field that holds a pointer is not supported yet");
        const XrXirNominalDeclaration *record=&ctx->nominals.declarations[symbol->index];
        const bool shared=record->kind==XR_XIR_NOMINAL_CLASS && (record->flags&XR_XIR_NOMINAL_SENDABLE);
        if(field.is_unsafe && (!shared || !field.is_private || field.is_const ||
            ctx->graph->specs[ctx->module].authority.kind!=XR_MODULE_IDENTITY_STDLIB))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"unsafe marks a private field that changes, in a Sendable class of the standard library");
        build->fields[f]=(XrXirNominalField){{field.name,(uint32_t)source_text_size(ctx,field.name)},build->types[f],
            (field.is_private?XR_XIR_FIELD_PRIVATE:0)|(field.is_protected?XR_XIR_FIELD_PROTECTED:0)|
            (field.is_const || (shared && !field.is_unsafe)?0:XR_XIR_FIELD_MUTABLE)};
        for(uint32_t prior=0;prior<build->prefix;++prior)
            if(build->fields[f].name.length==build->fields[prior].name.length &&
                source_span_same(ctx,node,field.name,build->fields[prior].name.bytes,
                    build->fields[prior].name.length))
                return source_field_hides(ctx,node,symbol->index,prior,field.name);
        SourceName member={0};member.name=source_owned_text(ctx,field.name);member.node=node;
        if(!member.name)return false;
        member.type=build->types[f];member.mutable=(build->fields[f].flags&XR_XIR_FIELD_MUTABLE)!=0;
        if(!source_query_declare(ctx,&member,XR_XIR_SOURCE_MEMBER,symbol->declaration,
            source_query_range(ctx,node,field.name)))return false;
        source_query_binding_type(ctx,&member);build->members[f]=member.declaration;
    }
    return true;
}
static bool source_nominal_field_rows(SourceContext *ctx,SourceFieldFrame frame,uint8_t *state) {
    SourceName *symbol=frame.symbol,*parent=frame.parent;
    ctx->module=symbol->module;ctx->function=symbol->module;
    SourceClassDeclForm syntax = source_class_decl_form(ctx, symbol->node);
    uint32_t prefix=0;
    if(parent) {
        XrXirNominalDeclaration base=ctx->nominals.declarations[parent->index];prefix=base.field_count;
        ((XrXirNominalDeclaration *)ctx->nominals.declarations)[symbol->index].parent=parent->index+1;
    }
    ctx->module=symbol->module;ctx->function=symbol->module;
    if((uint32_t)syntax.field_count>UINT32_MAX-prefix)return source_fail(ctx,symbol->node,XR_XIR_BUDGET,"inherited field count exhausted");
    uint32_t total=prefix+(uint32_t)syntax.field_count;
    SourceFieldBuild build={symbol,&syntax,prefix,total?source_alloc(ctx,total,sizeof(*build.fields)):NULL,
        total?source_alloc(ctx,total,sizeof(*build.types)):NULL,total?source_alloc(ctx,total,sizeof(*build.members)):NULL};
    if(total && (!build.fields || !build.types || !build.members))return false;
    if(parent)for(uint32_t f=0;f<prefix;++f) {
        build.fields[f]=ctx->nominals.declarations[parent->index].fields[f];build.types[f]=build.fields[f].type;
        build.members[f]=ctx->nominal_members[parent->index][f];
    }
    XrXirNominalDeclaration *record=(XrXirNominalDeclaration *)&ctx->nominals.declarations[symbol->index];
    record->fields=build.fields;record->field_count=total;ctx->nominal_members[symbol->index]=build.members;
    SourceTypeScope saved=ctx->type_scope;
    ctx->type_scope=source_class_scope(symbol,&syntax);
    bool ok=source_field_build_rows(ctx,&build);ctx->type_scope=saved;
    if(!ok)return false;
    XrXirTypeNode *type=(XrXirTypeNode *)&ctx->types.nodes[(uint32_t)symbol->type-XR_XIR_CONSTRUCTED_TYPE_BASE];
    type->nominal.fields=build.types;type->nominal.field_count=total;state[symbol->index]=2;return true;
}
static bool source_nominal_fields(SourceContext *ctx,SourceName *symbol,uint8_t *state,
    SourceFieldFrame *stack,uint32_t count) {
    uint32_t depth=0;
    while(symbol && !symbol->checked_library) {
        if(symbol->index>=count)return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"field declaration owner changed");
        if(state[symbol->index]==2)break;
        if(state[symbol->index] || depth==count)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_TYPE,"class ancestry contains a cycle");
        if(!source_request_poll(ctx,symbol->node))return false;
        state[symbol->index]=1;ctx->module=symbol->module;ctx->function=symbol->module;
        SourceName *parent=NULL;
        if(source_item(ctx, symbol->node) == XR_HIR_DEF_CLASS && source_class_decl_form(ctx, symbol->node).super_name) {
            SourceClassDeclForm derived=source_class_decl_form(ctx, symbol->node);
            parent=source_class_parent(ctx,symbol,&derived);
            if(!parent)return false;
        }
        stack[depth++]=(SourceFieldFrame){symbol,parent};symbol=parent;
    }
    while(depth) {
        if(!source_request_poll(ctx,stack[depth-1].symbol->node) ||
            !source_nominal_field_rows(ctx,stack[--depth],state))return false;
    }
    return true;
}
