/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_class_hierarchy.inc.c - Field-prefix ancestry in one owned nominal pool
 *
 * KEY CONCEPT:
 *   A Base view preserves the actual object and all Derived field obligations.
 */
static bool class_extensible_header(XrXirNominalIdentity base) {
    return base.kind == XR_XIR_NOMINAL_CLASS && !base.arity && !base.native.native_id &&
        !(base.flags & (XR_XIR_NOMINAL_SENDABLE | XR_XIR_NOMINAL_COMPARISONS));
}

/* A derived class repeats the fields of its base class before its own, so a
 * field belongs to the last class of the chain that is long enough to hold it. */
XR_FUNC uint32_t xr_xir_field_declarer(const XrXirNominalTable *table, uint32_t declaration, uint32_t field) {
    for (uint32_t depth = 0; depth < table->count; ++depth) {
        uint32_t parent = nominal_identity_header(table, declaration).parent;
        if (!parent || parent > table->count ||
            field >= nominal_identity_header(table, parent - 1).field_count) break;
        declaration = parent - 1;
    }
    return declaration;
}

static bool class_has_ancestor(const XrXirNominalTable *table, uint32_t child, uint32_t ancestor) {
    for (uint32_t depth = 0; depth < table->count && child && child <= table->count; ++depth) {
        child = nominal_identity_header(table, child - 1).parent;
        if (child == ancestor) return true;
    }
    return false;
}

XR_FUNC bool xr_xir_member_visible(const XrXirNominalTable *table, uint32_t owner,
    XrXirMemberAccess access, uint32_t caller) {
    if (access == XR_XIR_MEMBER_PUBLIC) return true;
    if (!owner || !caller) return false;
    if (caller == owner) return true;
    return access == XR_XIR_MEMBER_PROTECTED && table && class_has_ancestor(table, caller, owner);
}

/* A named import carries the instance methods inherited by that class from
 * exported classes in its own module. It never imports the ancestor itself.
 * The caller still checks the visibility of the member at the use site. */
static bool class_imports_inherited_member(const XrXirDeclarations *scope, const XrXirNominalTable *table,
    uint32_t caller, uint32_t receiver, const XrXirFunctionIdentity *method) {
    if (!scope || !scope->modules || !scope->type_bindings[XR_XIR_BIND_NOMINAL].count ||
        !table || (!table->declarations && !table->identities) || !method ||
        caller >= scope->module_count || method->module >= scope->module_count ||
        xr_xir_module_imports(scope, caller, method->module) ||
        !method->nominal_owner || method->nominal_owner > table->count ||
        method->method_kind != XR_XIR_READ_METHOD ||
        !(method->member_access == XR_XIR_MEMBER_PROTECTED ||
            (method->member_access == XR_XIR_MEMBER_PUBLIC && method->exported))) return false;
    const XrXirNominalIdentity owner = nominal_identity_header(table, method->nominal_owner - 1);
    if (owner.kind != XR_XIR_NOMINAL_CLASS || !owner.exported) return false;
    const XrXirTypeBindings *bindings = &scope->type_bindings[XR_XIR_BIND_NOMINAL];
    for (uint32_t i = xr_xir_first_type_import(bindings, caller); i < bindings->count; ++i) {
        const XrXirTypeBinding *row = &bindings->rows[i];
        if (row->module != caller) break;
        if ((row->role != XR_XIR_TYPE_SELECT && row->role != XR_XIR_TYPE_QUALIFY) ||
            row->owner != method->module || row->declaration >= table->count) continue;
        const XrXirNominalIdentity type = nominal_identity_header(table, row->declaration);
        if (type.kind != XR_XIR_NOMINAL_CLASS || !type.exported) continue;
        const uint32_t imported = row->declaration + 1;
        if (receiver && receiver != imported && !class_has_ancestor(table, receiver, imported)) continue;
        if (class_has_ancestor(table, imported, method->nominal_owner)) return true;
    }
    return false;
}

XR_FUNC bool xr_xir_imports_inherited_method(const XrXirDeclarations *scope, const XrXirNominalTable *table,
    uint32_t caller, uint32_t receiver, const XrXirFunctionIdentity *method) {
    return receiver && class_imports_inherited_member(scope, table, caller, receiver, method);
}

/* A default instruction names a declaration and parameter, with no receiver.
 * The imported class must inherit that declaration. The method call verifies
 * its own receiver independently. */
XR_FUNC bool xr_xir_imports_inherited_default(const XrXirDeclarations *scope, const XrXirNominalTable *table,
    uint32_t caller, const XrXirFunctionIdentity *method) {
    return class_imports_inherited_member(scope, table, caller, 0, method);
}

XR_FUNC bool xr_xir_field_visible(const XrXirNominalTable *table, uint32_t declaration,
    uint32_t field, uint32_t caller) {
    uint32_t flags = nominal_identity_field(table, declaration, field).flags;
    XrXirMemberAccess access = flags & XR_XIR_FIELD_PRIVATE ? XR_XIR_MEMBER_PRIVATE :
        flags & XR_XIR_FIELD_PROTECTED ? XR_XIR_MEMBER_PROTECTED : XR_XIR_MEMBER_PUBLIC;
    return access == XR_XIR_MEMBER_PUBLIC ||
        xr_xir_member_visible(table, xr_xir_field_declarer(table, declaration, field) + 1, access, caller);
}

static XrXirStatus class_hierarchy_prefix(const XrXirNominalTable *table,
    uint32_t child,uint32_t parent,XrCompileRequestControl *control,uint32_t *steps) {
    XrXirNominalIdentity derived=nominal_identity_header(table,child);
    XrXirNominalIdentity base=nominal_identity_header(table,parent);
    if (derived.kind!=XR_XIR_NOMINAL_CLASS || derived.arity || derived.native.native_id ||
        !class_extensible_header(base) || derived.field_count<base.field_count) return XR_XIR_BAD_TYPE;
    if (!(base.flags & XR_XIR_NOMINAL_OPEN)) {
        if (!base.module.bytes || !derived.module.bytes || !base.module.length)
            return XR_XIR_BAD_STRUCTURE;
        if (base.module.length != derived.module.length) return XR_XIR_BAD_TYPE;
        int order = 0;
        XrXirStatus status = xir_receive_compare(control, base.module.bytes, derived.module.bytes,
            base.module.length, &order);
        if (status != XR_XIR_OK) return status;
        if (order) return XR_XIR_BAD_TYPE;
    }
    for(uint32_t f=0;f<base.field_count;++f) {
        XrXirStatus status=xir_receive_step(control,steps);if(status!=XR_XIR_OK)return status;
        XrXirNominalFieldIdentity a=nominal_identity_field(table,child,f);
        XrXirNominalFieldIdentity b=nominal_identity_field(table,parent,f);
        if (a.flags!=b.flags || a.name.length!=b.name.length ||
            memcmp(a.name.bytes,b.name.bytes,a.name.length)) return XR_XIR_BAD_STRUCTURE;
        if(table->declarations && table->declarations[child].fields[f].type!=
            table->declarations[parent].fields[f].type) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}
static XrXirStatus class_hierarchy_instances(const XrXirTypes *types,uint32_t declaration,
    uint32_t parent,XrCompileRequestControl *control,uint32_t *steps) {
    for(uint32_t i=0;i<types->count;++i) {
        XrXirStatus status=xir_receive_step(control,steps);if(status!=XR_XIR_OK)return status;
        const XrXirTypeNode *child=&types->nodes[i];
        if(child->kind!=XR_XIR_TYPE_NOMINAL || child->nominal.declaration!=declaration)continue;
        bool found=false;
        for(uint32_t p=0;p<types->count;++p) {
            status=xir_receive_step(control,steps);if(status!=XR_XIR_OK)return status;
            const XrXirTypeNode *base=&types->nodes[p];
            if(base->kind!=XR_XIR_TYPE_NOMINAL || base->nominal.declaration!=parent)continue;
            if(child->nominal.argument_count || base->nominal.argument_count ||
                child->nominal.field_count<base->nominal.field_count)return XR_XIR_BAD_TYPE;
            for(uint32_t f=0;f<base->nominal.field_count;++f) {
                status=xir_receive_step(control,steps);if(status!=XR_XIR_OK)return status;
                if(child->nominal.fields[f]!=base->nominal.fields[f])return XR_XIR_BAD_TYPE;
            }
            found=true;
        }
        if(!found)return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_hierarchy_verify(const XrXirCompileContext *context,
    const XrXirTypes *types,XrCompileRequestControl *control) {
    if(!xir_compile_context_valid(context))return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    const XrXirNominalTable *table=types?types->nominals:NULL;
    if(!table)return XR_XIR_OK;
    if((!!table->declarations==!!table->identities) || !table->count ||
        (types->count && !types->nodes))return XR_XIR_BAD_STRUCTURE;
    uint32_t steps=0;
    for(uint32_t d=0;d<table->count;++d) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        XrXirNominalIdentity child=nominal_identity_header(table,d);
        if (child.kind == XR_XIR_NOMINAL_CLASS && (child.flags & XR_XIR_NOMINAL_OPEN) &&
            (!child.exported || !class_extensible_header(child))) return XR_XIR_BAD_TYPE;
        if(!child.parent)continue;
        if(child.parent>table->count || child.parent==d+1)return XR_XIR_BAD_STRUCTURE;
        status=class_hierarchy_prefix(table,d,child.parent-1,control,&steps);
        if(status!=XR_XIR_OK)return status;
        uint32_t parent=child.parent;
        for(uint32_t depth=0;parent;++depth) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            if(depth>=table->count || parent>table->count || parent==d+1)return XR_XIR_BAD_STRUCTURE;
            parent=nominal_identity_header(table,parent-1).parent;
        }
        status=class_hierarchy_instances(types,d,child.parent-1,control,&steps);
        if(status!=XR_XIR_OK)return status;
    }
    return XR_XIR_OK;
}
XR_FUNC bool xr_xir_class_is_subtype(const XrXirTypes *types,XrXirType actual,XrXirType expected) {
    const XrXirTypeNode *child=xr_xir_type_node(types,actual),*base=xr_xir_type_node(types,expected);
    if(!child || !base || !xr_xir_type_is_class(types,actual) || !xr_xir_type_is_class(types,expected))return false;
    if(actual==expected)return true;
    const XrXirNominalTable *table=types->nominals;
    if(child->nominal.argument_count || base->nominal.argument_count ||
        child->nominal.field_count<base->nominal.field_count)return false;
    for(uint32_t f=0;f<base->nominal.field_count;++f)
        if(child->nominal.fields[f]!=base->nominal.fields[f])return false;
    uint32_t declaration=child->nominal.declaration;
    for(uint32_t depth=0;depth<table->count;++depth) {
        if(declaration>=table->count)return false;
        uint32_t parent=nominal_identity_header(table,declaration).parent;
        if(!parent)return false;
        declaration=parent-1;
        if(declaration==base->nominal.declaration)return true;
    }
    return false;
}

XR_FUNC XrXirStatus xir_compile_class_common_base(const XrXirTypes *types,XrXirType left,
    XrXirType right,XrXirType *output,XrCompileRequestControl *control) {
    if(!output)return XR_XIR_BAD_STRUCTURE;
    *output=XR_XIR_UNIT;
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    if(!xr_xir_type_is_class(types,left) || !xr_xir_type_is_class(types,right))return XR_XIR_BAD_TYPE;
    uint32_t steps=0;XrXirType candidate=left;
    for(uint32_t depth=0;depth<types->nominals->count;++depth) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(xr_xir_class_is_subtype(types,right,candidate)) {*output=candidate;return XR_XIR_OK;}
        const XrXirTypeNode *node=xr_xir_type_node(types,candidate);
        uint32_t parent=nominal_identity_header(types->nominals,node->nominal.declaration).parent;
        if(!parent || parent>types->nominals->count)return XR_XIR_BAD_TYPE;
        candidate=XR_XIR_UNIT;
        for(uint32_t t=0;t<types->count;++t) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            const XrXirTypeNode *base=&types->nodes[t];
            if(base->kind!=XR_XIR_TYPE_NOMINAL || base->nominal.declaration!=parent-1 ||
                base->nominal.argument_count || base->parameter_span)continue;
            if(candidate!=XR_XIR_UNIT)return XR_XIR_BAD_STRUCTURE;
            candidate=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t);
        }
        if(candidate==XR_XIR_UNIT)return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_BAD_STRUCTURE;
}
