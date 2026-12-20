/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_method.inc.c - Module-owned virtual slot target observations
 *
 * KEY CONCEPT:
 *   The actual receiver chooses a target only inside a verified declaration chain.
 */
#include "../base/xhash.h"

static uint32_t class_method_parent(const XrXirNominalTable *table,uint32_t owner) {
    return table->declarations?table->declarations[owner].parent:table->identities[owner].parent;
}
static bool class_method_name(const XirClassMethodSignature *a,const XirClassMethodSignature *b) {
    return a->name && b->name && a->name_length==b->name_length && !memcmp(a->name,b->name,a->name_length);
}
static XrXirStatus class_method_header(const XirClassMethodRead *input,uint32_t entry,XirClassMethodSignature *out) {
    if(!input || !input->domain || !input->owner || !input->signature || !out ||
        !input->domain->declarations || !input->domain->declarations->functions ||
        !input->domain->types || !input->domain->types->nominals || entry>=input->domain->function_count)
        return XR_XIR_BAD_STRUCTURE;
    return input->signature(input->owner,entry,out);
}
static XrXirStatus class_method_entry(const XirClassMethodRead *input,uint32_t entry,XirClassMethodSignature *out) {
    XrXirStatus status=class_method_header(input,entry,out);if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;const XrXirTypes *types=domain->types;
    const XrXirFunctionIdentity *identity=&domain->declarations->functions[entry];
    const XrXirNominalTable *table=types->nominals;
    if(!identity->nominal_owner || identity->nominal_owner>table->count ||
        identity->method_kind!=XR_XIR_READ_METHOD || identity->member_access!=XR_XIR_MEMBER_PUBLIC ||
        identity->cleanup_owner || identity->native_callable || identity->test_role ||
        (identity->promises&(XR_XIR_FUNCTION_GENERATOR|XR_XIR_FUNCTION_REST)) ||
        !out->parameter_count || !out->parameters ||
        (out->consume_parameter_count && (!out->consume_parameters || !out->consume_parameters[0])))return XR_XIR_BAD_TYPE;
    const XrXirTypeNode *receiver=xr_xir_type_node(types,out->parameters[0]);uint32_t d=identity->nominal_owner-1;
    uint32_t kind=table->declarations?table->declarations[d].kind:table->identities[d].kind;
    uint32_t arity=table->declarations?table->declarations[d].parameter_count:table->identities[d].arity;
    uint32_t native=table->declarations?table->declarations[d].native.native_id:table->identities[d].native.native_id;
    /* Only the method's own type parameters make it generic. Its type-argument
     * pool serves the generic call sites in its body and is no dispatch fact. */
    if(kind!=XR_XIR_NOMINAL_CLASS || arity || native || !receiver || receiver->kind!=XR_XIR_TYPE_NOMINAL ||
        receiver->nominal.declaration!=d || receiver->nominal.argument_count || receiver->parameter_span ||
        (domain->generics && domain->generics[entry].parameter_count))return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}
static XrXirStatus class_method_override(const XirClassMethodRead *input,uint32_t derived,uint32_t base) {
    XirClassMethodSignature a={0},b={0};XrXirStatus status=class_method_entry(input,derived,&a);
    if(status==XR_XIR_OK)status=class_method_entry(input,base,&b);
    if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;
    if(!class_method_name(&a,&b) || a.parameter_count!=b.parameter_count || a.result!=b.result ||
        a.consume_parameter_count!=b.consume_parameter_count || a.escaping_parameter_count!=b.escaping_parameter_count ||
        !xr_xir_class_is_subtype(domain->types,a.parameters[0],b.parameters[0]) ||
        !xr_xir_error_bound_accepts(domain->types,a.error_type,b.error_type))return XR_XIR_BAD_TYPE;
    for(uint32_t p=1;p<a.parameter_count;++p)if(a.parameters[p]!=b.parameters[p])return XR_XIR_BAD_TYPE;
    for(uint32_t p=0;p<a.consume_parameter_count;++p)if(a.consume_parameters[p]!=b.consume_parameters[p])return XR_XIR_BAD_TYPE;
    for(uint32_t p=0;p<a.escaping_parameter_count;++p)if(a.escaping_parameters[p]!=b.escaping_parameters[p])return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}
static XrXirStatus class_method_index_find(const XirClassMethodIndex *index, uint32_t owner,
    const XirClassMethodSignature *anchor, uint32_t *output, XrCompileRequestControl *control);

static XrXirStatus class_method_select_read(const XirClassMethodRead *input, const XirClassMethodIndex *index,
    uint32_t slot,XrXirType actual,XirClassMethodTarget *output,XrCompileRequestControl *control) {
    if(!output)return XR_XIR_BAD_STRUCTURE;
    *output=(XirClassMethodTarget){0};
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    XirClassMethodSignature anchor={0};status=class_method_entry(input,slot,&anchor);if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;
    if(!xr_xir_class_is_subtype(domain->types,actual,anchor.parameters[0]))return XR_XIR_BAD_TYPE;
    uint32_t owner=xr_xir_type_node(domain->types,actual)->nominal.declaration;
    const XrXirNominalTable *table=domain->types->nominals;
    const XrXirFunctionIdentity *identities=domain->declarations->functions;
    uint32_t selected=UINT32_MAX,previous=UINT32_MAX,steps=0;XrXirType receiver=XR_XIR_UNIT;
    for(uint32_t depth=0;depth<table->count;++depth) {
        uint32_t found=UINT32_MAX;
        if (index) {
            status = class_method_index_find(index, owner + 1, &anchor, &found, control);
            if (status != XR_XIR_OK) return status;
        } else for(uint32_t f=0;f<domain->function_count;++f) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            if(identities[f].nominal_owner!=owner+1)continue;
            XirClassMethodSignature method={0};status=class_method_header(input,f,&method);if(status!=XR_XIR_OK)return status;
            if(!class_method_name(&method,&anchor))continue;
            if(found!=UINT32_MAX)return XR_XIR_BAD_STRUCTURE;
            found=f;
        }
        if(found!=UINT32_MAX) {
            status=class_method_override(input,found,slot);if(status!=XR_XIR_OK)return status;
            if(found!=slot && !(identities[found].promises&XR_XIR_FUNCTION_OVERRIDE))return XR_XIR_BAD_TYPE;
            if(selected==UINT32_MAX) {
                XirClassMethodSignature method={0};status=class_method_header(input,found,&method);
                if(status!=XR_XIR_OK)return status;
                receiver=method.parameters[0];
            }
            if(previous!=UINT32_MAX) {status=class_method_override(input,previous,found);if(status!=XR_XIR_OK)return status;}
            previous=found;if(selected==UINT32_MAX)selected=found;
        }
        if(owner+1==identities[slot].nominal_owner) {
            if(found!=slot || selected==UINT32_MAX)return XR_XIR_BAD_STRUCTURE;
            *output=(XirClassMethodTarget){selected,receiver};return XR_XIR_OK;
        }
        uint32_t parent=class_method_parent(table,owner);if(!parent || parent>table->count)return XR_XIR_BAD_TYPE;
        owner=parent-1;
    }
    return XR_XIR_BAD_STRUCTURE;
}
XR_FUNC XrXirStatus xir_compile_class_method_select_read(const XirClassMethodRead *input,
    uint32_t slot,XrXirType actual,XirClassMethodTarget *output,XrCompileRequestControl *control) {
    return class_method_select_read(input, NULL, slot, actual, output, control);
}
static XrXirStatus class_method_candidates_read(const XirClassMethodRead *input,
    const XirClassMethodIndex *index, XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control) {
    if(!visit)return XR_XIR_BAD_STRUCTURE;
    XirClassMethodTarget initial={0};
    XrXirStatus status=class_method_select_read(input,index,slot,static_receiver,&initial,control);
    if(status==XR_XIR_OK)status=visit(owner,&initial);
    if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;XirClassMethodSignature anchor={0};
    status=class_method_entry(input,slot,&anchor);if(status!=XR_XIR_OK)return status;
    uint32_t steps=0;
    for(uint32_t f=0;f<domain->function_count;++f) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        const XrXirFunctionIdentity *identity=&domain->declarations->functions[f];
        if(f==initial.function || identity->method_kind!=XR_XIR_READ_METHOD)continue;
        XirClassMethodSignature function={0};status=class_method_header(input,f,&function);if(status!=XR_XIR_OK)return status;
        if(!class_method_name(&function,&anchor) || !function.parameter_count || !function.parameters ||
            !xr_xir_class_is_subtype(domain->types,function.parameters[0],static_receiver))continue;
        XirClassMethodTarget target={0};
        status=class_method_select_read(input,index,slot,function.parameters[0],&target,control);
        if(status!=XR_XIR_OK)return status;
        if(target.function!=f)return XR_XIR_BAD_STRUCTURE;
        status=visit(owner,&target);if(status!=XR_XIR_OK)return status;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_method_candidates_read(const XirClassMethodRead *input,
    XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control) {
    return class_method_candidates_read(input, NULL, static_receiver, slot, visit, owner, control);
}
static XrXirStatus class_method_module_header(const void *owner,uint32_t entry,XirClassMethodSignature *output) {
    const XrXirModule *module=owner;
    if(!module || !module->functions || entry>=module->function_count || !output)return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[entry];
    *output=(XirClassMethodSignature){function->name,function->name_length,function->parameters,function->parameter_count,
        function->result,function->error_type,function->consume_parameters,function->consume_parameter_count,function->escaping_parameter_count,function->escaping_parameters};return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_method_candidates(const XrXirModule *module,
    XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,void *owner,XrCompileRequestControl *control) {
    XirMetadataDomain domain=xir_metadata_domain_from_module(module);
    XirClassMethodRead input={&domain,module,class_method_module_header};
    return xir_compile_class_method_candidates_read(&input,static_receiver,slot,visit,owner,control);
}
XR_FUNC XrXirStatus xir_compile_class_method_binding(const XrXirModule *module, uint32_t caller, uint32_t instruction,
    XirClassMethodSite *site, XrCompileRequestControl *control) {
    if(!site)return XR_XIR_BAD_STRUCTURE;
    *site=(XirClassMethodSite){0};
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    if(!module || !module->functions || caller>=module->function_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[caller];
    if(!function->instructions || instruction>=function->instruction_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *op=&function->instructions[instruction];
    if(op->op!=XR_XIR_CLASS_METHOD_REF || op->immediate<0 || (uint64_t)op->immediate>=module->function_count ||
        op->args[1] || op->targets[0] || op->targets[1] || op->type_arguments[0] || op->type_arguments[1] ||
        op->args[0]>=(uint64_t)function->parameter_count+instruction)return XR_XIR_BAD_STRUCTURE;
    uint32_t slot=(uint32_t)op->immediate;XirMetadataDomain domain=xir_metadata_domain_from_module(module);
    XirClassMethodRead input={&domain,module,class_method_module_header};XirClassMethodSignature anchor={0};
    status=class_method_entry(&input,slot,&anchor);if(status!=XR_XIR_OK)return status;
    XrXirType receiver=xr_xir_operand_type(function,op->args[0]);
    const XrXirTypeNode *signature=xr_xir_callable_signature(module->types,op->type);
    if(!xr_xir_class_is_subtype(module->types,receiver,anchor.parameters[0]) ||
        !signature ||
        signature->parameter_count!=anchor.parameter_count-1 || signature->result!=anchor.result ||
        signature->element!=anchor.error_type || (signature->flags&XR_XIR_CALLABLE_REST))return XR_XIR_BAD_TYPE;
    if (signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) {
        bool promised = false;
        status = xir_compile_class_method_declared_no_suspend(module, slot, &promised, control);
        if (status != XR_XIR_OK) return status;
        if (!promised) return XR_XIR_BAD_TYPE;
    }
    for(uint32_t p=0;p<signature->parameter_count;++p)
        if(!xr_xir_callable_parameter_storage_valid(module->types,&signature->parameters[p]) ||
            signature->parameters[p].escaping!=(uint32_t)xr_xir_parameter_escaping(anchor.escaping_parameters,anchor.escaping_parameter_count,p+1) ||
            signature->parameters[p].type!=anchor.parameters[p+1] ||
            signature->parameters[p].mode!=xr_xir_declared_parameter_mode(module->types,anchor.parameters[p+1],
                anchor.consume_parameters,anchor.consume_parameter_count,p+1))return XR_XIR_BAD_TYPE;
    const XrXirDeclarations *scope=domain.declarations;
    const XrXirFunctionIdentity *target=&scope->functions[slot],*from=&scope->functions[caller];
    if(from->module>=scope->module_count || target->module>=scope->module_count ||
        (!xr_xir_module_same_scope(scope,from->module,target->module) && !target->exported) ||
        !xr_xir_imports_callee(scope,from->module,target))return XR_XIR_BAD_TYPE;
    *site = (XirClassMethodSite){slot,receiver,anchor.parameters[0]};
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_compile_class_method_site(const XrXirModule *module,
    uint32_t caller,uint32_t instruction,XrXirType actual_receiver,XirClassMethodTarget *output,XrCompileRequestControl *control) {
    if(!output)return XR_XIR_BAD_STRUCTURE;
    *output=(XirClassMethodTarget){0};
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module,caller,instruction,&site,control);
    if (status != XR_XIR_OK) return status;
    if (!xr_xir_class_is_subtype(module->types,actual_receiver,site.receiver)) return XR_XIR_BAD_TYPE;
    XirMetadataDomain domain = xir_metadata_domain_from_module(module);
    XirClassMethodRead input = {&domain,module,class_method_module_header};
    return xir_compile_class_method_select_read(&input,site.slot,actual_receiver,output,control);
}

struct XirClassMethodIndex {
    const XrXirArtifact *artifact;
    uint8_t *has_child, *unique_member;
    uint32_t *slots;
    size_t capacity;
};

static XrXirStatus class_method_index_find(const XirClassMethodIndex *index, uint32_t owner,
    const XirClassMethodSignature *anchor, uint32_t *output, XrCompileRequestControl *control) {
    const XrXirModule *module = xr_xir_compile_artifact_module(index->artifact);
    uint32_t hash = xr_hash_bytes_update(xr_hash_int(owner), anchor->name, anchor->name_length);
    size_t at = hash % index->capacity;
    uint32_t steps = 0;
    while (index->slots[at]) {
        XrXirStatus status = xir_receive_step(control, &steps);
        if (status != XR_XIR_OK) return status;
        uint32_t candidate = index->slots[at] - 1;
        const XrXirFunction *method = &module->functions[candidate];
        if (module->declarations->functions[candidate].nominal_owner == owner &&
            method->name_length == anchor->name_length && !memcmp(method->name, anchor->name, method->name_length)) {
            if (!index->unique_member[candidate]) return XR_XIR_BAD_STRUCTURE;
            *output = candidate;
            break;
        }
        if (++at == index->capacity) at = 0;
    }
    return XR_XIR_OK;
}

static XrXirStatus class_method_site_candidates(const XirClassMethodIndex *index,
    const XrXirModule *module, uint32_t caller, uint32_t instruction, XirClassMethodVisitor visit,
    void *owner, XrCompileRequestControl *control) {
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module, caller, instruction, &site, control);
    if (status != XR_XIR_OK) return status;
    /* Enumeration already selects and validates the static receiver before
     * calling the visitor. Do not scan the same slot once more at the site. */
    XirMetadataDomain domain = xir_metadata_domain_from_module(module);
    XirClassMethodRead input = {&domain,module,class_method_module_header};
    return class_method_candidates_read(&input, index, site.receiver, site.slot, visit, owner, control);
}

XR_FUNC XrXirStatus xir_compile_class_method_site_candidates(const XrXirModule *module,
    uint32_t caller, uint32_t instruction, XirClassMethodVisitor visit,
    void *owner, XrCompileRequestControl *control) {
    return class_method_site_candidates(NULL, module, caller, instruction, visit, owner, control);
}

XR_FUNC XrXirStatus xir_compile_class_method_index_candidates(const XirClassMethodIndex *index,
    const XrXirArtifact *artifact, uint32_t caller, uint32_t instruction, XirClassMethodVisitor visit,
    void *owner, XrCompileRequestControl *control) {
    if (!index || index->artifact != artifact || !index->capacity) return XR_XIR_BAD_STRUCTURE;
    return class_method_site_candidates(index, xr_xir_compile_artifact_module(artifact),
        caller, instruction, visit, owner, control);
}

static XrXirStatus class_method_index_members(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t nominal_count, XirClassMethodIndex *index, XrCompileRequestControl *control) {
    XrXirStatus status = XR_XIR_OK;
    size_t count = module->function_count;
    if (count > (SIZE_MAX - 1) / 2) return XR_XIR_OVERFLOW;
    size_t capacity = count * 2 + 1;
    uint32_t *slots = xir_compile_calloc(context,capacity,sizeof(*slots),&status);
    uint32_t steps = 0;
    for (uint32_t f = 0; f < module->function_count && status == XR_XIR_OK; ++f) {
        status = xir_receive_step(control,&steps);
        if (status != XR_XIR_OK) break;
        const XrXirFunction *method = &module->functions[f];
        uint32_t owner = module->declarations->functions[f].nominal_owner;
        if (!owner) continue;
        if (owner > nominal_count || !method->name || !method->name_length) {
            status = XR_XIR_BAD_STRUCTURE;
            break;
        }
        uint32_t hash = xr_hash_bytes_update(xr_hash_int(owner),method->name,method->name_length);
        size_t at = hash % capacity;
        while (slots[at]) {
            status = xir_receive_step(control,&steps);
            if (status != XR_XIR_OK) break;
            uint32_t candidate = slots[at] - 1;
            const XrXirFunction *other = &module->functions[candidate];
            if (module->declarations->functions[candidate].nominal_owner == owner &&
                method->name_length == other->name_length &&
                !memcmp(method->name,other->name,method->name_length)) {
                index->unique_member[candidate] = 0;
                break;
            }
            if (++at == capacity) at = 0;
        }
        if (status == XR_XIR_OK && !slots[at]) {
            slots[at] = f + 1;
            index->unique_member[f] = 1;
        }
    }
    index->slots = slots;
    index->capacity = capacity;
    return status;
}

XR_FUNC void xir_compile_class_method_index_free(XirClassMethodIndex *index) {
    if (!index) return;
    xr_compile_resources_free(index->has_child);
    xr_compile_resources_free(index->unique_member);
    xr_compile_resources_free(index->slots);
    xr_compile_resources_free(index);
}

XR_FUNC XrXirStatus xir_compile_class_method_index_build(const XrXirArtifact *artifact,
    XirClassMethodIndex **output, XrCompileRequestControl *control) {
    if (!artifact || !output || *output) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    if (module->stage != XR_XIR_CHECKED || module->linkage_kind != XR_XIR_PROGRAM ||
        !xir_effect_evidence_is_instance(module)) return XR_XIR_BAD_STAGE;
    if (!module->declarations || !module->declarations->functions || !module->functions)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    if (table && (!!table->declarations == !!table->identities || !table->count))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_receive_poll(control);
    XirClassMethodIndex *index = xir_compile_calloc(context,1,sizeof(*index),&status);
    if (table && index) {
        index->has_child = xir_compile_calloc(context,table->count,1,&status);
        index->unique_member = xir_compile_calloc(context,module->function_count,1,&status);
        uint32_t steps = 0;
        for (uint32_t n = 0; n < table->count && status == XR_XIR_OK; ++n) {
            uint32_t parent = class_method_parent(table,n);
            if (parent > table->count) {
                status = XR_XIR_BAD_STRUCTURE;
                break;
            }
            if (parent) index->has_child[parent - 1] = 1;
            status = xir_receive_step(control,&steps);
        }
        if (status == XR_XIR_OK) status = class_method_index_members(context,module,table->count,index,control);
    }
    if (status == XR_XIR_OK) status = xir_receive_poll(control);
    if (status == XR_XIR_OK) {
        index->artifact = artifact;
        *output = index;
    } else {
        xir_compile_class_method_index_free(index);
    }
    return status;
}

XR_FUNC XrXirStatus xir_compile_class_method_index_target(const XirClassMethodIndex *index,
    const XrXirArtifact *artifact, uint32_t caller, uint32_t instruction, XirClassMethodTarget *output,
    XrCompileRequestControl *control) {
    if (!index || index->artifact != artifact || !output) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module,caller,instruction,&site,control);
    if (status != XR_XIR_OK) return status;
    uint32_t owner = module->declarations->functions[site.slot].nominal_owner;
    /* For the exact declaring receiver with no descendants, the normal
     * selector can only visit its own class. The anchor must be its sole
     * same-name declaration for that selection to succeed. */
    if (site.receiver != site.anchor_receiver || index->has_child[owner - 1] ||
        !index->unique_member[site.slot]) return XR_XIR_UNRESOLVED;
    *output = (XirClassMethodTarget){site.slot,site.receiver};
    return XR_XIR_OK;
}

static uint32_t class_declaration_module(const XrXirModule *module,uint32_t declaration) {
    const XrXirNominalTable *table=module->types->nominals;
    XrXirLiteral name=table->declarations?table->declarations[declaration].module:table->identities[declaration].module;
    for(uint32_t m=0;m<module->declarations->module_count;++m)
        if(name.length==module->declarations->modules[m].name_length &&
            !memcmp(name.bytes,module->declarations->modules[m].name,name.length))return m;
    return UINT32_MAX;
}
static XrXirStatus class_declaration_parent(const XrXirModule *module,uint32_t d) {
    const XrXirNominalTable *table=module->types->nominals;uint32_t parent=class_method_parent(table,d);
    if(!parent)return XR_XIR_OK;
    if(parent>table->count)return XR_XIR_BAD_STRUCTURE;
    uint32_t from=class_declaration_module(module,d),to=class_declaration_module(module,parent-1);
    if(from==UINT32_MAX || to==UINT32_MAX)return XR_XIR_BAD_STRUCTURE;
    uint32_t exported=table->declarations?table->declarations[parent-1].exported:table->identities[parent-1].exported;
    return xr_xir_imports_type(module->declarations,from,to,XR_XIR_BIND_NOMINAL,parent-1) &&
        (exported || xr_xir_module_same_scope(module->declarations,from,to))?XR_XIR_OK:XR_XIR_BAD_TYPE;
}
static XrXirStatus class_declaration_parent_method(const XirClassMethodRead *input, uint32_t entry,
    uint32_t *output, XrCompileRequestControl *control) {
    *output = UINT32_MAX;
    XirClassMethodSignature method={0};XrXirStatus status=class_method_header(input,entry,&method);
    if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;const XrXirNominalTable *table=domain->types->nominals;
    const XrXirFunctionIdentity *identity=domain->declarations->functions;uint32_t child=identity[entry].nominal_owner-1;
    uint32_t parent=class_method_parent(table,child),steps=0;
    for(uint32_t depth=0;parent && depth<table->count;++depth) {
        uint32_t found=UINT32_MAX;
        for(uint32_t f=0;f<domain->function_count;++f) {
            status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            if(identity[f].nominal_owner!=parent ||
                (identity[f].method_kind!=XR_XIR_READ_METHOD && identity[f].method_kind!=XR_XIR_STATIC_METHOD))continue;
            XirClassMethodSignature candidate={0};status=class_method_header(input,f,&candidate);if(status!=XR_XIR_OK)return status;
            if(!class_method_name(&method,&candidate))continue;
            if(found!=UINT32_MAX)return XR_XIR_BAD_STRUCTURE;
            found=f;
        }
        if(found!=UINT32_MAX) {
            if(!(identity[entry].promises&XR_XIR_FUNCTION_OVERRIDE))return XR_XIR_BAD_TYPE;
            status = class_method_override(input, entry, found);
            if (status == XR_XIR_OK) *output = found;
            return status;
        }
        parent=class_method_parent(table,parent-1);
    }
    return identity[entry].promises&XR_XIR_FUNCTION_OVERRIDE?XR_XIR_BAD_TYPE:XR_XIR_OK;
}
static XrXirStatus class_method_declared_no_suspend(const XirClassMethodRead *input,
    uint32_t slot, bool *output, XrCompileRequestControl *control) {
    const XirMetadataDomain *domain = input->domain;
    XirClassMethodSignature signature = {0};
    XrXirStatus status = class_method_entry(input, slot, &signature);
    if (status != XR_XIR_OK) return status;
    const XrXirFunctionIdentity *identities = domain->declarations->functions;
    for (uint32_t remaining = domain->types->nominals->count; remaining; --remaining) {
        status = xir_receive_poll(control);
        if (status != XR_XIR_OK) return status;
        uint32_t flags = identities[slot].promises;
        if (flags & XR_XIR_FUNCTION_DECLARED_NO_SUSPEND) {
            *output = true;
            return XR_XIR_OK;
        }
        if (!(flags & XR_XIR_FUNCTION_OVERRIDE)) {
            *output = false;
            return XR_XIR_OK;
        }
        uint32_t parent = UINT32_MAX;
        status = class_declaration_parent_method(input, slot, &parent, control);
        if (status != XR_XIR_OK) return status;
        if (parent == UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
        slot = parent;
    }
    return XR_XIR_BAD_STRUCTURE;
}

XR_FUNC XrXirStatus xir_compile_class_method_declared_no_suspend(const XrXirModule *module,
    uint32_t slot, bool *output, XrCompileRequestControl *control) {
    if (!module || !module->declarations || !module->declarations->functions ||
        !module->types || !module->types->nominals || slot >= module->function_count || !output)
        return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain = xir_metadata_domain_from_module(module);
    XirClassMethodRead input = {&domain, module, class_method_module_header};
    return class_method_declared_no_suspend(&input, slot, output, control);
}

static XrXirStatus class_declaration_method(const XirClassMethodRead *input, uint32_t entry,
    XrCompileRequestControl *control) {
    uint32_t parent = UINT32_MAX;
    XrXirStatus status = class_declaration_parent_method(input, entry, &parent, control);
    if (status != XR_XIR_OK || parent == UINT32_MAX) return status;
    bool promised = false;
    status = class_method_declared_no_suspend(input, parent, &promised, control);
    if (status != XR_XIR_OK) return status;
    const XrXirFunctionIdentity *identity = &input->domain->declarations->functions[entry];
    if ((identity->promises ^ input->domain->declarations->functions[parent].promises) & XR_XIR_FUNCTION_UNSAFE)
        return XR_XIR_BAD_TYPE;
    return promised && !(identity->promises & XR_XIR_FUNCTION_NO_SUSPEND) ? XR_XIR_BAD_TYPE : XR_XIR_OK;
}

static bool class_declaration_exported(const XrXirNominalTable *table, uint32_t declaration) {
    return table->declarations ? table->declarations[declaration].exported != 0 :
        table->identities[declaration].exported != 0;
}

/* A closed Program target set does not remove an externally extensible class. */
XR_FUNC XrXirStatus xir_compile_class_dispatch_externally_open(const XrXirModule *module,
    XrXirType static_receiver, bool *output, XrCompileRequestControl *control) {
    if (!module || !module->types || !module->types->nominals || !output) return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table = module->types->nominals;
    const XrXirTypeNode *node = xr_xir_type_node(module->types, static_receiver);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.declaration >= table->count)
        return XR_XIR_BAD_TYPE;
    uint32_t base = node->nominal.declaration, steps = 0;
    bool extensible = false;
    XrXirStatus status = xir_compile_class_declaration_extensible(table, base, &extensible, control);
    if (status != XR_XIR_OK) return status;
    if (!extensible || class_declaration_exported(table, base)) {
        status = xir_receive_poll(control);
        if (status == XR_XIR_OK) *output = extensible;
        return status;
    }
    for (uint32_t candidate = 0; candidate < table->count; ++candidate) {
        status = xir_receive_step(control, &steps);
        if (status != XR_XIR_OK) return status;
        if (candidate == base || !class_declaration_exported(table, candidate)) continue;
        uint32_t current = candidate;
        for (uint32_t depth = 0; depth < table->count; ++depth) {
            status = xir_receive_step(control, &steps);
            if (status != XR_XIR_OK) return status;
            uint32_t parent = class_method_parent(table, current);
            if (!parent) break;
            if (parent > table->count) return XR_XIR_BAD_STRUCTURE;
            current = parent - 1;
            if (current != base) continue;
            status = xir_compile_class_declaration_extensible(table, candidate, &extensible, control);
            if (status != XR_XIR_OK) return status;
            if (extensible) {
                status = xir_receive_poll(control);
                if (status == XR_XIR_OK) *output = true;
                return status;
            }
            break;
        }
    }
    status = xir_receive_poll(control);
    if (status == XR_XIR_OK) *output = false;
    return status;
}

static XrXirStatus class_declaration_fields(const XirClassMethodRead *input,uint32_t d,
    XrCompileRequestControl *control) {
    const XirMetadataDomain *domain=input->domain;const XrXirNominalTable *table=domain->types->nominals;
    uint32_t parent=class_method_parent(table,d),steps=0;
    if(!parent)return XR_XIR_OK;
    uint32_t first=table->declarations?table->declarations[parent-1].field_count:table->identities[parent-1].field_count;
    uint32_t count=table->declarations?table->declarations[d].field_count:table->identities[d].field_count;
    if(first==count)return XR_XIR_OK;
    for(uint32_t depth=0;parent && depth<table->count;++depth) {
        for(uint32_t f=0;f<domain->function_count;++f) {
            XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            const XrXirFunctionIdentity *identity=&domain->declarations->functions[f];
            if(identity->nominal_owner!=parent ||
                (identity->method_kind!=XR_XIR_READ_METHOD && identity->method_kind!=XR_XIR_STATIC_METHOD))continue;
            XirClassMethodSignature method={0};status=class_method_header(input,f,&method);if(status!=XR_XIR_OK)return status;
            for(uint32_t field=first;field<count;++field) {
                status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
                XrXirLiteral name=table->declarations?table->declarations[d].fields[field].name:table->identities[d].fields[field].name;
                if(name.length==method.name_length && !memcmp(name.bytes,method.name,name.length))return XR_XIR_BAD_TYPE;
            }
        }
        parent=class_method_parent(table,parent-1);
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_declarations_verify(const XrXirModule *module,
    XrXirDiagnostic *location,XrCompileRequestControl *control) {
    if(location)*location=(XrXirDiagnostic){.function=UINT32_MAX,.block=UINT32_MAX,.instruction=UINT32_MAX};
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    if(!module || !module->functions)return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table=module->types?module->types->nominals:NULL;
    if(!table)return XR_XIR_OK;
    if(!module->declarations) {
        for(uint32_t d=0;d<table->count;++d)if(class_method_parent(table,d))return XR_XIR_BAD_STRUCTURE;
        return XR_XIR_OK;
    }
    XirMetadataDomain domain=xir_metadata_domain_from_module(module);
    XirClassMethodRead input={&domain,module,class_method_module_header};uint32_t steps=0;
    for(uint32_t d=0;d<table->count;++d) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        status=class_declaration_parent(module,d);
        if(status==XR_XIR_OK)status=class_declaration_fields(&input,d,control);
        if(status!=XR_XIR_OK)return status;
    }
    for(uint32_t f=0;f<module->function_count;++f) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        const XrXirFunctionIdentity *identity=&module->declarations->functions[f];
        if(!identity->nominal_owner || identity->nominal_owner>table->count) {
            if(identity->promises&XR_XIR_FUNCTION_OVERRIDE)return XR_XIR_BAD_TYPE;
            continue;
        }
        uint32_t d=identity->nominal_owner-1;
        if(!(identity->promises&XR_XIR_FUNCTION_OVERRIDE) &&
            (!class_method_parent(table,d) || (identity->method_kind!=XR_XIR_READ_METHOD && identity->method_kind!=XR_XIR_STATIC_METHOD)))continue;
        if(location)location->function=f;
        uint32_t kind=table->declarations?table->declarations[d].kind:table->identities[d].kind;
        if(kind!=XR_XIR_NOMINAL_CLASS || (identity->method_kind!=XR_XIR_READ_METHOD && identity->method_kind!=XR_XIR_STATIC_METHOD))
            return XR_XIR_BAD_TYPE;
        XirClassMethodSignature method={0};status=class_method_header(&input,f,&method);if(status!=XR_XIR_OK)return status;
        uint32_t fields=table->declarations?table->declarations[d].field_count:table->identities[d].field_count;
        for(uint32_t field=0;field<fields;++field) {
            XrXirLiteral name=table->declarations?table->declarations[d].fields[field].name:table->identities[d].fields[field].name;
            if(name.length==method.name_length && !memcmp(name.bytes,method.name,name.length))return XR_XIR_BAD_TYPE;
        }
        status=class_declaration_method(&input,f,control);if(status!=XR_XIR_OK)return status;
    }
    if(location)*location=(XrXirDiagnostic){.function=UINT32_MAX,.block=UINT32_MAX,.instruction=UINT32_MAX};
    return XR_XIR_OK;
}
