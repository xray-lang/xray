/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_ground_type.inc.c - Declaration type facts without evaluating values
 */
static bool source_ground_depth(SourceContext *ctx,SourceNode *node,uint32_t depth) {
    return depth<128 || source_fail(ctx,node,XR_XIR_BUDGET,"ground type collection depth exhausted");
}
/* A named receiver and a bare read use the same resolved binding. Only an
 * import can name an exported slot; local and module facts use the binding
 * visible at this exact read, including any shadowing. */
static bool source_ground_binding(SourceContext *ctx,SourceNode *node,SourceName *binding,
    SourceExpectedType *output,uint32_t *read_claims) {
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    if (!binding) return true;
    if (source_form(ctx, node)==AST_VARIABLE && binding->kind==SOURCE_IMPORT)
        return source_exported_const_ground(ctx,binding,binding->imported,output);
    if (binding->kind==SOURCE_UNIT_LOCAL || binding->kind==SOURCE_UNIT_SLOT) {
        *output=(SourceExpectedType){true,XR_XIR_UNIT,false,false};
    } else if (binding->kind==SOURCE_LOCAL || binding->kind==SOURCE_SLOT) {
        SourceNarrowing fact=source_symbol_fact(ctx,binding);
        *output=(SourceExpectedType){true,source_refined_type(ctx,binding,fact),false,false};
        if (read_claims) *read_claims=fact.prefix;
    }
    return true;
}
static bool source_ground_read_type(SourceContext *ctx, SourceNode *node, uint32_t depth,
    SourceExpectedType *output, uint32_t *read_claims) {
    *output=(SourceExpectedType){false,XR_XIR_UNIT, false, false};
    if (read_claims) *read_claims = 0;
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return node==NULL;
    if (!source_ground_depth(ctx,node,depth)) return false;
    if (source_form(ctx, node)==AST_GROUPING)
        return source_ground_read_type(ctx, source_grouping_form(ctx, node), depth+1, output, read_claims);
    if (source_form(ctx, node)==AST_FORCE_UNWRAP) {
        uint32_t claims;
        if (!source_ground_read_type(ctx, source_unary_form(ctx, node).operand, depth+1, output, &claims)) return false;
        /* Flow narrowing already removed any layers this read can claim. */
        if (claims) --claims;
        else if (output->present) output->type = xr_xir_typed_nullable_force_hint(&ctx->types, output->type);
        if (read_claims) *read_claims = claims;
        return true;
    }
    if (source_form(ctx, node)==AST_IS_EXPR) {
        /* A runtime class-identity test always yields Bool. */
        *output=(SourceExpectedType){true,XR_XIR_BOOL,false,false};return true;
    }
    if(source_form(ctx, node)==AST_FIXED_BYTES_LITERAL) {
        if(!source_fixed_literal_type(ctx,node,&output->type))return false;
        output->present=true;return true;
    }
    if (source_form(ctx, node)==AST_COPY_EXPR) {
        if (!source_ground_type(ctx,source_unary_form(ctx, node).operand,depth+1,output)) return false;
        return !output->present || source_copy_result_type(ctx,output->type,&output->type);
    }
    if (source_form(ctx, node)==AST_MOVE_EXPR) return source_ground_type(ctx,source_move_expr_form(ctx, node).expr,depth+1,output);
    if (source_form(ctx, node)==AST_UNSAFE_EXPR) {
        SourceNode *block=source_unsafe_expr_form(ctx, node).operand;
        if (!block || source_form(ctx, block)!=AST_BLOCK) return true;
        int count=source_block_form(ctx, block).count;
        SourceNode *last=count?source_block_form(ctx, block).statements[count-1]:NULL;
        if (last && source_form(ctx, last)==AST_EXPR_STMT) return source_ground_type(ctx,source_expr_stmt_form(ctx, last),depth+1,output);
        *output=(SourceExpectedType){true,XR_XIR_UNIT,false,false};return true;
    }
    if (source_form(ctx, node)==AST_COMPTIME_EXPR) {
        SourceNode *child=source_comptime_expr_form(ctx, node).expr;
        if (!child || source_form(ctx, child)==AST_BLOCK) return true;
        if (source_form(ctx, child)==AST_LITERAL_TRUE || source_form(ctx, child)==AST_LITERAL_FALSE) {
            *output=(SourceExpectedType){true,XR_XIR_BOOL,false,false};return true;
        }
        if (source_form(ctx, child)==AST_CALL_EXPR && source_call_expr_form(ctx, child).callee &&
            source_form(ctx, source_call_expr_form(ctx, child).callee)==AST_VARIABLE) {
            SourceName *binding=visible_name(ctx,source_variable_form(ctx, source_call_expr_form(ctx, child).callee).name);
            if (binding && binding->kind==SOURCE_FUNCTION && !ctx->generics[binding->index].parameter_count)
                *output=(SourceExpectedType){true,ctx->functions[binding->index].result,false,false};
            return true;
        }
        /* Detached lowering resolves every value independently. Unknown ground
         * facts stay unknown and cannot bind a runtime local into a thunk. */
        return true;
    }
    if (source_form(ctx, node)==AST_AWAIT_EXPR) {
        SourceExpectedType task;
        if (!source_ground_type(ctx,source_await_expr_form(ctx, node).expr,depth+1,&task)) return false;
        const XrXirTypeNode *type=task.present ? xr_xir_type_node(&ctx->types,task.type) : NULL;
        if (type && type->kind==XR_XIR_TYPE_TASK) *output=(SourceExpectedType){true,type->element,false, false};
        return true;
    }
    if (source_form(ctx, node)==AST_GO_EXPR) {
        SourceName *binding,*target;
        if (!source_go_target(ctx,node,&binding,&target)) return false;
        if (target && !ctx->generics[target->index].parameter_count) {
            if (!source_task_type(ctx,source_go_expr_form(ctx, node).expr,ctx->functions[target->index].result,
                ctx->functions[target->index].error_type,&output->type)) return false;
            output->present=true;
        }
        return true;
    }
    if (source_form(ctx, node)==AST_VARIABLE || source_form(ctx, node)==AST_THIS_EXPR) {
        SourceName *binding=visible_name(ctx,source_form(ctx, node)==AST_VARIABLE ? source_variable_form(ctx, node).name : "this");
        return source_ground_binding(ctx,node,binding,output,read_claims);
    }
    if (source_form(ctx, node)==AST_INDEX_GET) {
        SourceExpectedType receiver;
        if (!source_ground_type(ctx,source_index_get_form(ctx, node).array,depth+1,&receiver)) return false;
        if (receiver.present && xr_xir_typed_tuple_kind(&ctx->types,receiver.type)!=XR_XIR_TYPED_TUPLE_OTHER) {
            uint32_t field=0;
            if (!source_tuple_subscript(ctx,source_index_get_form(ctx, node).index,receiver.type,&field)) return false;
            XrXirType type=XR_XIR_UNIT;const char *reason=NULL;
            XrXirStatus status=xr_xir_typed_tuple_field_type(&ctx->types,receiver.type,field,ctx->request,&type,&reason);
            if(status!=XR_XIR_OK)return source_fail(ctx,source_index_get_form(ctx, node).index,status,reason?reason:"Tuple field type is invalid");
            *output=(SourceExpectedType){true,type,false,false};return true;
        }
        if (receiver.present && xr_xir_type_is_array(&ctx->types,receiver.type))
            *output=(SourceExpectedType){true,xr_xir_array_element(&ctx->types,receiver.type), false, false};
        if(receiver.present && xr_xir_type_is_fixed_array(&ctx->types,receiver.type))
            *output=(SourceExpectedType){true,
                xr_xir_fixed_array_element(&ctx->types,receiver.type),false,false};
        if (receiver.present && xr_xir_type_is_pointer(&ctx->types,receiver.type))
            *output=(SourceExpectedType){true,XR_XIR_U8,false,false};
        uint32_t kind=0;XrXirType element=XR_XIR_UNIT;
        if (receiver.present && source_view_shape(ctx,receiver.type,&kind,&element))
            *output=(SourceExpectedType){true,element,false,false};
        return true;
    }
    SourceNode *member=node;
    bool call=source_form(ctx, node)==AST_CALL_EXPR;
    if (call) member=source_call_expr_form(ctx, node).callee;
    if (call && member && source_form(ctx, member)==AST_VARIABLE) {
        SourceName *binding=visible_name(ctx,source_variable_form(ctx, member).name);
        if (binding && (binding->kind==SOURCE_LOCAL || binding->kind==SOURCE_SLOT)) {
            const XrXirTypeNode *signature=xr_xir_callable_signature(&ctx->types,binding->type);
            if (signature) *output=(SourceExpectedType){true,signature->result, false, false};
        }
        return true;
    }
    if (!member || source_form(ctx, member)!=AST_MEMBER_ACCESS) return true;
    if (call && source_string_static_receiver(ctx,member)) {
        bool from_rune=source_text_same(ctx,node,source_member_access_form(ctx, member).name,"fromRune");
        bool join=source_text_same(ctx,node,source_member_access_form(ctx, member).name,"join");
        if (from_rune || join) {
            if (from_rune ? !source_string_from_rune_signature(ctx,node,NULL) :
                !source_string_join_signature(ctx,node,NULL)) return false;
            *output=(SourceExpectedType){true,XR_XIR_STRING,false,false};
            return true;
        }
    }
    /* A Thread's element is its body's result, known once the body lowers. */
    if (call && source_thread_spawn_callee(ctx, member)) return true;
    if (call) {
        SourceName *json = source_json_callable(ctx, member);
        if (json) {
            if (!ctx->generics[json->index].parameter_count)
                *output = (SourceExpectedType){.present = true, .type = ctx->functions[json->index].result};
            return true;
        }
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
    }
    if (call && source_json_member(ctx, member, "value")) {
        if (!source_json_value_arguments(ctx, node)) return false;
        *output = (SourceExpectedType){.present = true, .type = XR_XIR_JSON_VALUE};
        return true;
    }
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (call && source_pointer_namespace(ctx,source_member_access_form(ctx, member).object)) {
        if (!source_pointer_namespace_type(ctx,source_member_access_form(ctx, member).object,&output->type)) return false;
        output->present=true;return true;
    }
    SourceNode *object=source_member_access_form(ctx, member).object;
    bool named=object && source_form(ctx, object)==AST_VARIABLE;
    SourceName *binding=named ? visible_name(ctx,source_variable_form(ctx, object).name) : NULL;
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    if (binding && binding->kind==SOURCE_MODULE) {
        if (call) {
            if (source_mem_module(ctx,binding->module) &&
                source_text_same(ctx,node,source_member_access_form(ctx, member).name,"withSliceMut")) {
                *output=(SourceExpectedType){true,XR_XIR_UNIT,false,false};return true;
            }
            SourceName *target=imported_declaration(ctx,binding,source_member_access_form(ctx, member).name);
            if (!target) return false;
            if (target->kind==SOURCE_FUNCTION && target->index<ctx->function_count &&
                !ctx->generics[target->index].parameter_count)
                *output=(SourceExpectedType){true,ctx->functions[target->index].result,false,false};
            return true;
        }
        if (!source_exported_const_ground(ctx,binding,source_member_access_form(ctx, member).name,output)) return false;
        if (output->present) return true;
    }
    if (call && source_array_static_receiver(ctx, object)) {
        const XrNativeMemberDeclaration *native = source_array_member(ctx, member, source_member_access_form(ctx, member).name);
        if (!native || native->operation != XR_NATIVE_OPERATION_ARRAY_WITH_CAPACITY || !native->is_static)
            return source_fail(ctx, member, XR_XIR_BAD_TYPE, "Array static member has no admitted result contract");
        if (!source_array_static_type(ctx, object, XR_XIR_UNIT, &output->type)) return false;
        output->present = true; return true;
    }
    if (call) {
        SourceStaticMethod selected = {0};
        if (!source_static_select(ctx, member, binding, true, &selected)) return false;
        if (selected.method) {
            *output = (SourceExpectedType){.present = true, .type = ctx->functions[selected.method->index].result};
            return true;
        }
    }
    SourceExpectedType receiver={0};
    if (named) {
        if (!source_ground_depth(ctx,object,depth+1) ||
            !source_ground_binding(ctx,object,binding,&receiver,NULL)) return false;
    } else if (!source_ground_type(ctx,object,depth+1,&receiver)) return false;
    /* A literal can supply the receiver of a cursor without evaluating it.
     * The recursive ground read already bounded the grouping depth. */
    if (call && !receiver.present) {
        SourceNode *base=source_member_access_form(ctx, member).object;
        while (base && source_form(ctx, base)==AST_GROUPING) base=source_grouping_form(ctx, base);
        if (base && source_form(ctx, base)==AST_LITERAL_STRING && source_text_same(ctx,node,source_member_access_form(ctx, member).name,"runes"))
            receiver=(SourceExpectedType){true,XR_XIR_STRING,false,false};
    }
    if (call && receiver.present && receiver.type==XR_XIR_STRING) {
        const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
        const XrNativeMemberDeclaration *method=source_native_member(ctx,native,source_member_access_form(ctx, member).name);
        if (method && method->operation==XR_NATIVE_OPERATION_STRING_RUNES) {
            if (!source_string_runes_signature(ctx,node,receiver.type,method,&output->type)) return false;
            output->present=true;
            return true;
        }
        if (source_string_bytes_contract(ctx, node,receiver.type,method)) {
            if (!source_string_bytes_type(ctx,&output->type)) return false;
            output->present=true;
            return true;
        }
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    }
    if (call && receiver.present && xr_xir_type_is_pointer(&ctx->types,receiver.type)) {
        const char *name=source_member_access_form(ctx, member).name;
        if (source_text_same(ctx,node,name,"offset")) *output=receiver;
        else if (source_text_same(ctx,node,name,"deref")) *output=(SourceExpectedType){true,XR_XIR_U8,false,false};
        else if (source_text_same(ctx,node,name,"copyFromNonOverlapping")) *output=(SourceExpectedType){true,XR_XIR_UNIT,false,false};
        return true;
    }
    const XrXirTypeNode *iterator=receiver.present ? xr_xir_type_node(&ctx->types,receiver.type) : NULL;
    if(call && iterator && iterator->kind==XR_XIR_TYPE_ITERATOR) {
        const XrNativeMemberDeclaration *native=source_iterator_member(ctx,member,source_member_access_form(ctx, member).name);
        if(!native) return false;
        *output=(SourceExpectedType){true,native->operation==XR_NATIVE_OPERATION_ITERATOR_HAS_NEXT ?
            XR_XIR_BOOL : iterator->element,false,false};return true;
    }
    if (call && (!receiver.present || xr_xir_type_is_integer(receiver.type))) {
        if (!source_integer_ground_result(ctx,node,receiver,output)) return false;
        if (output->present) return true;
    }
    if (call && (!receiver.present || source_scalar_identity(receiver.type))) {
        if (!source_scalar_ground_result(ctx,node,receiver,output)) return false;
        if (output->present) return true;
    }
    if (receiver.present && xr_xir_type_is_array(&ctx->types, receiver.type)) {
        const XrNativeMemberDeclaration *native = source_array_member(ctx, member, source_member_access_form(ctx, member).name);
        if (!native || native->is_method != call || native->is_static) return true;
        if (native->operation == XR_NATIVE_OPERATION_ARRAY_CAPACITY)
            *output = (SourceExpectedType) {true, XR_XIR_I64, false, false};
        else if (native->operation == XR_NATIVE_OPERATION_ARRAY_RESERVE)
            *output = receiver;
        return true;
    }
    if (!receiver.present || !xr_xir_type_is_nominal(&ctx->types,receiver.type)) return true;
    const XrXirTypeNode *found=xr_xir_type_node(&ctx->types,receiver.type);
    SourceSubstitution substitution={found->nominal.arguments,found->nominal.argument_count};
    uint32_t owner=found->nominal.declaration;
    if (call) {
        SourceName *method=source_method_find(ctx,receiver.type,source_member_access_form(ctx, member).name);
        if (!method || ctx->generics[method->index].parameter_count!=substitution.count) return true;
        if (!source_substitute(ctx,&substitution,ctx->functions[method->index].result,0,&output->type)) return false;
        output->present=true;return true;
    }
    const XrXirNominalDeclaration *declaration=&ctx->nominals.declarations[owner];
    for (uint32_t f=0;f<declaration->field_count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirNominalField *field=&declaration->fields[f];
        const char *name=source_member_access_form(ctx, member).name;
        if (source_text_size(ctx, name)!=field->name.length || !source_span_same(ctx, NULL, name, field->name.bytes, field->name.length)) continue;
        if (!source_substitute(ctx,&substitution,field->type,0,&output->type)) return false;
        output->present=true;break;
    }
    return true;
}

static bool source_ground_type(SourceContext *ctx, SourceNode *node, uint32_t depth, SourceExpectedType *output) {
    return source_ground_read_type(ctx, node, depth, output, NULL);
}
