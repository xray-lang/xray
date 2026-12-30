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

static bool class_direct_call_imported(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target, const XrXirFunctionIdentity *method) {
    const XrXirDeclarations *scope = module->declarations;
    const uint32_t from = scope->functions[caller].module;
    if (!scope->modules || from >= scope->module_count || method->module >= scope->module_count) return false;
    if (xr_xir_imports_callee(scope, from, method)) return true;
    if (method->method_kind != XR_XIR_READ_METHOD || !module->types || !module->types->nominals) return false;
    const XrXirFunction *body = &module->functions[caller], *callee = &module->functions[target];
    if (!body->instructions || instruction >= body->instruction_count || !body->operands ||
        !callee->parameter_count || !callee->parameters) return false;
    const XrXirInstruction *call = &body->instructions[instruction];
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_GENERATOR_NEW &&
            call->op != XR_XIR_FUNCTION_REF) || call->immediate != target ||
        !call->args[1] || call->args[0] >= body->operand_count) return false;
    /* A direct inherited call converts its first argument to the method's
     * declaring class. Only the receiver before that conversion witnesses
     * the import. The caller's class says nothing about this argument. */
    const uint32_t value = body->operands[call->args[0]];
    if (value < body->parameter_count || value - body->parameter_count >= body->instruction_count) return false;
    const XrXirInstruction *cast = &body->instructions[value - body->parameter_count];
    if ((cast->op != XR_XIR_COPY && cast->op != XR_XIR_OWNED_RETAIN) ||
        cast->type != callee->parameters[0] || cast->args[0] >= value) return false;
    const XrXirType source = xr_xir_operand_type(body, cast->args[0]);
    if (source == cast->type || !xr_xir_class_is_subtype(module->types, source, cast->type)) return false;
    const XrXirTypeNode *type = xr_xir_type_node(module->types, source);
    return xr_xir_imports_inherited_method(scope, module->types->nominals, from,
        type->nominal.declaration + 1, method);
}

XR_FUNC bool xir_imports_direct_call(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target) {
    if (!module || !module->declarations || !module->declarations->functions || !module->functions ||
        caller >= module->function_count || target >= module->function_count) return false;
    return class_direct_call_imported(module, caller, instruction, target, &module->declarations->functions[target]);
}

XR_FUNC bool xir_imports_class_instance(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target, const XrXirFunctionIdentity *declaration) {
    if (!module || !module->declarations || !module->declarations->functions || !module->functions ||
        !declaration || caller >= module->function_count || target >= module->function_count) return false;
    const XrXirFunctionIdentity *instance = &module->declarations->functions[target];
    if (declaration->method_kind != XR_XIR_READ_METHOD || instance->method_kind != XR_XIR_READ_METHOD ||
        declaration->member_access != XR_XIR_MEMBER_PUBLIC || instance->member_access != XR_XIR_MEMBER_PUBLIC ||
        !declaration->nominal_owner || declaration->nominal_owner != instance->nominal_owner ||
        declaration->module != instance->module || !declaration->exported || instance->exported) return false;
    return class_direct_call_imported(module, caller, instruction, target, declaration);
}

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
        identity->method_kind!=XR_XIR_READ_METHOD || identity->member_access==XR_XIR_MEMBER_PRIVATE ||
        identity->native_callable || identity->test_role ||
        (identity->promises&XR_XIR_FUNCTION_GENERATOR) ||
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
    const XrXirFunctionIdentity *functions=domain->declarations->functions;
    /* Whoever may call the method on a base object may call it on any object
     * that takes its place, so an override never closes a public method. */
    if(functions[derived].member_access!=XR_XIR_MEMBER_PUBLIC &&
        functions[base].member_access==XR_XIR_MEMBER_PUBLIC)return XR_XIR_BAD_TYPE;
    if(((functions[derived].promises^functions[base].promises)&XR_XIR_FUNCTION_REST) || !class_method_name(&a,&b) || a.parameter_count!=b.parameter_count || a.result!=b.result ||
        a.consume_parameter_count!=b.consume_parameter_count || a.escaping_parameter_count!=b.escaping_parameter_count ||
        !xr_xir_class_is_subtype(domain->types,a.parameters[0],b.parameters[0]) ||
        !xr_xir_error_bound_accepts(domain->types,a.error_type,b.error_type))return XR_XIR_BAD_TYPE;
    for(uint32_t p=1;p<a.parameter_count;++p)if(a.parameters[p]!=b.parameters[p])return XR_XIR_BAD_TYPE;
    for(uint32_t p=0;p<a.consume_parameter_count;++p)if(a.consume_parameters[p]!=b.consume_parameters[p])return XR_XIR_BAD_TYPE;
    for(uint32_t p=0;p<a.escaping_parameter_count;++p)if(a.escaping_parameters[p]!=b.escaping_parameters[p])return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}
static uint32_t class_method_index_slot(const XirClassMethodIndex *index,
    const XrXirFunctionIdentity *identities, uint32_t owner, const char *name, uint32_t length) {
    uint32_t hash = xr_hash_bytes_update(xr_hash_int(owner), name, length);
    size_t at = hash % index->capacity;
    /* A slot without a class holds the first method of a name. The table has
     * room for both entries of every method, so a free slot always ends this. */
    while (index->slots[at]) {
        uint32_t candidate = (index->slots[at] - 1) / 2;
        const XrXirFunction *method = &index->functions[candidate];
        uint32_t held = (index->slots[at] - 1) % 2 ? 0 : identities[candidate].nominal_owner;
        if (held == owner && method->name_length == length && !memcmp(method->name, name, length)) break;
        if (++at == index->capacity) at = 0;
    }
    return (uint32_t)at;
}

/* The method that a class itself declares under a name, if there is one. */
static XrXirStatus class_method_index_find(const XirClassMethodRead *input, uint32_t owner,
    const XirClassMethodSignature *anchor, uint32_t *output) {
    const XirClassMethodIndex *index = input->index;
    *output = UINT32_MAX;
    if (!index->capacity || !anchor->name) return XR_XIR_OK;
    uint32_t held = index->slots[class_method_index_slot(index, input->domain->declarations->functions,
        owner, anchor->name, anchor->name_length)];
    if (!held) return XR_XIR_OK;
    *output = (held - 1) / 2;
    return index->unique_member[*output] ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}

static XrXirStatus class_method_select_read(const XirClassMethodRead *input,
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
    uint32_t selected=UINT32_MAX,previous=UINT32_MAX;XrXirType receiver=XR_XIR_UNIT;
    for(uint32_t depth=0;depth<table->count;++depth) {
        uint32_t found=UINT32_MAX;
        status = class_method_index_find(input, owner + 1, &anchor, &found);
        if (status != XR_XIR_OK) return status;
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
static XrXirStatus class_method_candidates_read(const XirClassMethodRead *input,
    XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control) {
    if(!visit)return XR_XIR_BAD_STRUCTURE;
    XirClassMethodTarget initial={0};
    XrXirStatus status=class_method_select_read(input,slot,static_receiver,&initial,control);
    if(status==XR_XIR_OK)status=visit(owner,&initial);
    if(status!=XR_XIR_OK)return status;
    const XirMetadataDomain *domain=input->domain;const XirClassMethodIndex *index=input->index;
    if(!index->has_child[xr_xir_type_node(domain->types,static_receiver)->nominal.declaration])return XR_XIR_OK;
    XirClassMethodSignature anchor={0};
    status=class_method_entry(input,slot,&anchor);if(status!=XR_XIR_OK)return status;
    uint32_t steps=0;
    uint32_t held=index->slots[class_method_index_slot(index,domain->declarations->functions,0,anchor.name,anchor.name_length)];
    for(uint32_t next=held?(held-1)/2+1:0;next;next=index->next_named[next-1]) {
        uint32_t f=next-1;
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        if(f==initial.function || domain->declarations->functions[f].method_kind!=XR_XIR_READ_METHOD)continue;
        XirClassMethodSignature function={0};status=class_method_header(input,f,&function);if(status!=XR_XIR_OK)return status;
        if(!function.parameter_count || !function.parameters ||
            !xr_xir_class_is_subtype(domain->types,function.parameters[0],static_receiver))continue;
        XirClassMethodTarget target={0};
        status=class_method_select_read(input,slot,function.parameters[0],&target,control);
        if(status!=XR_XIR_OK)return status;
        if(target.function!=f)return XR_XIR_BAD_STRUCTURE;
        status=visit(owner,&target);if(status!=XR_XIR_OK)return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus class_method_module_header(const void *owner,uint32_t entry,XirClassMethodSignature *output) {
    const XrXirModule *module=owner;
    if(!module || !module->functions || entry>=module->function_count || !output)return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[entry];
    *output=(XirClassMethodSignature){function->name,function->name_length,function->parameters,function->parameter_count,
        function->result,function->error_type,function->consume_parameters,function->consume_parameter_count,function->escaping_parameter_count,function->escaping_parameters};return XR_XIR_OK;
}
static bool class_method_index_covers(const XirClassMethodIndex *index,const XrXirModule *module) {
    return index && module && index->functions && index->functions==module->functions &&
        index->function_count==module->function_count;
}
XR_FUNC XrXirStatus xir_compile_class_method_candidates(const XrXirModule *module,
    const XirClassMethodIndex *index,XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control) {
    if(!class_method_index_covers(index,module))return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain=xir_metadata_domain_from_module(module);
    XirClassMethodRead input={&domain,module,class_method_module_header,index};
    return class_method_candidates_read(&input,static_receiver,slot,visit,owner,control);
}
XR_FUNC XrXirStatus xir_compile_class_method_binding(const XrXirModule *module,const XirClassMethodIndex *index,
    uint32_t caller, uint32_t instruction,XirClassMethodSite *site, XrCompileRequestControl *control) {
    if(!site || !class_method_index_covers(index,module))return XR_XIR_BAD_STRUCTURE;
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
    XirClassMethodRead input={&domain,module,class_method_module_header,index};XirClassMethodSignature anchor={0};
    status=class_method_entry(&input,slot,&anchor);if(status!=XR_XIR_OK)return status;
    XrXirType receiver=xr_xir_operand_type(function,op->args[0]);
    const XrXirTypeNode *signature=xr_xir_callable_signature(module->types,op->type);
    if(!xr_xir_class_is_subtype(module->types,receiver,anchor.parameters[0]) ||
        !signature ||
        signature->parameter_count!=anchor.parameter_count-1 || signature->result!=anchor.result ||
        signature->element!=anchor.error_type || !(signature->flags&XR_XIR_CALLABLE_REST)!=
            !(module->declarations->functions[slot].promises&XR_XIR_FUNCTION_REST))return XR_XIR_BAD_TYPE;
    if (signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) {
        bool promised = false;
        status = xir_compile_class_method_declared_no_suspend(module, index, slot, &promised, control);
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
    const XrXirTypeNode *type = xr_xir_type_node(module->types, receiver);
    if(!type || from->module>=scope->module_count || target->module>=scope->module_count ||
        !xr_xir_member_visible(module->types->nominals,target->nominal_owner,(XrXirMemberAccess)target->member_access,
            from->nominal_owner) ||
        (!xr_xir_module_same_scope(scope,from->module,target->module) && !target->exported &&
            target->member_access!=XR_XIR_MEMBER_PROTECTED) ||
        (!xr_xir_imports_callee(scope, from->module, target) &&
            !xr_xir_imports_inherited_method(scope, module->types->nominals, from->module,
                type->nominal.declaration + 1, target)))return XR_XIR_BAD_TYPE;
    *site = (XirClassMethodSite){slot,receiver,anchor.parameters[0]};
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_compile_class_method_site(const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XrXirType actual_receiver,XirClassMethodTarget *output,XrCompileRequestControl *control) {
    if(!output)return XR_XIR_BAD_STRUCTURE;
    *output=(XirClassMethodTarget){0};
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module,index,caller,instruction,&site,control);
    if (status != XR_XIR_OK) return status;
    if (!xr_xir_class_is_subtype(module->types,actual_receiver,site.receiver)) return XR_XIR_BAD_TYPE;
    XirMetadataDomain domain = xir_metadata_domain_from_module(module);
    XirClassMethodRead input = {&domain,module,class_method_module_header,index};
    return class_method_select_read(&input,site.slot,actual_receiver,output,control);
}

/* Validate the binding, then visit the static target and every override. */
XR_FUNC XrXirStatus xir_compile_class_method_site_candidates(const XrXirModule *module,
    const XirClassMethodIndex *index, uint32_t caller, uint32_t instruction, XirClassMethodVisitor visit,
    void *owner, XrCompileRequestControl *control) {
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module, index, caller, instruction, &site, control);
    if (status != XR_XIR_OK) return status;
    return xir_compile_class_method_candidates(module, index, site.receiver, site.slot, visit, owner, control);
}

XR_FUNC void xir_compile_class_method_index_free(XirClassMethodIndex *index) {
    xr_compile_resources_free(index->has_child);
    xr_compile_resources_free(index->unique_member);
    xr_compile_resources_free(index->slots);
    xr_compile_resources_free(index->next_named);
    xr_compile_resources_free(index->constructors);
    xr_compile_resources_free(index->field_helpers);
    *index = (XirClassMethodIndex){0};
}

static bool class_method_dispatches(const XrXirFunctionIdentity *identity) {
    return identity->method_kind == XR_XIR_READ_METHOD || identity->method_kind == XR_XIR_STATIC_METHOD;
}

/* Functions are entered from the last to the first, so that the methods of a
 * name follow each other in function order. */
static XrXirStatus class_method_index_members(const XrXirModule *module, uint32_t classes,
    XirClassMethodIndex *index, XrCompileRequestControl *control) {
    const XrXirFunctionIdentity *identities = module->declarations->functions;
    uint32_t steps = 0;
    for (uint32_t f = module->function_count; f--;) {
        XrXirStatus status = xir_receive_step(control, &steps);
        if (status != XR_XIR_OK) return status;
        uint32_t owner = identities[f].nominal_owner, kind = identities[f].method_kind;
        if (!owner || owner > classes) continue;
        uint32_t *stage = kind == XR_XIR_CONSTRUCTOR ? index->constructors :
            kind == XR_XIR_CONSTRUCTOR_FIELDS ? index->field_helpers : NULL;
        if (stage) stage[owner - 1] = stage[owner - 1] ? UINT32_MAX : f + 1;
        const XrXirFunction *method = &module->functions[f];
        if (!class_method_dispatches(&identities[f]) || !method->name) continue;
        uint32_t at = class_method_index_slot(index, identities, owner, method->name, method->name_length);
        if (index->slots[at]) {
            index->unique_member[(index->slots[at] - 1) / 2] = 0;
        } else {
            index->slots[at] = 2 * f + 1;
            index->unique_member[f] = 1;
        }
        at = class_method_index_slot(index, identities, 0, method->name, method->name_length);
        index->next_named[f] = index->slots[at] ? (index->slots[at] - 1) / 2 + 1 : 0;
        index->slots[at] = 2 * f + 2;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_compile_class_method_index_prepare(const XrXirCompileContext *context,
    const XrXirModule *module, XirClassMethodIndex *index, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || !module || !module->functions || !index) return XR_XIR_BAD_STRUCTURE;
    if (index->functions) return class_method_index_covers(index, module) ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_receive_poll(control);
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    if (table && module->declarations && module->declarations->functions) {
        if (!!table->declarations == !!table->identities || !table->count) return XR_XIR_BAD_STRUCTURE;
        if (module->function_count > (UINT32_MAX - 2) / 2) return XR_XIR_OVERFLOW;
        size_t methods = 0;
        for (uint32_t f = 0; f < module->function_count; ++f)
            methods += class_method_dispatches(&module->declarations->functions[f]);
        if (methods > (SIZE_MAX - 1) / 4) return XR_XIR_OVERFLOW;
        index->capacity = methods * 4 + 1;
        index->has_child = xir_compile_calloc(context, table->count, 1, &status);
        index->constructors = xir_compile_calloc(context, table->count, sizeof(*index->constructors), &status);
        index->field_helpers = xir_compile_calloc(context, table->count, sizeof(*index->field_helpers), &status);
        index->unique_member = xir_compile_calloc(context, module->function_count, 1, &status);
        index->next_named = xir_compile_calloc(context, module->function_count, sizeof(*index->next_named), &status);
        index->slots = xir_compile_calloc(context, index->capacity, sizeof(*index->slots), &status);
        for (uint32_t n = 0; n < table->count && status == XR_XIR_OK; ++n) {
            uint32_t parent = class_method_parent(table, n);
            if (parent > table->count) status = XR_XIR_BAD_STRUCTURE;
            else if (parent) index->has_child[parent - 1] = 1;
        }
        index->functions = module->functions;
        if (status == XR_XIR_OK) status = class_method_index_members(module, table->count, index, control);
    }
    index->functions = module->functions;
    index->function_count = module->function_count;
    if (status != XR_XIR_OK) xir_compile_class_method_index_free(index);
    return status;
}

XR_FUNC XrXirStatus xir_compile_class_method_index_target(const XrXirModule *module,
    const XirClassMethodIndex *index, uint32_t caller, uint32_t instruction, XirClassMethodTarget *output,
    XrCompileRequestControl *control) {
    if (!output || !class_method_index_covers(index, module)) return XR_XIR_BAD_STRUCTURE;
    /* Elsewhere another module can still add a class below the receiver. */
    if (module->stage != XR_XIR_CHECKED || module->linkage_kind != XR_XIR_PROGRAM ||
        !xir_effect_evidence_is_instance(module)) return XR_XIR_BAD_STAGE;
    XirClassMethodSite site = {0};
    XrXirStatus status = xir_compile_class_method_binding(module,index,caller,instruction,&site,control);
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
        status=xir_receive_step(control,&steps);
        if(status==XR_XIR_OK)status=class_method_index_find(input,parent,&method,&found);
        if(status!=XR_XIR_OK)return status;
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
    const XirClassMethodIndex *index, uint32_t slot, bool *output, XrCompileRequestControl *control) {
    if (!module || !module->declarations || !module->declarations->functions ||
        !module->types || !module->types->nominals || slot >= module->function_count || !output ||
        !class_method_index_covers(index, module))
        return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain = xir_metadata_domain_from_module(module);
    XirClassMethodRead input = {&domain, module, class_method_module_header, index};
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
    if (xr_xir_callable_root_level(xir_thread_root_flags(identity->promises)) >
            xr_xir_callable_root_level(xir_thread_root_flags(input->domain->declarations->functions[parent].promises)))
        return XR_XIR_BAD_TYPE;
    return promised && !(identity->promises & XR_XIR_FUNCTION_NO_SUSPEND) ? XR_XIR_BAD_TYPE : XR_XIR_OK;
}

static bool class_declared_open(const XrXirNominalTable *table, uint32_t declaration) {
    if (table->declarations) {
        const XrXirNominalDeclaration *row = &table->declarations[declaration];
        return row->kind == XR_XIR_NOMINAL_CLASS && (row->flags & XR_XIR_NOMINAL_OPEN);
    }
    const XrXirNominalIdentity *row = &table->identities[declaration];
    return row->kind == XR_XIR_NOMINAL_CLASS && (row->flags & XR_XIR_NOMINAL_OPEN);
}

/* A closed Program target set does not remove an externally extensible class. */
XR_FUNC XrXirStatus xir_compile_class_dispatch_externally_open(const XrXirModule *module,
    XrXirType static_receiver, bool *output, XrCompileRequestControl *control) {
    if (!module || !module->types || !module->types->nominals || !output) return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table = module->types->nominals;
    if (!table->declarations && !table->identities) return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *node = xr_xir_type_node(module->types, static_receiver);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.declaration >= table->count)
        return XR_XIR_BAD_TYPE;
    uint32_t base = node->nominal.declaration, steps = 0;
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    if (class_declared_open(table, base)) {
        *output = true;
        return XR_XIR_OK;
    }
    for (uint32_t candidate = 0; candidate < table->count; ++candidate) {
        status = xir_receive_step(control, &steps);
        if (status != XR_XIR_OK) return status;
        if (candidate == base || !class_declared_open(table, candidate)) continue;
        uint32_t current = candidate;
        for (uint32_t depth = 0; depth < table->count; ++depth) {
            status = xir_receive_step(control, &steps);
            if (status != XR_XIR_OK) return status;
            uint32_t parent = class_method_parent(table, current);
            if (!parent) break;
            if (parent > table->count) return XR_XIR_BAD_STRUCTURE;
            current = parent - 1;
            if (current != base) continue;
            *output = true;
            return XR_XIR_OK;
        }
    }
    status = xir_receive_poll(control);
    if (status == XR_XIR_OK) *output = false;
    return status;
}

static XrXirStatus class_declaration_fields(const XirClassMethodRead *input,uint32_t d,
    XirClassDeclarationSite *site,XrCompileRequestControl *control) {
    const XirMetadataDomain *domain=input->domain;const XrXirNominalTable *table=domain->types->nominals;
    uint32_t parent=class_method_parent(table,d),steps=0;
    if(!parent)return XR_XIR_OK;
    uint32_t first=table->declarations?table->declarations[parent-1].field_count:table->identities[parent-1].field_count;
    uint32_t count=table->declarations?table->declarations[d].field_count:table->identities[d].field_count;
    if(first==count)return XR_XIR_OK;
    for(uint32_t depth=0;parent && depth<table->count;++depth) {
        for(uint32_t field=first;field<count;++field) {
            XrXirStatus status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
            XrXirLiteral name=table->declarations?table->declarations[d].fields[field].name:table->identities[d].fields[field].name;
            uint32_t found=UINT32_MAX;
            (void)class_method_index_find(input,parent,&(XirClassMethodSignature){.name=name.bytes,.name_length=name.length},&found);
            if(found!=UINT32_MAX) {site->field=field;return XR_XIR_BAD_TYPE;}
        }
        parent=class_method_parent(table,parent-1);
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_compile_class_declarations_verify(const XrXirModule *module,
    const XirClassMethodIndex *index,XirClassDeclarationSite *site,XrCompileRequestControl *control) {
    if(!site)return XR_XIR_BAD_STRUCTURE;
    *site=XIR_CLASS_DECLARATION_SITE_NONE;
    XrXirStatus status=xir_receive_poll(control);if(status!=XR_XIR_OK)return status;
    if(!module || !module->functions)return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table=module->types?module->types->nominals:NULL;
    if(!table)return XR_XIR_OK;
    if(!module->declarations) {
        for(uint32_t d=0;d<table->count;++d)if(class_method_parent(table,d))return XR_XIR_BAD_STRUCTURE;
        return XR_XIR_OK;
    }
    if(!class_method_index_covers(index,module))return XR_XIR_BAD_STRUCTURE;
    XirMetadataDomain domain=xir_metadata_domain_from_module(module);
    XirClassMethodRead input={&domain,module,class_method_module_header,index};uint32_t steps=0;
    for(uint32_t d=0;d<table->count;++d) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        site->nominal=d;
        status=class_declaration_parent(module,d);
        if(status==XR_XIR_OK)status=class_declaration_fields(&input,d,site,control);
        if(status!=XR_XIR_OK)return status;
    }
    site->nominal=UINT32_MAX;
    for(uint32_t f=0;f<module->function_count;++f) {
        status=xir_receive_step(control,&steps);if(status!=XR_XIR_OK)return status;
        site->function=f;
        const XrXirFunctionIdentity *identity=&module->declarations->functions[f];
        if(!identity->nominal_owner || identity->nominal_owner>table->count) {
            if(identity->promises&XR_XIR_FUNCTION_OVERRIDE)return XR_XIR_BAD_TYPE;
            continue;
        }
        uint32_t d=identity->nominal_owner-1;
        if(!(identity->promises&XR_XIR_FUNCTION_OVERRIDE) &&
            (!class_method_parent(table,d) || (identity->method_kind!=XR_XIR_READ_METHOD && identity->method_kind!=XR_XIR_STATIC_METHOD)))continue;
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
    *site=XIR_CLASS_DECLARATION_SITE_NONE;
    return XR_XIR_OK;
}
