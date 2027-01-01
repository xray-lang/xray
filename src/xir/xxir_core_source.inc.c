/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_core_source.inc.c - Closed source origin for intrinsic declarations
 *
 * KEY CONCEPT:
 *   Only this loader binds immutable compiler source to typed intrinsic bodies.
 *   User declarations and serialized facts cannot enter the binding boundary.
 */
#include "xir_core_declarations_source.inc.c"
#include "xxir_core_source_identity.h"

/* The failure enum, the written type of the callback, and the type that its parameter has. */
enum { SOURCE_CORE_TYPES=3 };
static bool source_core_contract(SourceContext *ctx) {
    if (!ctx->core_factory || ctx->graph->spec_count != 1 || ctx->function_count != 16 ||
        !ctx->has_generics || ctx->types.count != SOURCE_CORE_TYPES || !ctx->types.nominals ||
        ctx->types.nominals->count!=1 || ctx->types.interfaces ||
        ctx->slot_count || ctx->defaults.count != 10 || ctx->graph->specs[0].dep_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"core declaration inventory is invalid");
    const XrXirType failure=ctx->functions[2].error_type;
    if (!xr_xir_type_is_enum(&ctx->types,failure))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"core expectation error must be TestFailure");
    uint32_t next=0;
    for (uint32_t f=1;f<=SOURCE_CORE_ASSERTIONS;++f) {
        const XrXirFunction *owner=&ctx->functions[f];
        const XrXirGeneric *generic=&ctx->generics[f];
        const XrCoreIntrinsicDesc *desc=xr_core_intrinsic_by_id((XrCoreBuiltinId)f);
        SourceNode *node=ctx->bodies[f].node;
        uint32_t message=f==2?2:1, count=message+(f==1?1:3);
        if (!node || source_item(ctx, node) != XR_HIR_DEF_FUNCTION || !source_is_exported(ctx, node) ||
            !desc || strcmp(owner->name,desc->source_name) || owner->parameter_count!=count ||
            !owner->parameters || owner->parameters[message]!=XR_XIR_STRING ||
            owner->result!=XR_XIR_UNIT || owner->error_type!=(f==1?XR_XIR_NEVER:failure) ||
            (f!=1 && (owner->parameters[message+1]!=XR_XIR_I64 || owner->parameters[message+2]!=XR_XIR_I64)) ||
            !source_is_block(source_function_decl_form(ctx, node).body) || source_block_form(ctx, source_function_decl_form(ctx, node).body).count)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core assertion declaration is invalid");
        if (f==2) {
            if (owner->parameters[0]!=XR_XIR_TYPE_PARAMETER_BASE || owner->parameters[1]!=XR_XIR_TYPE_PARAMETER_BASE ||
                generic->parameter_count!=1 || xr_xir_binder_kind(generic,0)!=XR_XIR_BINDER_TYPE ||
                generic->constraints[0].markers!=XR_XIR_CONSTRAINT_EQUAL || generic->constraints[0].interface_count)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core equality declaration is invalid");
        } else if (f==3) {
            const XrXirTypeNode *action=xr_xir_callable_signature(&ctx->types,owner->parameters[0]);
            if (!action || action->parameter_count || action->flags ||
                action->element!=XR_XIR_TYPE_PARAMETER_BASE+1 || action->result!=XR_XIR_TYPE_PARAMETER_BASE ||
                generic->parameter_count!=2 || xr_xir_binder_kind(generic,0)!=XR_XIR_BINDER_RESULT_VARIABLE ||
                xr_xir_binder_kind(generic,1)!=XR_XIR_BINDER_TYPE ||
                generic->constraints[1].markers!=XR_XIR_CONSTRAINT_ERROR)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core typed-error declaration is invalid");
        } else if (generic->parameter_count || owner->parameters[0]!=XR_XIR_BOOL)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core condition declaration is invalid");
        for (uint32_t p=message;p<count;++p,++next) {
            const XrXirDefaultBinding *binding=&ctx->defaults.records[next];
            uint32_t helper=1+SOURCE_CORE_UNEQUAL+next;
            if (binding->owner_kind!=XR_XIR_DEFAULT_PARAMETER || binding->owner!=f || binding->ordinal!=p ||
                binding->function!=helper || ctx->functions[helper].parameter_count || ctx->functions[helper].parameters ||
                ctx->functions[helper].result!=owner->parameters[p] ||
                ctx->generics[helper].parameter_count!=generic->parameter_count ||
                (f==2 && ctx->generics[helper].constraints[0].markers!=XR_XIR_CONSTRAINT_EQUAL))
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"core parameter default is invalid");
        }
        XrXirSourceDeclaration *declarations=(XrXirSourceDeclaration *)ctx->query.declarations;
        XrXirSourceDeclaration *declaration=&declarations[ctx->bodies[f].declaration-1];
        declaration->kind=XR_XIR_SOURCE_INTRINSIC;
        declaration->native_identity=desc->id;
    }
    return true;
}

#include "xxir_source_type_uses.inc.c"
#include "xxir_source_construct.inc.c"

static void source_core_dispose(SourceContext *ctx,SourceContext *parent) {
    if(ctx->diagnostic.status!=XR_XIR_OK && parent && !parent->report && !xr_hir_items_has_report(parent->items)) {
        parent->report=ctx->report?ctx->report:xr_hir_items_take_report(ctx->items);ctx->report=NULL;
    }
    xr_frontend_report_free(ctx->report);ctx->report=NULL;
    xr_hir_items_free(ctx->items);ctx->items=NULL;
    xr_xir_typed_body_end(ctx->typed_body);
    xr_xir_typed_body_free(ctx->typed_body);ctx->typed_body=NULL;
    xr_xir_compile_effects_free(ctx->semantic_prepare);ctx->semantic_prepare=NULL;
    xr_xir_escape_builder_free(ctx->escape_builder);ctx->escape_builder=NULL;
    source_release_retired_arrays(ctx);
    xr_xir_compile_construction_free(ctx->construction);
    ctx->construction=NULL;
    while (ctx->memory) {
        SourceMemory *next=ctx->memory->next;
        xr_compile_resources_free(ctx->memory); ctx->memory=next;
    }
    source_tree_free(ctx->tree);ctx->tree=NULL;
    xr_compile_module_graph_free(ctx->graph);
}

static char *source_core_text(SourceContext *ctx, const char *input, size_t length) {
    if (!input) return NULL;
    if (length == SIZE_MAX) {
        source_fail(ctx,NULL,XR_XIR_BUDGET,"core source text size exhausted"); return NULL;
    }
    char *output=source_alloc(ctx,length+1,1);
    if (!output || !source_copy_bytes(ctx,NULL,output,input,length) || !((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    output[length]=0; return output;
}
static char *source_core_string(SourceContext *ctx, const char *input) {
    size_t length;
    return input && source_text_length(ctx,NULL,input,&length) ? source_core_text(ctx,input,length) : NULL;
}

static XrXirSourceType source_core_query_type(XrXirSourceType type, uint32_t declaration, const XrXirType actions[SOURCE_CORE_TYPES]) {
    if ((uint32_t)type.type >= XR_XIR_CONSTRUCTED_TYPE_BASE && (uint32_t)type.type < XR_XIR_CONSTRUCTED_TYPE_BASE+SOURCE_CORE_TYPES)
        type.type = actions[type.type-XR_XIR_CONSTRUCTED_TYPE_BASE];
    if (type.generic_owner) type.generic_owner += declaration;
    return type;
}
/* Semantic and observational identities move together. Core facts keep their
 * generated-source ranges, while their receiving module and declaration IDs
 * are remapped before the producer is destroyed. */
static bool source_core_query_references(SourceContext *ctx, const SourceContext *core,
    uint32_t module, uint32_t first) {
    for (uint32_t i=0;i<core->query.reference_count;++i) {
        XrXirSourceReference original=core->query.references[i];
        XrXirSourceRange selection=core->syntax.references[i];
        original.range.module=selection.module=module;
        if (original.declaration) original.declaration+=first;
        if (original.target) original.target+=first;
        if (original.member && !(original.member=source_owned_text(ctx,original.member))) return false;
        if (!source_query_target_selected_reference(ctx,original.range,selection,
            original.target,original.access)) return false;
        XrXirSourceReference *record=(XrXirSourceReference *)&ctx->query.references[ctx->query.reference_count-1];
        if (!source_copy_bytes(ctx,NULL,record,&original,sizeof(original))) return false;
    }
    for (uint32_t i=0;i<core->syntax.marker_count;++i) {
        XrXirSourceMarker marker=core->syntax.markers[i];
        marker.range.module=module;
        if (marker.declaration) marker.declaration+=first;
        XrXirSourceMarker *records=source_query_append(ctx,ctx->syntax.markers,
            &ctx->syntax.marker_count,&ctx->syntax_marker_capacity,sizeof(*records));
        if (!records) return false;
        ctx->syntax.markers=records;
        if (!source_copy_bytes(ctx,NULL,&records[ctx->syntax.marker_count-1],&marker,sizeof(marker))) return false;
    }
    return true;
}
static bool source_core_query(SourceContext *ctx, const SourceContext *core, uint32_t owners[SOURCE_CORE_ASSERTIONS], const XrXirType actions[SOURCE_CORE_TYPES]) {
    uint32_t module=ctx->query.module_count, first=ctx->query.declaration_count;
    if (core->query.declaration_count!=core->syntax.declaration_count ||
        core->query.reference_count!=core->syntax.reference_count ||
        ctx->query.declaration_count!=ctx->syntax.declaration_count ||
        ctx->query.reference_count!=ctx->syntax.reference_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"core source syntax inventory is incomplete");
    XrXirSourceQueryModule *modules=source_query_append(ctx,ctx->query.modules,
        &ctx->query.module_count,&ctx->query_module_capacity,sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules=modules;
    const XrModuleSpec *spec=&core->graph->specs[0];
    char *identity=source_core_string(ctx,spec->canonical);
    if (!identity) return false;
    modules[module]=(XrXirSourceQueryModule){identity,NULL,spec->source_content_fingerprint};
    for (uint32_t d=0;d<core->query.declaration_count;++d) {
        XrXirSourceDeclaration original=core->query.declarations[d];
        XrXirSourceDeclaration *records=source_query_append(ctx,ctx->query.declarations,
            &ctx->query.declaration_count,&ctx->declaration_capacity,sizeof(*records));
        if (!records) return false;
        ctx->query.declarations=records;
        original.id+=first;
        if (original.parent) original.parent+=first;
        if (original.target) original.target+=first;
        if (original.generic_parent) original.generic_parent+=first;
        original.range.module=module;
        if (original.kind==XR_XIR_SOURCE_INTRINSIC && original.native_identity>=XR_CORE_BUILTIN_EXPECT_EQUAL &&
            original.native_identity<=XR_CORE_BUILTIN_EXPECT) {
            if (original.parameter_count<4) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"expectation has no coordinates");
            original.parameter_count-=2;
        }
        original.type=source_core_query_type(original.type,first,actions);
        original.failure=source_core_query_type(original.failure,first,actions);
        original.name=source_core_string(ctx,original.name);
        original.signature=source_core_string(ctx,original.signature);
        original.parameters=source_library_bytes(ctx,original.parameters,
            original.parameter_count,sizeof(*original.parameters));
        original.generic_constraints=source_library_bytes(ctx,original.generic_constraints,
            original.generic_parameter_count,sizeof(*original.generic_constraints));
        original.type_parameter_kinds=source_library_bytes(ctx,original.type_parameter_kinds,
            original.type_parameter_kinds ? original.generic_parameter_count : 0,sizeof(*original.type_parameter_kinds));
        if (!original.name || (original.parameter_count && !original.parameters) ||
            (original.generic_parameter_count && !original.generic_constraints) ||
            (core->query.declarations[d].type_parameter_kinds && !original.type_parameter_kinds) ||
            (core->query.declarations[d].signature && !original.signature)) return false;
        for (uint32_t p=0;p<original.parameter_count;++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            XrXirSourceType *parameters=(XrXirSourceType *)original.parameters;
            parameters[p]=source_core_query_type(parameters[p],first,actions);
        }
        records[ctx->query.declaration_count-1]=original;
        XrXirSourceDeclarationSyntax fact=core->syntax.declarations[d];
        fact.name.module=module;
        if(!source_display_names_copy(ctx,&fact))return false;
        if (!source_query_syntax_declaration(ctx,fact.name)) return false;
        XrXirSourceDeclarationSyntax *syntax=(XrXirSourceDeclarationSyntax *)&ctx->syntax.declarations[ctx->syntax.declaration_count-1];
        if (!source_copy_bytes(ctx,NULL,syntax,&fact,sizeof(fact))) return false;
    }
    for (uint32_t e=0;e<core->query.expression_count;++e) {
        XrXirSourceExpression *record = source_query_expression_slot(ctx);
        if (!record) return false;
        *record = core->query.expressions[e];
        record->range.module = module;
        record->type = source_core_query_type(record->type,first,actions);
    }
    if (!source_core_query_references(ctx,core,module,first)) return false;
    for (uint32_t i=0;i<SOURCE_CORE_ASSERTIONS;++i) owners[i]=core->bodies[1+i].declaration+first;
    return true;
}

typedef struct SourceCoreMap { uint32_t literal, unequal, equal; XrXirType actions[SOURCE_CORE_TYPES]; } SourceCoreMap;
/* When the program supplies comparisons, the assertion uses the same
 * selector as a generic body. Its first instruction now has a call's own
 * range of values and type arguments before the failure message's. */
static bool source_core_comparison(SourceContext *ctx, uint32_t target, uint32_t equal) {
    XrXirFunction *function = &ctx->functions[target];
    XrXirGeneric *generic = &ctx->generics[target];
    XrXirInstruction *instructions = (XrXirInstruction *)function->instructions;
    if (!function->instruction_count || instructions[0].op != XR_XIR_EQUAL ||
        function->operand_count > UINT32_MAX - 2 || generic->argument_count == UINT32_MAX)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "expectEqual lost its comparison");
    uint32_t *operands = source_alloc(ctx, function->operand_count + 2, sizeof(*operands));
    XrXirType *types = source_alloc(ctx, generic->argument_count + 1, sizeof(*types));
    if (!operands || !types ||
        !source_copy_bytes(ctx, NULL, operands + 2, function->operands, function->operand_count * sizeof(*operands)) ||
        !source_copy_bytes(ctx, NULL, types + 1, generic->arguments, generic->argument_count * sizeof(*types))) return false;
    operands[0] = instructions[0].args[0];
    operands[1] = instructions[0].args[1];
    types[0] = XR_XIR_TYPE_PARAMETER_BASE;
    function->operands = operands;
    function->operand_count += 2;
    generic->arguments = types;
    ++generic->argument_count;
    for (uint32_t i = 1; i < function->instruction_count; ++i) {
        XrXirInstruction *op = &instructions[i];
        if (xr_xir_op_uses_operand_table(op->op) && op->args[1]) op->args[0] += 2;
        if (xr_xir_op_uses_type_arguments(op->op) && op->type_arguments[1]) ++op->type_arguments[0];
    }
    instructions[0] = (XrXirInstruction){.op = XR_XIR_CALL, .type = XR_XIR_BOOL, .immediate = equal,
        .args = {0, 2}, .type_arguments = {0, 1}};
    return true;
}

static bool source_core_function_copy(SourceContext *ctx, const XrXirModule *module,
    uint32_t source, uint32_t target, SourceCoreMap map) {
    const XrXirFunction *original=&module->functions[source];
    XrXirFunction *function=&ctx->functions[target];
    *function=*original;
    if ((uint32_t)function->error_type>=XR_XIR_CONSTRUCTED_TYPE_BASE &&
        (uint32_t)function->error_type<XR_XIR_CONSTRUCTED_TYPE_BASE+SOURCE_CORE_TYPES)
        function->error_type=map.actions[function->error_type-XR_XIR_CONSTRUCTED_TYPE_BASE];
    function->name=source_core_text(ctx,original->name,original->name_length);
    function->parameters=source_library_bytes(ctx,original->parameters,
        original->parameter_count,sizeof(*original->parameters));
    function->consume_parameters=source_library_bytes(ctx,original->consume_parameters,
        original->consume_parameter_count,sizeof(*original->consume_parameters));
    function->escaping_parameters=source_library_bytes(ctx,original->escaping_parameters,
        original->escaping_parameter_count,sizeof(*original->escaping_parameters));
    function->blocks=source_library_bytes(ctx,original->blocks,
        original->block_count,sizeof(*original->blocks));
    function->operands=source_library_bytes(ctx,original->operands,
        original->operand_count,sizeof(*original->operands));
    XrXirInstruction *instructions=source_library_bytes(ctx,original->instructions,
        original->instruction_count,sizeof(*original->instructions));
    function->instructions=instructions;
    if (!function->name || !function->blocks || !instructions ||
        (original->parameter_count && !function->parameters) ||
        (original->consume_parameter_count && !function->consume_parameters) ||
        (original->escaping_parameter_count && !function->escaping_parameters) ||
        (original->operand_count && !function->operands)) return false;
    for (uint32_t p=0;p<function->parameter_count;++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirType *parameters=(XrXirType *)function->parameters;
        if ((uint32_t)parameters[p]>=XR_XIR_CONSTRUCTED_TYPE_BASE && (uint32_t)parameters[p]<XR_XIR_CONSTRUCTED_TYPE_BASE+SOURCE_CORE_TYPES)
            parameters[p]=map.actions[parameters[p]-XR_XIR_CONSTRUCTED_TYPE_BASE];
    }
    for (uint32_t i=0;i<original->instruction_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (instructions[i].op==XR_XIR_CONST_STRING) instructions[i].immediate+=map.literal;
        if (instructions[i].op==XR_XIR_CALL) instructions[i].immediate=map.unequal;
        if (xr_xir_spawn_name(&instructions[i])) instructions[i].targets[0]+=map.literal;
        if ((uint32_t)instructions[i].type>=XR_XIR_CONSTRUCTED_TYPE_BASE && (uint32_t)instructions[i].type<XR_XIR_CONSTRUCTED_TYPE_BASE+SOURCE_CORE_TYPES)
            instructions[i].type=map.actions[instructions[i].type-XR_XIR_CONSTRUCTED_TYPE_BASE];
    }
    if (module->generics) {
        XrXirGeneric generic=module->generics[source];
        generic.constraints=source_library_bytes(ctx,generic.constraints,generic.parameter_count,sizeof(*generic.constraints));
        generic.arguments=source_library_bytes(ctx,generic.arguments,generic.argument_count,sizeof(*generic.arguments));
        generic.parameter_kinds=source_library_bytes(ctx,generic.parameter_kinds,
            generic.parameter_kinds ? generic.parameter_count : 0,sizeof(*generic.parameter_kinds));
        if ((generic.parameter_count && !generic.constraints) || (generic.argument_count && !generic.arguments) ||
            (module->generics[source].parameter_kinds && !generic.parameter_kinds)) return false;
        ctx->generics[target]=generic;
        ctx->has_generics |= generic.parameter_count!=0;
    }
    if (source == 2 && map.equal && !source_core_comparison(ctx, target, map.equal - 1)) return false;
    ctx->identities[target]=module->declarations->functions[source];
    ctx->identities[target].module=ctx->module_count;
    ctx->bodies[target].module=ctx->module_count;
    ctx->bodies[target].checked_library=true;
    ctx->bodies[target].parameters=(XrXirType *)function->parameters;
    return source_parameter_names_import_function(ctx,module,source,target);
}

/* Each installed copy belongs to its receiving Source birth. The immutable
 * factory identity does not identify two distinct copies inside one Program. */
static bool source_core_install_identity(SourceContext *ctx,const XrXirSourceModule *original,
    char **output,uint32_t *length) {
    if (!ctx->graph || ctx->graph->entry_index<0 || ctx->graph->entry_index>=ctx->graph->spec_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"core receiving module is absent");
    const char *root=ctx->graph->specs[ctx->graph->entry_index].canonical;
    size_t count=0;
    if (!source_text_length(ctx,NULL,root,&count)) return false;
    if (count>UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"core receiving identity is too long");
    static const char prefix[]="xray-core-copy-v1.";
    uint64_t extent=sizeof(prefix)-1+(uint64_t)count*2+1+(uint64_t)original->name_length*2;
    if (extent>UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"core receiving identity is too long");
    uint32_t size=(uint32_t)extent;
    char *identity=source_alloc(ctx,(uint64_t)size+1,1);
    if (!identity || !source_copy_bytes(ctx,NULL,identity,prefix,sizeof(prefix)-1)) return false;
    size_t at=sizeof(prefix)-1;
    static const char hex[]="0123456789abcdef";
    for(unsigned part=0;part<2;++part) {
        const unsigned char *bytes=(const unsigned char *)(part ? original->name : root);
        size_t segment_length=part ? original->name_length : count;
        for(size_t i=0;i<segment_length;++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            identity[at++]=hex[bytes[i]>>4];identity[at++]=hex[bytes[i]&15];
        }
        if (!part) identity[at++]='.';
    }
    identity[size]=0;
    const XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,identity,NULL};
    char *canonical=NULL;
    XrModuleStatus status=xr_compile_module_identity_from_logical(ctx->compile.resources,&authority,"",&canonical);
    if (status!=XR_MODULE_OK)
        return source_module_fail(ctx,NULL,status,"core receiving identity construction failed");
    size_t canonical_length=0;char *owned=NULL;
    if (source_text_length(ctx,NULL,canonical,&canonical_length)) {
        if (canonical_length>UINT32_MAX)
            source_fail(ctx,NULL,XR_XIR_BUDGET,"core receiving identity is too long");
        else owned=source_core_text(ctx,canonical,(uint32_t)canonical_length);
    }
    xr_compile_resources_free(canonical);
    if (!owned) return false;
    *output=owned;*length=(uint32_t)canonical_length;return true;
}
static bool source_core_install(SourceContext *ctx, const SourceContext *core,
    const XrXirArtifact *artifact) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    uint32_t first=ctx->function_count, count=module->function_count;
    if (first > ctx->function_capacity || count > ctx->function_capacity-first ||
        first > ctx->compile.limits.functions || count > ctx->compile.limits.functions-first ||
        ctx->module_count==UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"core declaration capacity exhausted");
    uint32_t literal=ctx->literal_count;
    const SourceName *unequal=source_tree_name(ctx,ctx->tree->view.library[XR_HIR_LIBRARY_UNEQUAL]);
    const SourceName *equal=unequal ? source_tree_name(ctx,ctx->tree->view.library[XR_HIR_LIBRARY_EQUAL]) : NULL;
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    SourceCoreMap map={.literal=literal,.unequal=unequal ? unequal->index : first+SOURCE_CORE_UNEQUAL,
        .equal=equal ? equal->index+1 : 0};
    if (!module->types || module->types->count!=SOURCE_CORE_TYPES || !ctx->prelude_module)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"assertion call requires the prelude");
    const SourceName *failure=find_name(ctx,ctx->names[ctx->prelude_module-1],XIR_TEST_FAILURE_NAME);
    if (!failure || failure->kind!=SOURCE_NOMINAL || !xr_xir_type_is_enum(&ctx->types,failure->type))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"assertion prelude lacks TestFailure");
    for (uint32_t t=0;t<SOURCE_CORE_TYPES;++t) {
        if ((XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t)==module->functions[2].error_type)
            map.actions[t]=failure->type;
        else if (!source_intern_type(ctx,module->types->nodes[t],&map.actions[t])) return false;
    }
    for (uint32_t l=0;l<module->declarations->literal_count;++l) {
        const XrXirLiteral *original=&module->declarations->literals[l];
        char *bytes=source_library_bytes(ctx,original->bytes,original->length,1);
        uint32_t id;
        if ((original->length && !bytes) ||
            !source_literal_append(ctx,NULL,bytes,original->length,&id)) return false;
    }
    for (uint32_t f=0;f<count;++f)
        if (!source_core_function_copy(ctx,module,f,first+f,map)) return false;
    uint32_t declarations[SOURCE_CORE_ASSERTIONS];
    if (!source_core_query(ctx,core,declarations,map.actions)) return false;
    XrXirSourceModule *modules=source_alloc(ctx,(size_t)ctx->module_count+1,sizeof(*modules));
    if (!modules) return false;
    if (!source_copy_bytes(ctx, NULL, modules, ctx->modules, ctx->module_count*sizeof(*modules))) return false;
    const XrXirSourceModule *original=&module->declarations->modules[0];
    char *identity=NULL;uint32_t length=0;
    if (!source_core_install_identity(ctx,original,&identity,&length)) return false;
    modules[ctx->module_count]=(XrXirSourceModule){identity,length,NULL,0,first,0,XR_XIR_MODULE_FRESH_STORAGE};
    ctx->modules=modules;
    if (!source_module_dependency(ctx,ctx->module_count,ctx->prelude_module-1) ||
        (equal && !source_module_dependency(ctx,ctx->module_count,ctx->bodies[equal->index].module)) ||
        (unequal && !source_module_dependency(ctx,ctx->module_count,ctx->bodies[unequal->index].module))) return false;
    for (uint32_t d=0;d<module->defaults->count;++d) {
        const XrXirDefaultBinding *binding=&module->defaults->records[d];
        if (!source_default_binding_add(ctx,NULL,first+binding->owner,
            binding->ordinal,first+binding->function)) return false;
    }
    for (uint32_t i=0;i<SOURCE_CORE_ASSERTIONS;++i) {
        SourceName *symbol=source_alloc(ctx,1,sizeof(*symbol));
        if (!symbol) return false;
        symbol->name=ctx->functions[first+1+i].name;
        symbol->kind=SOURCE_FUNCTION; symbol->index=first+1+i;
        symbol->module=ctx->module_count; symbol->declaration=declarations[i];
        ctx->bodies[first+1+i].declaration=declarations[i];
        if (i==3) ctx->expect=symbol;
        else if (i==2) ctx->expect_throws=symbol;
        else if (i==1) ctx->expect_equal=symbol;
        else ctx->assertion=symbol;
    }
    ctx->function_count+=count; ++ctx->module_count;
    return true;
}

/* There is no external syntax, resource or identity input at this boundary.
 * The signature and default expression are parsed from one immutable source;
 * ordinary checking then qualifies the internally bound executable body. */
static bool source_core_load(SourceContext *ctx, SourceNode *site) {
    SourceContext core={0};
    core.compile=ctx->compile; core.target=ctx->target; core.request=ctx->request; core.linkage_kind=XR_XIR_LIBRARY; core.core_factory=true;
    core.remaining_blocks=core.compile.limits.blocks;
    core.remaining_instructions=core.compile.limits.instructions;
    XrCompilerSession *session=NULL;
    XrCompileResourceStatus opened=xr_compile_session_new(ctx->compile.resources,&session);
    XrModuleResolverConfig config={0};
    XrModuleResolver *resolver=NULL;
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,XIR_CORE_SOURCE_NAMESPACE,NULL};
    XrXirSourceResult result={0};
    char *error=NULL;
    if (opened==XR_COMPILE_RESOURCE_OK && core.request)
        opened=xr_compile_session_bind_request(session,core.request);
    if (opened!=XR_COMPILE_RESOURCE_OK) source_fail(&core,NULL,xir_compile_resource_status(opened),
        "core source session allocation failed");
    else {
        XrModuleStatus status=xr_compile_module_resolver_new(ctx->compile.resources,&config,&resolver);
        if (status==XR_MODULE_OK)
            status=xr_compile_module_graph_new(ctx->compile.resources,session,resolver,&core.graph);
        if (status==XR_MODULE_OK)
            status=xr_compile_module_graph_build_source(core.graph,&authority,xir_core_declaration_source,&error);
        if (status == XR_MODULE_OK) status = xr_compile_module_graph_topological_sort(core.graph);
        if (status != XR_MODULE_OK)
            source_module_fail(&core,NULL,status,error ? error : "core source graph is invalid");
        else if (core.graph->has_cycle)
            source_fail(&core,NULL,XR_XIR_BAD_STRUCTURE,"core source graph contains a cycle");
        else if (source_tree_open(&core))
            source_construct(&core,&result);
    }
    bool ok=core.diagnostic.status==XR_XIR_OK && result.checked && source_core_install(ctx,&core,result.checked);
    if (!ok && ctx->diagnostic.status==XR_XIR_OK)
        source_fail(ctx,site,core.diagnostic.status==XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : core.diagnostic.status,
            core.diagnostic.message[0] ? core.diagnostic.message : "core source construction failed");
    xr_xir_compile_source_result_free(&result);
    source_core_dispose(&core,ctx);
    xr_compile_module_resolver_free(resolver);
    xr_compile_session_free(session);
    xr_compile_resources_free(error);
    return ok;
}

static SourceName *source_core_assertion(SourceContext *ctx, SourceNode *site, uint32_t intrinsic) {
    if (!ctx->assertion && !source_core_load(ctx,site)) return NULL;
    SourceName *symbol=intrinsic==XR_CORE_BUILTIN_ASSERT ? ctx->assertion :
        intrinsic==XR_CORE_BUILTIN_EXPECT ? ctx->expect :
        intrinsic==XR_CORE_BUILTIN_EXPECT_EQUAL ? ctx->expect_equal :
        intrinsic==XR_CORE_BUILTIN_EXPECT_THROWS ? ctx->expect_throws : NULL;
    if (!symbol) return NULL;
    XrXirSourceModule *module=&ctx->modules[ctx->module];
    for (uint32_t d=0;d<module->dependency_count;++d) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        if (module->dependencies[d]==symbol->module) return symbol;
    }
    uint32_t *dependencies=source_alloc(ctx,(size_t)module->dependency_count+1,sizeof(*dependencies));
    if (!dependencies) return NULL;
    if (module->dependency_count && !source_copy_bytes(ctx, site, dependencies, module->dependencies,
        module->dependency_count*sizeof(*dependencies))) return NULL;
    dependencies[module->dependency_count++]=symbol->module;
    module->dependencies=dependencies;
    return symbol;
}
