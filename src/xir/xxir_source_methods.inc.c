/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_methods.inc.c - Declaration-owned instance and static methods
 *
 * KEY CONCEPT:
 *   A READ receiver is one ordinary owned parameter. A struct or enum ref receiver is the
 *   caller's mutable cell, like any ref parameter; class methods never take one.
 */
static bool source_generator_declaration(SourceContext *ctx,SourceNode *node,uint32_t index,
    XrXirFunctionIdentity *identity,uint32_t captures);
static SourceName *source_method_find(SourceContext *ctx, XrXirType type, const char *name) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if(!node || node->kind!=XR_XIR_TYPE_NOMINAL)return NULL;
    uint32_t declaration=node->nominal.declaration;
    for(uint32_t depth=0;depth<ctx->nominals.count;++depth) {
        SourceName *method=find_name(ctx,ctx->nominal_methods[declaration],name);
        if(method)return method;
        uint32_t parent=ctx->nominals.declarations[declaration].parent;
        if(!parent || parent>ctx->nominals.count)return NULL;
        declaration=parent-1;
    }
    return NULL;
}
#include "xxir_source_method_generics.inc.c"
#include "../types/xty_native_opaque.h"
typedef struct SourceStaticMethod {
    SourceName *method;
    SourceSubstitution substitution;
} SourceStaticMethod;
static bool source_static_select(SourceContext *ctx, SourceNode *node, SourceName *receiver,
    bool ground_only, SourceStaticMethod *selected) {
    SourceMemberAccessForm member = source_member_access_form(ctx, node);
    SourceNode *path = member.object; SourceTypeArguments arguments = {0};
    /* A resolved value binding shadows a nominal of the same spelling.
     * Imports, type paths and unbound prelude names still need full selection. */
    if (source_is_name(path) && source_name_ready(receiver))
        return ctx->diagnostic.status==XR_XIR_OK;
    SourceName *owner = NULL, *binding = NULL;
    if (!source_nominal_path(ctx, path, &arguments, &binding, &owner)) return false;
    if (!owner || owner->kind != SOURCE_NOMINAL) return true;
    SourceName *method = find_name(ctx, ctx->nominal_methods[owner->index], member.name);
    if (!method)
        return ground_only || source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: only a static method can be called on a type");
    const XrXirFunctionIdentity *identity = source_method_identity(ctx,node,method);
    if (!identity) return false;
    if (identity->method_kind != XR_XIR_STATIC_METHOD)
        return ground_only || source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: only a static method can be called on a type");
    if (!source_method_visible(ctx, identity)) return ground_only || source_method_refused(ctx, node, method);
    if (ground_only) {
        /* A concrete result needs no argument completion or use-site reference. */
        if (!arguments.count && !ctx->nominals.declarations[owner->index].parameter_count &&
            !ctx->generics[method->index].parameter_count)
            selected->method = method;
        return true;
    }
    if (!source_instantiation(ctx, node, (XrXirDeclarationContext){XR_XIR_CONTEXT_NOMINAL,owner->index,0}, &arguments) ||
        !source_query_reference(ctx, path, binding, owner, XR_XIR_SOURCE_TYPE_USE)) return false;
    selected->method = method; selected->substitution = arguments.substitution;
    return true;
}
static bool source_static_value(SourceContext *ctx, SourceNode *node, SourceStaticMethod *selected,
    SourceExpectedType expected, SourceValue *value) {
    if (!source_unsafe_value(ctx, node, selected->method->index)) return false;
    const XrXirFunction *function = &ctx->functions[selected->method->index];
    uint32_t count = function->parameter_count;
    for (uint32_t p = 0; p < count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (xr_xir_type_is_cell(&ctx->types, function->parameters[p]))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a method with ref parameters cannot be used as a value");
    }
    XrXirCallableParameter *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!source_substitute(ctx, &selected->substitution, function->parameters[p], 0, &parameters[p].type)) return false;
        parameters[p].mode = xr_xir_declared_parameter_mode(&ctx->types, function->parameters[p],
            function->consume_parameters, function->consume_parameter_count, p);
        parameters[p].escaping = xr_xir_function_parameter_escaping(function, p) ||
            (!xr_xir_callable_signature(&ctx->types, function->parameters[p]) &&
             xr_xir_callable_signature(&ctx->types, parameters[p].type) &&
             !xr_xir_type_is_c_callable(&ctx->types, parameters[p].type));
    }
    XrXirType result, error_type;
    XrXirInstruction op = {XR_XIR_FUNCTION_REF, XR_XIR_UNIT, {0}, {0}, selected->method->index, {0}};
    return source_substitute(ctx, &selected->substitution, function->result, 0, &result) &&
        source_substitute(ctx, &selected->substitution, function->error_type, 0, &error_type) &&
        source_signature(ctx, parameters, count, result, error_type, &op.type) &&
        (!(ctx->identities[selected->method->index].promises & XR_XIR_FUNCTION_REST) || source_signature_rest(ctx, &op.type)) &&
        source_reference_type(ctx, node, selected->method->index, expected, &op.type) &&
        source_type_arguments(ctx, node, selected->substitution.types, selected->substitution.count, &op) &&
        source_query_target_token_reference(ctx,node,
            selected->method->declaration, XR_XIR_SOURCE_FUNCTION_VALUE) && source_recipe_record(ctx, op, value);
}
/* Whether this method can participate in class dispatch if its owner has children. */
static bool source_class_dispatch_candidate(const SourceContext *ctx, const SourceName *method) {
    const XrXirFunctionIdentity *identity = &ctx->identities[method->index];
    if (identity->method_kind != XR_XIR_READ_METHOD || identity->member_access == XR_XIR_MEMBER_PRIVATE ||
        !identity->nominal_owner || (identity->promises & XR_XIR_FUNCTION_GENERATOR)) return false;
    const XrXirNominalDeclaration *owner = &ctx->nominals.declarations[identity->nominal_owner - 1];
    return owner->kind == XR_XIR_NOMINAL_CLASS && !owner->native.native_id && !owner->parameter_count &&
        !ctx->generics[method->index].parameter_count;
}
static bool source_class_virtual_method(SourceContext *ctx, SourceName *method) {
    if (!source_class_dispatch_candidate(ctx, method)) return false;
    const XrXirFunctionIdentity *identity = &ctx->identities[method->index];
    const XrXirNominalDeclaration *owner = &ctx->nominals.declarations[identity->nominal_owner - 1];
    SourceName *symbol = ctx->nominal_sources[identity->nominal_owner - 1];
    if (symbol->node)
        return xr_hir_class_overridable(source_definition(ctx, symbol->node));
    /* The outline of a checked module has the same declaration facts
     * as a source class, even when there is no body for its declaration. */
    if (!symbol->checked_library || symbol->module >= ctx->tree->view.module_count) return false;
    XrHirDefId declared = xr_hir_tree_find(ctx->tree->tree, ctx->tree->view.modules[symbol->module].definition,
        symbol->name, owner->name.length);
    if (!declared) return source_fail(ctx, method->node, XR_XIR_BAD_STRUCTURE,
        "the checked class has no declaration in its module");
    return xr_hir_class_overridable(&ctx->tree->view.definitions[declared - 1]);
}
/* The method of the nearest ancestor class that a method replaces. */
static SourceName *source_overridden_method(SourceContext *ctx, uint32_t function) {
    uint32_t parent = ctx->nominals.declarations[ctx->identities[function].nominal_owner - 1].parent;
    SourceName *base = NULL;
    for (; parent && !base; parent = ctx->nominals.declarations[parent - 1].parent)
        base = find_name(ctx, ctx->nominal_methods[parent - 1], ctx->functions[function].name);
    return base;
}
static XrXirCallableParameter source_class_method_parameter(const SourceContext *ctx,
    const XrXirFunction *function, uint32_t index) {
    const XrXirType type = function->parameters[index];
    return (XrXirCallableParameter){type,
        xr_xir_declared_parameter_mode(&ctx->types, type, function->consume_parameters,
            function->consume_parameter_count, index),
        xr_xir_function_parameter_escaping(function, index)};
}
/* Whether the result of METHOD is a view of the value that it is called on. */
static bool source_method_lends(SourceContext *ctx, const SourceName *method) {
    const XrXirFunction *function = &ctx->functions[method->index];
    if (!source_type_has_view(ctx, function->result)) return false;
    for (uint32_t p = 1; p < function->parameter_count; ++p)
        if (source_can_lend_view(ctx, source_class_method_parameter(ctx, function, p))) return false;
    return true;
}
/* A view borrows from a place. RECEIVER was read from OBJECT, so a value that
 * keeps for good what it holds now gets a binding of its own for the view. */
static bool source_lending_receiver(SourceContext *ctx, SourceNode *object, SourceValue *receiver) {
    if (!source_view_place(ctx, object)) return false;
    if (!xir_view_part_of_place(&ctx->types, receiver->type)) return true;
    SourceValue root = {0};
    bool settled = false;
    if (!source_view_settled(ctx, object, &settled) || !settled) return ctx->diagnostic.status == XR_XIR_OK;
    return source_view_binding(ctx, object, *receiver, &root) &&
        source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type, {root.id, 0}, {0}, 0, {0}}, receiver);
}
/* A call makes the reference for itself. Otherwise the reference is a value that
 * the program keeps, and the type of that value has to name what it borrows. */
static bool source_class_method_reference(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    SourceName *method,bool called,SourceValue *value) {
    XrXirFunction function=ctx->functions[method->index];uint32_t count=function.parameter_count-1;
    XrXirCallableParameter *parameters=count?source_alloc(ctx,count,sizeof(*parameters)):NULL;
    if(count&&!parameters)return false;
    for (uint32_t p = 0; p < count; ++p)
        parameters[p] = source_class_method_parameter(ctx, &function, p + 1);
    XrXirType signature;
    if(called?!source_method_signature(ctx,parameters,count,function.result,function.error_type,&signature):
        !source_signature(ctx,parameters,count,function.result,function.error_type,&signature))return false;
    if ((ctx->identities[method->index].promises & XR_XIR_FUNCTION_REST) && !source_signature_rest(ctx, &signature)) return false;
    if (ctx->identities[method->index].promises & XR_XIR_FUNCTION_SUSPENDS) {
        XrXirTypeNode declared=*xr_xir_type_node(&ctx->types,signature);declared.flags|=XR_XIR_CALLABLE_SUSPENDS;
        if(!source_intern_type(ctx,declared,&signature))return false;
    }
    return source_query_target_token_reference(ctx,node,method->declaration,XR_XIR_SOURCE_FUNCTION_VALUE) &&
        source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CLASS_METHOD_REF,.type=signature,
            .args={receiver.id},.immediate=method->index},value);
}
/* A nominal declaration owns its methods. Reaching one from another module
 * requires a direct import or the exact named type binding. A type its module does not
 * export is reachable only inside that module's scope. Report the miss where
 * the source names the method; otherwise it surfaces later as a
 * constructed-module failure without a source position. */
static bool source_nominal_declaration_imported(SourceContext *ctx, SourceNode *node,
    uint32_t ordinal, const char *missing_import, const char *not_exported) {
    const XrXirNominalDeclaration *declaration=&ctx->nominals.declarations[ordinal];
    uint32_t declaring = UINT32_MAX;
    for (uint32_t m = 0; m < ctx->module_count; ++m)
        if (ctx->modules[m].name_length == declaration->module.length &&
            !memcmp(ctx->modules[m].name, declaration->module.bytes, declaration->module.length)) {
            declaring = m;
            break;
        }
    const uint32_t caller = ctx->bodies[ctx->function].module;
    if (declaring == UINT32_MAX || declaring == caller) return true;
    XrXirDeclarations declarations;
    (void)source_module_view(ctx, &declarations);
    if (!declaration->exported && !xr_xir_module_same_scope(&declarations, caller, declaring))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, not_exported);
    if (!xr_xir_imports_type(&declarations,caller,declaring,XR_XIR_BIND_NOMINAL,ordinal))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, missing_import);
    return true;
}
/* Any module that holds a value may read its public fields. To change one, a
 * module imports the declaration. */
static bool source_changed_field_imported(SourceContext *ctx, SourceNode *node, XrXirType type) {
    if (xr_xir_type_is_cell(&ctx->types, type)) type = xr_xir_cell_element(&ctx->types, type);
    const XrXirTypeNode *owner = xr_xir_type_node(&ctx->types, type);
    if (!owner || owner->kind != XR_XIR_TYPE_NOMINAL || !ctx->nominals.declarations ||
        owner->nominal.declaration >= ctx->nominals.count) return true;
    return source_nominal_declaration_imported(ctx, node, owner->nominal.declaration,
        "changing a field requires importing the module that declares its type",
        "the type of this value is not exported from its declaring module");
}
static bool source_method_declaration_imported(SourceContext *ctx, SourceNode *node, uint32_t receiver,
    const XrXirFunctionIdentity *method, const char *missing_import, const char *not_exported) {
    XrXirDeclarations declarations;
    (void)source_module_view(ctx, &declarations);
    return xr_xir_imports_inherited_method(&declarations, &ctx->nominals, ctx->bodies[ctx->function].module,
               receiver, method) ||
        source_nominal_declaration_imported(ctx, node, method->nominal_owner - 1, missing_import, not_exported);
}
/* Check the receiver itself before following its inherited methods. */
static bool source_method_receiver_imported(SourceContext *ctx, SourceNode *node, XrXirType type,
    const XrXirFunctionIdentity *method) {
    if (xr_xir_type_is_cell(&ctx->types, type)) type = xr_xir_cell_element(&ctx->types, type);
    const XrXirTypeNode *receiver = xr_xir_type_node(&ctx->types, type);
    if (!receiver || receiver->kind != XR_XIR_TYPE_NOMINAL || !ctx->nominals.declarations ||
        receiver->nominal.declaration >= ctx->nominals.count) return true;
    if (!source_nominal_declaration_imported(ctx, node,
            receiver->nominal.declaration,
            "method requires importing the module that declares its receiver type",
            "method receiver type is not exported from its declaring module")) return false;
    if (!method || !method->nominal_owner || method->nominal_owner > ctx->nominals.count ||
        method->nominal_owner - 1 == receiver->nominal.declaration) return true;
    return source_method_declaration_imported(ctx, node, receiver->nominal.declaration + 1, method,
        "method requires importing the module that declares it",
        "method owner type is not exported from its declaring module");
}
static bool source_static_method_refused(SourceContext *ctx, SourceNode *site, XrXirType receiver, const char *method) {
    char message[sizeof(ctx->diagnostic.message)];
    SourceCollectionText text = {message, 0, sizeof(message) - 1};
    const XrValueFormatSink sink = {&text, source_collection_write};
    const bool written = xr_value_format_text(sink, "a static method is called on its type, not on a value; write `") &&
        source_type_text(ctx, sink, receiver, 0, false) && xr_value_format_text(sink, ".") &&
        xr_value_format_text(sink, method) && xr_value_format_text(sink, "(...)`");
    message[text.used] = '\0';
    return source_fail(ctx, site, XR_XIR_BAD_TYPE,
        written ? message : "a static method is called on its type, not on a value");
}
/* The method that a call of a value names, when the caller may call it so. */
static const XrXirFunctionIdentity *source_called_method(SourceContext *ctx, SourceNode *node, XrXirType receiver,
    const SourceName *method) {
    const XrXirFunctionIdentity *identity = source_method_identity(ctx, node, method);
    if (!identity || !source_method_receiver_imported(ctx, node, receiver, identity)) return NULL;
    if (identity->method_kind == XR_XIR_STATIC_METHOD) {
        (void) source_static_method_refused(ctx, node, receiver, method->name);
        return NULL;
    }
    if (!source_method_visible(ctx, identity)) {
        (void) source_method_refused(ctx, node, method);
        return NULL;
    }
    return identity;
}
/* `reference_receiver` is the receiver's place syntax when the method borrows
 * it as a ref receiver, NULL when the receiver is an ordinary value. */
static bool source_method_call(SourceContext *ctx, SourceNode *node, SourceValue receiver,
    SourceNode *reference_receiver, SourceName *method, SourceValue *value) {
    const XrXirFunctionIdentity *identity = source_called_method(ctx, node, receiver.type, method);
    if (!identity) return false;
    if (!reference_receiver && xr_xir_type_is_cell(&ctx->types, ctx->functions[method->index].parameters[0]) &&
        !xr_xir_type_is_cell(&ctx->types, receiver.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "E0353: this method changes the value that it is called on, and nothing keeps this one; give it a `var` name first");
    if(source_class_virtual_method(ctx,method)) {
        if(source_call_expr_form(ctx, node).type_arg_count)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a method that can be overridden takes no type arguments");
        SourceDirectRequest direct={.function=method->index,.receiver=&receiver,
            .reference_receiver=reference_receiver};
        SourceDirectArguments prepared={0};SourceValue bound;
        if (source_method_lends(ctx, method) &&
            !source_lending_receiver(ctx, source_member_access_form(ctx, source_call_expr_form(ctx, node).callee).object, &receiver)) return false;
        /* The dispatch site uses the receiver's static type before ABI argument conversion. */
        if(!source_direct_arguments(ctx,node,&direct,&prepared)||prepared.receiver_count!=1||!prepared.count||
            !source_class_method_reference(ctx,source_call_expr_form(ctx, node).callee,receiver,method,true,&bound))return false;
        XrXirStatus status=xr_xir_typed_body_call_method(ctx->typed_body,prepared.signature,bound.type,bound.id,ctx->request);
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"method dispatch lost its declared argument owner");
        uint32_t reference_before=ctx->query.reference_count;
        return source_query_target_token_reference(ctx,source_call_expr_form(ctx, node).callee,method->declaration,XR_XIR_SOURCE_CALL)&&
            source_direct_call_signature(ctx,node,method->index,&prepared,reference_before)&&
            source_hir_call_group(ctx,prepared.signature,(XrXirInstruction){.op=XR_XIR_CALL_INDIRECT,
                .type=prepared.result,.immediate=bound.id},prepared.values+1,value);
    }
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrXirTypeNode *returned=xr_xir_type_node(&ctx->types,ctx->functions[method->index].result);
    const bool borrows_receiver = identity->nominal_owner && source_mem_buffer(ctx, identity->nominal_owner - 1) &&
        (xr_xir_type_is_pointer(&ctx->types, ctx->functions[method->index].result) ||
         (returned && returned->kind == XR_XIR_TYPE_SLICE));
    if (borrows_receiver) {
        SourceNode *object=source_member_access_form(ctx, call.callee).object;
        SourceName *binding=object && (source_is_name(object) || source_is(object, XR_HIR_NODE_THIS))?source_ref_binding(ctx,object):NULL;
        if (!binding || (binding->kind!=SOURCE_LOCAL && binding->kind!=SOURCE_SLOT) || binding->construction)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0384: store the Buffer in a variable before borrowing from it");
    }
    XrXirType receiver_type = xr_xir_type_is_cell(&ctx->types,receiver.type) ?
        xr_xir_cell_element(&ctx->types,receiver.type) : receiver.type;
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types,receiver_type);
    SourceDirectRequest direct = {.function=method->index,
        .prefix={type->nominal.arguments,type->nominal.argument_count},.receiver=&receiver,
        .reference_receiver=reference_receiver,
        .read_receiver=!reference_receiver && source_is_member(ctx, call.callee) ? source_member_access_form(ctx, call.callee).object : NULL};
    if (!borrows_receiver && !reference_receiver && source_method_lends(ctx, method) &&
        !source_lending_receiver(ctx, direct.read_receiver, &receiver)) return false;
    SourceDirectArguments prepared = {0};
    if (!source_direct_arguments(ctx,node,&direct,&prepared)) return false;
    XrXirOp kind=(identity->promises & XR_XIR_FUNCTION_GENERATOR) ? XR_XIR_GENERATOR_NEW : XR_XIR_CALL;
    XrXirInstruction op = {kind,prepared.result,{0},{0},method->index,{0}};
    uint32_t reference_before=ctx->query.reference_count;
    return source_type_arguments(ctx,node,prepared.substitution.types,prepared.substitution.count,&op) &&
        source_query_target_token_reference(ctx,call.callee,
            method->declaration,XR_XIR_SOURCE_CALL) &&
        source_direct_call_signature(ctx,node,method->index,&prepared,reference_before) &&
        source_hir_call_group(ctx,prepared.signature,op,prepared.values,value);
}
/* `super.m()` runs the method that the base class has under the name, whatever
 * class the object is of. A closure in a method can call it as well. */
static bool source_super_method(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    const char *name = source_super_call_form(ctx, node).method_name;
    SourceName *self = visible_name(ctx, "this");
    const XrXirTypeNode *type = self ? xr_xir_type_node(&ctx->types, self->type) : NULL;
    const uint32_t parent = type && type->kind == XR_XIR_TYPE_NOMINAL ? ctx->nominals.declarations[type->nominal.declaration].parent : 0;
    if (!parent)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0362: `super` needs an object of a class that extends another class");
    SourceName *method = source_method_find(ctx, ctx->nominal_sources[parent - 1]->type, name);
    if (!method) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: the base class has no such method");
    if (self->construction)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "`this` cannot be stored or passed on before the constructor has finished");
    SourceValue receiver;
    if (!source_called_method(ctx, node, ctx->nominal_sources[parent - 1]->type, method) ||
        !source_binding_read(ctx, self, &receiver)) return false;
    const SourceDirectRequest direct = {.function = method->index, .receiver = &receiver};
    SourceDirectArguments prepared = {0};
    if (!source_direct_arguments(ctx, node, &direct, &prepared)) return false;
    const uint32_t before = ctx->query.reference_count;
    return source_query_target_token_reference(ctx, source_only(ctx, node), method->declaration, XR_XIR_SOURCE_CALL) &&
        source_direct_call_signature(ctx, node, method->index, &prepared, before) &&
        source_hir_call_group(ctx, prepared.signature, (XrXirInstruction){.op = XR_XIR_CALL, .type = prepared.result,
            .immediate = method->index}, prepared.values, value);
}
/* A direct ref receiver uses the same actual owner/path capability as ref
 * arguments. Bound borrowed function captures remain independently closed. */
static bool source_lent_receiver(SourceContext *ctx, SourceNode *object, SourceValue *receiver) {
    if (!source_path_object(ctx,object) && !source_ref_binding(ctx,object))
        return source_fail(ctx,object,XR_XIR_BAD_TYPE,"E0353: only a `var`, or a field or element of one, can be changed here");
    return source_reference_place(ctx,object,true,receiver);
}
static bool source_ref_method_call(SourceContext *ctx, SourceNode *node, SourceNode *object,
    SourceName *method, SourceValue *value) {
    SourceValue receiver;
    return source_lent_receiver(ctx,object,&receiver) &&
        source_method_call(ctx,node,receiver,object,method,value);
}
/* `Type.field` stands for the default of the field. Only the compiler writes it. */
static bool source_names_default(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_REFERENCE) && source_definition(ctx, node)->kind == XR_HIR_DEF_FIELD &&
        ctx->graph->specs[ctx->module].host;
}
static bool source_field_default_value(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    const SourceMemberAccessForm member = source_member_access_form(ctx, node);
    SourceTypeArguments arguments = {0};
    SourceName *owner = NULL, *binding = NULL;
    XrXirType type;
    if (!source_nominal_path(ctx, member.object, &arguments, &binding, &owner)) return false;
    if (!owner || owner->kind != SOURCE_NOMINAL)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "the default of a field needs its type");
    if (!source_nominal_apply(ctx, owner, arguments.refs, arguments.count, &type)) return false;
    const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[owner->index];
    for (uint32_t f = 0; f < declaration->field_count; ++f) {
        const XrXirLiteral name = declaration->fields[f].name;
        if (source_text_size(ctx, member.name) == name.length &&
            source_span_same(ctx, node, member.name, name.bytes, name.length))
            return source_hir_nominal_helper(ctx, node, type, f, value, NULL);
    }
    return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "the default of a field needs its field");
}

static bool source_member_value(SourceContext *ctx, SourceNode *node, SourceName *base,
    SourceTypeArguments *type_arguments, SourceExpectedType expected, SourceValue *value) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (source_names_default(ctx, node)) return source_field_default_value(ctx, node, value);
    /* The module check already resolved a direct name in this scope. A
     * value binding cannot also name an enum variant or a static method. */
    if (!source_name_ready(base)) {
        SourceEnumSelection enumeration = {0};
        if (!source_enum_select(ctx, node, &enumeration)) return false;
        if (enumeration.owner) {
            if (type_arguments->count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "enum variant has no method type parameters");
            return source_enum_construct(ctx, node, &enumeration, NULL, value);
        }
        SourceStaticMethod selected = {0};
        if (!source_static_select(ctx, node, NULL, false, &selected)) return false;
        if (selected.method) {
            if (!source_method_instantiation(ctx, node, selected.method->index, selected.substitution, type_arguments)) return false;
            selected.substitution = type_arguments->substitution;
            return source_static_value(ctx, node, &selected, expected, value);
        }
    }
    if (source_constructor_receiver(ctx, source_member_access_form(ctx, node).object)) {
        const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[ctx->identities[ctx->function].nominal_owner - 1];
        for (uint32_t f = 0; f < decl->field_count; ++f) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            const XrXirLiteral *name = &decl->fields[f].name;
            if (source_text_size(ctx, source_member_access_form(ctx, node).name) == name->length && source_span_same(ctx, NULL, source_member_access_form(ctx, node).name, name->bytes, name->length)) {
                if (type_arguments->count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "field value has no method type parameters");
                return source_constructor_field(ctx, node, source_member_access_form(ctx, node).name, value, NULL);
            }
        }
    }
    SourceValue receiver;
    if (!expression(ctx, source_member_access_form(ctx, node).object, &receiver)) return false;
    if(source_interface_value(ctx,receiver.type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface value requires a declared method call");
    if (xr_xir_type_is_channel(&ctx->types,receiver.type)) {
        if (type_arguments->count) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel property has no type arguments");
        return source_channel_member(ctx,node,receiver,false,value);
    }
    if (xr_xir_type_is_thread(&ctx->types,receiver.type)) {
        if (type_arguments->count) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Thread property has no type arguments");
        return source_thread_member(ctx,node,receiver,false,value);
    }
    if (xr_xir_type_is_array(&ctx->types, receiver.type)) {
        if (type_arguments->count)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array property has no method type arguments");
        const XrNativeMemberDeclaration *member = source_array_member(ctx, node, source_member_access_form(ctx, node).name);
        if (!member || member->is_method || member->is_static || member->operation != XR_NATIVE_OPERATION_ARRAY_CAPACITY)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: an Array has no such property");
        return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_CAPACITY, XR_XIR_I64,
            {receiver.id, 0}, {0}, 0, {0}}, value) && source_array_member_reference(ctx, node, member);
    }
    if (xr_xir_typed_tuple_kind(&ctx->types, receiver.type) == XR_XIR_TYPED_TUPLE_ORDERED)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0368: Tuple fields require a compile-time integer subscript");
    if ((uint32_t)receiver.type >= XR_XIR_TYPE_PARAMETER_BASE &&
        (uint32_t)receiver.type < XR_XIR_TYPE_PARAMETER_LIMIT) {
        SourceRequirementValueRequest request = {receiver,type_arguments,expected};
        return source_requirement_value(ctx,node,&request,value);
    }
    if (xr_xir_type_is_enum(&ctx->types, receiver.type) && source_text_same(ctx, NULL, source_member_access_form(ctx, node).name, "name")) {
        if (type_arguments->count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "enum name is not generic");
        return source_enum_member_call(ctx, node, node, receiver, XR_HIR_LIBRARY_NAME, value);
    }
    if (xr_xir_type_is_enum(&ctx->types, receiver.type) && source_text_same(ctx, NULL, source_member_access_form(ctx, node).name, "ordinal")) {
        if (type_arguments->count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "enum ordinal is not generic");
        uint32_t declaration = xr_xir_type_node(&ctx->types, receiver.type)->nominal.declaration;
        uint32_t member = ctx->nominal_variants[declaration][ctx->nominals.declarations[declaration].variant_count];
        return source_query_target_token_reference(ctx,node, member, XR_XIR_SOURCE_READ) &&
            source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ENUM_TAG, XR_XIR_I64, {receiver.id,0}, {0}, 0, {0}}, value);
    }
    if (xir_task_failures_error(&ctx->types, receiver.type) != XR_XIR_UNIT &&
        source_text_same(ctx, NULL, source_member_access_form(ctx, node).name, "errors")) {
        uint32_t declaration = xr_xir_type_node(&ctx->types, receiver.type)->nominal.declaration;
        return source_query_target_token_reference(ctx, node, ctx->nominal_members[declaration][0], XR_XIR_SOURCE_READ) &&
            source_hir_nominal_get(ctx, node, receiver, 0, 0, value);
    }
    SourceName *method = source_method_find(ctx, receiver.type, source_member_access_form(ctx, node).name);
    if (!method) {
        if (type_arguments->count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "field value has no method type parameters");
        return source_struct_get_value(ctx, node, receiver, value);
    }
    const XrXirFunctionIdentity *identity = source_method_identity(ctx,node,method);
    if (!identity) return false;
    if (!source_method_receiver_imported(ctx, node, receiver.type, identity)) return false;
    if (identity->method_kind == XR_XIR_STATIC_METHOD)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a static method is named through its type, not through a value");
    if (!source_method_visible(ctx, identity)) return source_method_refused(ctx, node, method);
    if (!source_unsafe_value(ctx, node, method->index)) return false;
    if(source_class_virtual_method(ctx,method)) {
        if(type_arguments->count)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a method that can be overridden takes no type arguments");
        /* The copy stands between the value and a call that follows it. */
        return source_class_method_reference(ctx,node,receiver,method,false,value) &&
            source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_COPY,.type=value->type,.args={value->id}},value);
    }
    const XrXirFunction *function = &ctx->functions[method->index];
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, receiver.type);
    if (!source_method_instantiation(ctx, node, method->index,
        (SourceSubstitution) {type->nominal.arguments, type->nominal.argument_count}, type_arguments)) return false;
    SourceSubstitution substitution = type_arguments->substitution;
    uint32_t count = function->parameter_count - 1;
    XrXirCallableParameter *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!source_substitute(ctx, &substitution, function->parameters[p + 1], 0, &parameters[p].type)) return false;
        parameters[p].mode = xr_xir_declared_parameter_mode(&ctx->types, function->parameters[p + 1],
            function->consume_parameters, function->consume_parameter_count, p + 1);
        parameters[p].escaping = xr_xir_function_parameter_escaping(function, p + 1) ||
            (!xr_xir_callable_signature(&ctx->types, function->parameters[p + 1]) &&
             xr_xir_callable_signature(&ctx->types, parameters[p].type) &&
             !xr_xir_type_is_c_callable(&ctx->types, parameters[p].type));
    }
    XrXirType result, error_type;
    XrXirInstruction op = {XR_XIR_FUNCTION_REF, XR_XIR_UNIT, {0}, {0}, method->index, {0}};
    return source_substitute(ctx, &substitution, function->result, 0, &result) &&
        source_substitute(ctx, &substitution, function->error_type, 0, &error_type) &&
        source_signature(ctx, parameters, count, result, error_type, &op.type) &&
        (!(ctx->identities[method->index].promises & XR_XIR_FUNCTION_REST) || source_signature_rest(ctx, &op.type)) &&
        source_reference_type(ctx, node, method->index, expected, &op.type) &&
        source_type_arguments(ctx, node, substitution.types, substitution.count, &op) &&
        source_query_target_token_reference(ctx,node,
            method->declaration, XR_XIR_SOURCE_FUNCTION_VALUE) &&
        source_method_value_record(ctx, source_member_access_form(ctx, node).object, op, receiver, value);
}
/* Builtin collisions are specific to the enum access domain. */
static bool source_enum_method_name(SourceContext *ctx, SourceName *owner, SourceNode *node) {
    SourceMethodDeclForm method = source_method_decl_form(ctx, node);
    const char *name = method.name;
    if (!((ctx)->diagnostic.status == XR_XIR_OK) || !name) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"enum method name is missing");
    size_t length;
    if (!source_text_length(ctx,node,name,&length)) return false;
    if ((!method.is_static && (source_text_same(ctx, NULL, name, "name") || source_text_same(ctx, NULL, name, "ordinal") || source_text_same(ctx, NULL, name, "toString"))) ||
        (method.is_static && source_text_same(ctx, NULL, name, "variants")))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"method conflicts with enum builtin member");
    const XrXirNominalDeclaration *declaration = &ctx->nominals.declarations[owner->index];
    for (uint32_t v = 0; v < declaration->variant_count; ++v) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirLiteral *variant = &declaration->variants[v].name;
        if (length == variant->length && source_span_same(ctx, NULL, name, variant->bytes, variant->length))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"enum method conflicts with variant");
    }
    return true;
}
static bool source_nominal_methods(SourceContext *ctx, uint32_t *next) {
    for (uint32_t d = 0; d < ctx->nominals.count; ++d) {
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library || xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id)) continue;
        bool enumeration = source_item(ctx, owner->node) == XR_HIR_DEF_ENUM;
        SourceNominalDeclaration declaration;
        if (!source_nominal_declaration(ctx,owner->node,&declaration)) return false;
        ctx->module = owner->module;
        for (int m = 0; m < declaration.method_count; ++m) {
            SourceNode *node = declaration.methods[m];
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (!node || !source_is_method(ctx, node))
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nominal method declaration is malformed");
            SourceMethodDeclForm method = source_method_decl_form(ctx, node);
            const bool is_operator = source_definition(ctx, node)->operator_code != 0;
            if (method.may_suspend && (source_item(ctx, owner->node) != XR_HIR_DEF_CLASS || method.is_constructor ||
                    method.is_static || method.is_private || !xr_hir_class_overridable(source_definition(ctx, owner->node))))
                return source_fail(ctx, node, XR_XIR_BAD_TYPE,
                    "E0374: no subclass can override this method, so its body shows whether it waits; remove 'suspend'");
            if (method.may_suspend && source_definition(ctx, node)->flags & XR_HIR_DEF_NO_SUSPEND)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE,
                    "E0374: '@strict(suspend)' says that this method never waits, and 'suspend fn' says that an override can; "
                    "remove one of them");
            if (method.is_constructor) {
                if (enumeration) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"enum variants provide construction");
                if (!source_constructor_declare(ctx, owner, node, next)) return false;
                continue;
            }
            if (source_item(ctx, owner->node) == XR_HIR_DEF_CLASS && !method.is_static &&
                method.receiver_mode == XR_PARAM_REF)
                return source_fail_position(ctx, node, method.receiver_mode_span.line, method.receiver_mode_span.column,
                    XR_XIR_BAD_TYPE,
                    "class methods cannot declare a ref receiver (remove 'ref' to mutate the object's fields)");
            bool by_reference = method.receiver_mode == XR_PARAM_REF && !method.is_static &&
                source_item(ctx, owner->node) != XR_HIR_DEF_CLASS;
            if ((method.is_private && method.is_protected) ||
                (method.is_override && (source_item(ctx, owner->node) != XR_HIR_DEF_CLASS || method.is_static || method.type_param_count ||
                    !ctx->nominals.declarations[d].parent)) || method.is_getter || method.is_setter || method.is_static_constructor ||
                (method.receiver_mode != XR_PARAM_READ && !by_reference) || !source_only_strict(method.attributes, method.attr_count) ||
                ((method.borrow_origin_count || method.borrow_origin_syntax) && !source_mem_view_method(ctx,owner,&method)) ||
                !method.body || method.param_count < 0 || method.param_count >= 65536)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of method declaration is not supported");
            if (enumeration) {
                if (!source_enum_method_name(ctx,owner,node)) return false;
            } else {
                SourceClassDeclForm decl = source_class_decl_form(ctx, owner->node);
                for (int f = 0; f < decl.field_count; ++f) {
                    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                    if (source_text_same(ctx, NULL, method.name, source_field_decl_form(ctx, decl.fields[f]).name))
                        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"field and method names must be distinct");
                }
            }
            uint32_t scope = 0;
            if (!source_method_parameter_scope(ctx, node, &scope)) return false;
            /* The declaration identifies the operator function. Its punctuation
             * has no entry in the namespace of ordinary member names. */
            SourceName *standalone = NULL;
            SourceName *symbol = is_operator ? source_name_bind(ctx, &standalone, method.name, node, scope) :
                source_member_name(ctx, owner, &ctx->nominal_methods[d], node, method.name);
            if (!symbol) return false;
            if (*next >= ctx->first_closure)
                return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "method function inventory mismatch");
            uint32_t index = (*next)++; ctx->function = index;
            uint32_t access = method.is_private ? XR_XIR_MEMBER_PRIVATE :
                method.is_protected ? XR_XIR_MEMBER_PROTECTED : XR_XIR_MEMBER_PUBLIC;
            ctx->identities[index] = (XrXirFunctionIdentity) {.module = owner->module,
                .exported = access ? 0 : ctx->nominals.declarations[d].exported, .nominal_owner = d + 1, .member_access = access,
                .promises = method.is_override ? XR_XIR_FUNCTION_OVERRIDE : 0,
                .method_kind = method.is_static ? XR_XIR_STATIC_METHOD : XR_XIR_READ_METHOD};
            if (method.never_waits) ctx->identities[index].promises |= XR_XIR_FUNCTION_NO_SUSPEND;
            if (method.may_suspend) ctx->identities[index].promises |= XR_XIR_FUNCTION_SUSPENDS;
            if (method.is_unsafe) ctx->identities[index].promises |= XR_XIR_FUNCTION_UNSAFE;
            ctx->identities[index].promises |= method.thread;
            symbol->kind = SOURCE_FUNCTION; symbol->index = index; symbol->module = owner->module;
            SourceFunction *body = &ctx->bodies[index]; body->node = node; body->module = owner->module;
            body->parameter_scope = scope;
            if (!source_nominal_function_scope(ctx,index,owner)) return false;
            if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_FUNCTION, owner->declaration,
                source_query_range(ctx, node, method.name))) return false;
            body->declaration = symbol->declaration;
            if (!source_query_syntax_role(ctx, symbol->declaration, XR_XIR_SOURCE_SYNTAX_METHOD,
                (method.is_static ? XR_XIR_SOURCE_SYNTAX_STATIC : 0) |
                (method.is_unsafe ? XR_XIR_SOURCE_SYNTAX_UNSAFE : 0)) ||
                !source_query_mode(ctx, symbol->declaration, method.receiver_mode, method.receiver_mode_span)) return false;
            if (!source_method_scope(ctx, owner, index)) return false;
            uint32_t offset = method.is_static ? 0 : 1;
            uint32_t count = (uint32_t)method.param_count + offset;
            body->parameters = count ? source_alloc(ctx, count, sizeof(*body->parameters)) : NULL;
            if (count && !body->parameters) return false;
            if (offset) {
                body->parameters[0] = owner->type;
                if (by_reference && !source_cell_type(ctx, owner->type, &body->parameters[0])) return false;
            }
            XrXirFunction *function = &ctx->functions[index];
            *function = (XrXirFunction) {method.name, (uint32_t)source_text_size(ctx, method.name), body->parameters,
                count, XR_XIR_UNIT, NULL, 0, NULL, 0, NULL, 0, XR_XIR_NEVER,0,NULL,0,NULL};
            if (!source_type(ctx, method.return_type, &function->result) ||
                !source_error_clause_type(ctx, &method.throws_clause,&function->error_type)) return false;
            for (int i = 0; i < method.param_count; ++i) {
                SourceParameter *param = method.params[i];
                bool parameter_reference = source_parameter_form(ctx, param).passing_mode == XR_PARAM_REF;
                if (!source_parameter_form(ctx, param).type || (source_parameter_form(ctx, param).passing_mode != XR_PARAM_READ && source_parameter_form(ctx, param).passing_mode!=XR_PARAM_MOVE && !parameter_reference) ||
                    (parameter_reference && source_parameter_form(ctx, param).default_value) ||
                    source_parameter_form(ctx, param).pattern || source_text_same(ctx, NULL, source_parameter_form(ctx, param).name, "this") ||
                    !source_type(ctx, source_parameter_form(ctx, param).type, &body->parameters[i + offset]) ||
                    (body->parameters[i + offset] == XR_XIR_UNIT && !parameter_reference))
                    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of method parameter is not supported");
                if (!source_callback_type(ctx, param, &body->parameters[i + offset])) return false;
                if (parameter_reference && !source_ref_parameter_type(ctx, param, body->parameters[i + offset], &body->parameters[i + offset]))
                    return false;
                if (source_parameter_form(ctx, param).is_rest) {
                    if (i + 1 != method.param_count || source_parameter_form(ctx, param).passing_mode != XR_PARAM_READ ||
                        source_parameter_form(ctx, param).default_value)
                        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "rest requires one final READ parameter without a default");
                    if (!source_array_element_type(ctx, body->parameters[i + offset], &body->parameters[i + offset])) return false;
                    ctx->identities[index].promises |= XR_XIR_FUNCTION_REST;
                }
            }
            if (!source_move_parameters(ctx,index,method.params,(uint32_t)method.param_count,offset) ||
                !source_generator_declaration(ctx,node,index,&ctx->identities[index],0) ||
                !source_query_parameters(ctx, symbol->declaration)) return false;
        }
    }
    return true;
}
static bool source_method_body(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceMethodDeclForm method = source_method_decl_form(ctx, body->node);
    uint32_t offset = method.is_static ? 0 : 1;
    for (uint32_t i = 0; i < (uint32_t)method.param_count + offset; ++i) {
        const char *name = i >= offset ? source_parameter_form(ctx, method.params[i - offset]).name : "this";
        SourceName *symbol = i>=offset?
            source_parameter_name(ctx,body->node,method.params[i-offset],body->parameter_scope):
            add_name(ctx,&ctx->locals,name,body->node);
        if (!symbol) return false;
        symbol->kind = SOURCE_LOCAL; symbol->index = i; symbol->type = body->parameters[i];
        if (xr_xir_type_is_cell(&ctx->types, symbol->type)) {
            symbol->type = xr_xir_cell_element(&ctx->types, symbol->type);
            symbol->mutable = true;
        }
        XrXirSourceRange range = source_query_range(ctx, body->node, NULL);
        if (i >= offset) {
            const SourceParameter *parameter = method.params[i - offset];
            range = (XrXirSourceRange) {ctx->module, source_parameter_form(ctx, parameter).line, source_parameter_form(ctx, parameter).column, source_parameter_form(ctx, parameter).line, 0};
            if (source_parameter_form(ctx, parameter).column > 0 && source_text_size(ctx, name) <= (size_t)(INT_MAX - source_parameter_form(ctx, parameter).column))
                range.end_column = source_parameter_form(ctx, parameter).column + (int)source_text_size(ctx, name);
        }
        if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_PARAMETER, body->declaration, range)) return false;
        if (i < offset) {
            if (!source_query_syntax_role(ctx, symbol->declaration, XR_XIR_SOURCE_SYNTAX_RECEIVER, 0)) return false;
        } else {
            const SourceParameter *parameter = method.params[i-offset];
            if (!source_query_mode(ctx, symbol->declaration, source_parameter_form(ctx, parameter).passing_mode, source_parameter_form(ctx, parameter).mode_span)) return false;
        }
        symbol->declared_mode=i<offset?method.receiver_mode:source_parameter_form(ctx, method.params[i-offset]).passing_mode;
        if(symbol->declared_mode==XR_PARAM_MOVE)symbol->mutable=true;
        if(!source_hir_parameter_declared(ctx,symbol))return false;
        source_query_binding_type(ctx, symbol);
    }
    return statement(ctx, method.body, false);
}
