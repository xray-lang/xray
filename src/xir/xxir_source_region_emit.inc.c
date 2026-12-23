/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_region_emit.inc.c - Private region identities become XIR once
 *
 * KEY CONCEPT:
 *   The source checker owns recipes and patches only region identities. This
 *   consumer maps their value, control and cleanup references without rechecking AST.
 */
#include "xxir_operand_roles.h"
static bool source_hir_default_projection(SourceContext *,SourceValue,XrHirBodyProjection *);
static bool begin_block(SourceContext *);
static bool source_recipe_append(SourceContext *,XrXirInstruction,SourceValue *);
typedef struct SourceRecipeRole { uint8_t values, edges; } SourceRecipeRole;
static const SourceRecipeRole source_recipe_roles[XR_XIR_OP_COUNT]={
    {0,0},
#define XR_XIR_OP(name,stages,rule,values,edges,terminal) {values,edges},
#include "xxir_ops.def"
#undef XR_XIR_OP
};
static bool source_region_id(const uint32_t *map,uint32_t count,uint32_t id,uint32_t *out) {
    if (id>=count || map[id]==UINT32_MAX) return false;
    *out=map[id]; return true;
}
#include "xxir_source_throw_map.inc.c"
#include "xxir_source_handler_map.inc.c"
#include "xxir_source_cleanup_expand.inc.c"
/* Dead catch bindings have no runtime predecessor. Their sentinel is retained
 * only in the private initialization snapshot; executable sealing never accepts
 * it. Control edges and recipe definitions always require real identities. */
static bool source_region_value(const uint32_t *map,uint32_t count,uint32_t id,uint32_t *out,bool seal) {
    if (!seal && id==UINT32_MAX) { *out=id; return true; }
    return source_region_id(map,count,id,out);
}
/* Checked arena layout; empty views consume neither padding nor storage. */
static bool source_region_span(size_t *bytes,uint32_t count,size_t element,
    size_t alignment,size_t *offset) {
    size_t padding=count ? (alignment-*bytes%alignment)%alignment : 0;
    if (*bytes>SIZE_MAX-padding) return false;
    *offset=*bytes+padding;
    if (count>(SIZE_MAX-*offset)/element) return false;
    *bytes=*offset+(size_t)count*element;
    return true;
}
_Static_assert(_Alignof(SourceMemory)>=_Alignof(XrXirInstruction) &&
    _Alignof(SourceMemory)>=_Alignof(XrXirBlock) &&
    _Alignof(SourceMemory)>=_Alignof(uint32_t) &&
    _Alignof(SourceMemory)>=_Alignof(XrXirSourceDebugPoint) &&
    sizeof(SourceMemory)%_Alignof(XrXirInstruction)==0,
    "source arena must align instruction storage");
typedef struct SourceRegionSize { uint32_t count, block_count, operand_count; } SourceRegionSize;
typedef struct SourceRegionOutput {
    XrXirInstruction *instructions;
    XrXirBlock *blocks;
    uint32_t *operands;
    XrXirSourceDebugPoint *points;
    SourceLexicalInstruction *lexical_instructions;
} SourceRegionOutput;
static bool source_region_output_allocate(SourceContext *ctx,
    SourceRegionSize body,SourceRegionOutput *output) {
    /* All published arrays share one arena owner and retain distinct views. */
    size_t output_bytes=0,instruction_offset=0,block_offset=0,operand_offset=0,point_offset=0,scope_offset=0;
    if (!source_region_span(&output_bytes,body.count,sizeof(XrXirInstruction),
            _Alignof(XrXirInstruction),&instruction_offset) ||
        !source_region_span(&output_bytes,body.block_count,sizeof(XrXirBlock),
            _Alignof(XrXirBlock),&block_offset) ||
        !source_region_span(&output_bytes,body.operand_count,sizeof(uint32_t),
            _Alignof(uint32_t),&operand_offset) ||
        !source_region_span(&output_bytes,body.count,sizeof(XrXirSourceDebugPoint),
            _Alignof(XrXirSourceDebugPoint),&point_offset) ||
        !source_region_span(&output_bytes,body.count,sizeof(SourceLexicalInstruction),
            _Alignof(SourceLexicalInstruction),&scope_offset)) {
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"source region output size exhausted");
    }
    unsigned char *storage=output_bytes ? source_alloc(ctx,1,output_bytes) : NULL;
    if (output_bytes && !storage) return false;
    output->instructions=body.count ? (XrXirInstruction *)(storage+instruction_offset) : NULL;
    output->blocks=body.block_count ? (XrXirBlock *)(storage+block_offset) : NULL;
    output->operands=body.operand_count ? (uint32_t *)(storage+operand_offset) : NULL;
    output->points=body.count ? (XrXirSourceDebugPoint *)(storage+point_offset) : NULL;
    output->lexical_instructions=body.count ? (SourceLexicalInstruction *)(storage+scope_offset) : NULL;
    return true;
}
#include "xxir_source_region_seal.inc.c"
#include "xxir_source_release.inc.c"
/* How many releases go in front of a recipe. */
static uint32_t source_region_releases(const SourceReleasePlan *plan,uint32_t recipe) {
    uint32_t count=0;
    for (uint32_t row=plan->count?plan->first[recipe]:SOURCE_RELEASE_NONE;row!=SOURCE_RELEASE_NONE;row=plan->rows[row].next) ++count;
    return count;
}
/* A template only interrupts the code around it, so the state in front of it
 * is the one in front of the next recipe that runs. */
static uint32_t source_region_point(const SourceFunction *body,const uint32_t *map,uint32_t parameters,
    uint32_t recipe,uint32_t end) {
    while (recipe<body->count && source_cleanup_recipe_in_template(body,recipe)) ++recipe;
    return recipe<body->count ? map[parameters+recipe]-parameters : end;
}
/* A snapshot names the recipes in front of it until the function is sealed.
 * What an enclosing snapshot makes has no name outside of that one. */
static bool source_region_detach(SourceContext *ctx,XrXirInitializationRegion *region,const uint32_t *map) {
    const SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t parameters=region->function.parameter_count,end=region->function.instruction_count;
    const XrXirInitializationRegion *outer=region;
    while (outer->parent) outer=outer->parent;
    region->values=source_alloc(ctx,(size_t)parameters+end+1u,sizeof(*region->values));
    if (!region->values) return false;
    memset(region->values,0xff,((size_t)parameters+end+1u)*sizeof(*region->values));
    for (uint32_t v=0;v<parameters+outer->first_instruction;++v)
        if (map[v]!=UINT32_MAX && region->values[map[v]]==UINT32_MAX) region->values[map[v]]=v;
    for (XrXirInitializationRegion *inner=body->initialization_regions;inner;inner=inner->next)
        if (inner->parent==region) inner->checkpoint=source_region_point(body,map,parameters,inner->checkpoint,end);
    uint32_t blocks=0,first=0;
    for (uint32_t b=0;b<region->first_block;++b) {
        if (source_cleanup_in_template(body,b)) continue;
        ++blocks;first+=body->blocks[b].block.count;
    }
    region->first_block=blocks;region->first_instruction=first;
    return true;
}
/* The sealed function has its final numbering, releases and cleanups included. */
static void source_region_attach(const SourceFunction *body,const uint32_t *map,const XrXirFunction *sealed) {
    for (XrXirInitializationRegion *region=body->initialization_regions;region;region=region->next) {
        for (uint32_t v=0;v<region->function.parameter_count+region->function.instruction_count;++v)
            if (region->values[v]!=UINT32_MAX) region->values[v]=map[region->values[v]];
        if (!region->parent) region->checkpoint=source_region_point(body,map,sealed->parameter_count,
            region->checkpoint,sealed->instruction_count);
    }
}
/* Seals the function, or takes a snapshot of it for a region without a way in. */
static bool source_region_emit(SourceContext *ctx,XrXirFunction *output,XrXirInitializationRegion *region) {
    const bool seal=!region;
    SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t parameters=ctx->functions[ctx->function].parameter_count;
    if (body->region_sealed || body->count>UINT32_MAX-parameters)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source region is not open");
    if (!source_region_expressions(ctx,seal) || !source_cleanup_expand(ctx,seal)) return false;
    /* A template has been copied to every exit that runs it and is not code. */
    uint32_t live_blocks=0,live_count=0,live_operands=0;
    for (uint32_t b=0;b<body->block_count;++b) {
        SourceBlockRecipe *recipe=&body->blocks[b];
        if (source_cleanup_in_template(body,b)) {recipe->runtime=UINT32_MAX;continue;}
        if (body->cleanups) recipe->runtime=live_blocks;
        ++live_blocks;live_count+=recipe->block.count;
        for (uint32_t i=0;i<recipe->block.count;++i) {
            const XrXirInstruction *op=&body->recipes[recipe->block.first+i].instruction;
            if (xr_xir_op_uses_operand_table(op->op)) live_operands+=op->args[1];
        }
    }
    SourceReleasePlan releases={0};
    uint32_t *map=NULL;
    bool ok=false;
    if (seal && !source_release_plan(ctx,&releases)) goto done;
    live_count+=releases.count;
    uint32_t value_count=parameters+body->count;
    uint64_t cells=(uint64_t)value_count+(uint64_t)body->block_count*2;
    if (cells>SIZE_MAX/sizeof(uint32_t))
        {source_fail(ctx,NULL,XR_XIR_BUDGET,"source region identity map exhausted");goto done;}
    map=cells ? source_scratch(ctx,(size_t)cells,sizeof(*map),true) : NULL;
    if (cells && !map) goto done;
    uint32_t *blocks=map ? map+value_count : NULL,*layout=blocks ? blocks+body->block_count : NULL;
    for (uint32_t i=0;i<value_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        map[i]=i<parameters ? i : UINT32_MAX;
    }
    for (uint32_t b=0;b<body->block_count;++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        blocks[b]=layout[b]=UINT32_MAX;
    }
    for (uint32_t b=0;b<body->block_count;++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        SourceBlockRecipe *recipe=&body->blocks[b];
        if (recipe->runtime==UINT32_MAX) continue;
        if (recipe->owner!=ctx->function || recipe->identity>=body->block_count ||
            recipe->runtime>=live_blocks || blocks[recipe->identity]!=UINT32_MAX || layout[recipe->runtime]!=UINT32_MAX) goto invalid;
        blocks[recipe->identity]=recipe->runtime;layout[recipe->runtime]=b;
    }
    uint32_t original_end=0;
    for (uint32_t i=0;i<body->count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        const XrXirInstruction *op=&body->recipes[i].instruction;
        if (op->op<=XR_XIR_INVALID || op->op>=XR_XIR_OP_COUNT) goto invalid;
        if (xr_xir_op_uses_operand_table(op->op)) {
            if (op->args[1]>body->operand_count-original_end ||
                op->args[0]!=(op->args[1] ? original_end : 0)) goto invalid;
            original_end+=op->args[1];
        }
    }
    if (original_end!=body->operand_count) goto invalid;
    uint32_t emitted=0;
    for (uint32_t b=0;b<live_blocks;++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        XrXirBlock block=body->blocks[layout[b]].block;
        if (block.first>body->count || block.count>body->count-block.first || block.count>live_count-emitted) goto invalid;
        for (uint32_t a=0;a<block.count;++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
            SourceInstructionRecipe *recipe=&body->recipes[block.first+a];
            if (recipe->owner!=ctx->function || recipe->value<parameters || recipe->value>=value_count || map[recipe->value]!=UINT32_MAX) goto invalid;
            emitted+=source_region_releases(&releases,block.first+a);
            map[recipe->value]=parameters+emitted++;
        }
    }
    if (emitted!=live_count) goto invalid;
    if (body->cleanups) {
        for (uint32_t i=0;i<body->count;++i) if (map[parameters+i]==UINT32_MAX) {
            uint32_t live=source_cleanup_live_recipe(body,i);
            if (live!=UINT32_MAX) map[parameters+i]=map[parameters+live];
        }
        for (uint32_t b=0;b<body->block_count;++b) if (blocks[b]==UINT32_MAX) {
            uint32_t live=source_cleanup_live_block(body,b);
            if (live!=UINT32_MAX) blocks[b]=blocks[live];
        }
    }
    SourceRegionOutput views={0};
    if (!source_region_output_allocate(ctx,(SourceRegionSize){live_count,live_blocks,live_operands},&views)) goto done;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
    XrXirInstruction *instructions=views.instructions;
    XrXirBlock *emitted_blocks=views.blocks;
    uint32_t *operands=views.operands;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
    emitted=0;
    for (uint32_t b=0;b<live_blocks;++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        XrXirBlock block=body->blocks[layout[b]].block;
        if (block.first>body->count || block.count>body->count-block.first) goto invalid;
        for (uint32_t i=block.first,end=block.first+block.count;i<end;++i) block.count+=source_region_releases(&releases,i);
        block.first=emitted;emitted+=block.count;
        if (block.unwind) {
            if (!source_region_id(blocks,body->block_count,block.unwind-1,&block.unwind)) goto invalid;
            ++block.unwind;
        }
        emitted_blocks[b]=block;
    }
    SourceRootValue *root_values = seal && live_count ? source_alloc(ctx,live_count,sizeof(*root_values)) : NULL;
    if (seal && live_count && !root_values) goto done;
    uint32_t operand_end=0;emitted=0;
    for (uint32_t b=0;b<live_blocks;++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
      XrXirBlock block=body->blocks[layout[b]].block;
      for (uint32_t i=block.first;i<block.first+block.count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        for (uint32_t row=releases.count?releases.first[i]:SOURCE_RELEASE_NONE;row!=SOURCE_RELEASE_NONE;row=releases.rows[row].next) {
            /* No source text wrote it, so its debug point stays empty. */
            const SourceInstructionRecipe *here=&body->recipes[i];
            views.lexical_instructions[emitted]=(SourceLexicalInstruction){here->lexical_scope,here->lexical_statement,
                here->lexical_parent_statement,false};
            root_values[emitted]=(SourceRootValue){0,XR_XIR_UNIT,UINT32_MAX};
            instructions[emitted++]=(XrXirInstruction){.op=XR_XIR_RELEASE,.type=XR_XIR_UNIT,
                .args={map[releases.rows[row].value]},.immediate=releases.rows[row].perhaps};
        }
        XrXirInstruction op=body->recipes[i].instruction;
        if (op.op<=XR_XIR_INVALID || op.op>=XR_XIR_OP_COUNT) goto invalid;
        SourceRecipeRole role=source_recipe_roles[op.op];
        if (xr_xir_op_uses_operand_table(op.op)) {
            if (op.args[0]>body->operand_count || op.args[1]>body->operand_count-op.args[0] ||
                op.args[1]>live_operands-operand_end) goto invalid;
            uint32_t original=op.args[0];op.args[0]=op.args[1] ? operand_end : 0;
            for (uint32_t a=0;a<op.args[1];++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
                uint32_t id=body->operands[original+a];
                bool block_id=op.op==XR_XIR_PHI && !(a%2);
                if (block_id ? !source_region_id(blocks,body->block_count,id,&operands[operand_end+a]) :
                    !source_region_value(map,value_count,id,&operands[operand_end+a],seal)) goto invalid;
            }
            operand_end+=op.args[1];
        } else {
            uint32_t count=source_recipe_value_count(ctx,&op,output->result);
            for (uint32_t a=0;a<count;++a) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
                if (!source_region_value(map,value_count,op.args[a],&op.args[a],seal)) goto invalid;
            }
        }
        for (uint32_t e=0;e<role.edges;++e) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
            if (!source_region_id(blocks,body->block_count,op.targets[e],&op.targets[e])) goto invalid;
        }
        if (op.op==XR_XIR_INVOKE_RESULT || op.op==XR_XIR_INVOKE_ERROR || op.op==XR_XIR_INVOKE_DISCARD) {
            uint32_t value;
            if (op.immediate<0 || (uint64_t)op.immediate>=body->count ||
                !source_region_id(map,value_count,body->recipes[op.immediate].value,&value)) goto invalid;
            op.immediate=value-parameters;
        }
        /* An indirect call names its callee by value, not by function. */
        if (op.op==XR_XIR_CALL_INDIRECT || op.op==XR_XIR_INVOKE_INDIRECT) {
            uint32_t callee;
            if (op.immediate<0 || (uint64_t)op.immediate>UINT32_MAX ||
                !source_region_id(map,value_count,(uint32_t)op.immediate,&callee)) goto invalid;
            op.immediate=callee;
        }
        if (root_values) {
            root_values[emitted] = body->recipes[i].root;
            if (root_values[emitted].peer != UINT32_MAX &&
                !source_region_id(map,value_count,root_values[emitted].peer,&root_values[emitted].peer)) goto invalid;
        }
        views.points[emitted]=body->recipes[i].debug;
        views.lexical_instructions[emitted] = (SourceLexicalInstruction){
            body->recipes[i].lexical_scope,body->recipes[i].lexical_statement,
            body->recipes[i].lexical_parent_statement,body->recipes[i].crosses};
        instructions[emitted++]=op;
      }
    }
    if (operand_end!=live_operands) goto invalid;
    output->instructions=instructions;output->instruction_count=live_count;
    output->blocks=emitted_blocks;output->block_count=live_blocks;
    output->operands=operands;output->operand_count=live_operands;
    if (region && !source_region_detach(ctx,region,map)) goto done;
    if (seal) {
        source_region_attach(body,map,output);
        body->lexical_instructions = views.lexical_instructions;
        for (SourceLexicalEvent *record=body->lexical_events;record;record=record->next) {
            XirLexicalEvent *event=&record->event;
            uint32_t block;
            if (!source_region_id(blocks,body->block_count,event->block,&block)) goto invalid;
            XrXirBlock source=body->blocks[layout[block]].block;
            if (record->offset>source.count || !source.count) goto invalid;
            /* A release belongs in front of whatever else happens at its place. */
            uint32_t at=source.first+(record->offset<source.count ? record->offset : source.count-1);
            event->block=block;
            event->instruction=map[parameters+at]-parameters;
            event->position=!record->offset && event->instruction==emitted_blocks[block].first ? XIR_LEXICAL_BLOCK_ENTRY :
                record->offset<source.count ? XIR_LEXICAL_BEFORE : XIR_LEXICAL_AFTER;
            if (event->value!=UINT32_MAX && !source_region_id(map,value_count,event->value,&event->value)) goto invalid;
        }
        for (uint32_t b=0;b<body->binding_copy_count;++b) {
            uint32_t *value=&body->binding_copies[b].value;
            if (*value!=UINT32_MAX && !source_region_id(map,value_count,*value,value)) goto invalid;
        }
    }
    if(seal)for(SourceHirProjection *use=body->typed_projections;use;use=use->next) {
        uint32_t value=UINT32_MAX,block=UINT32_MAX,recipe=UINT32_MAX;
        /* No exit runs this cleanup, so its code has no emitted identity. */
        if(body->cleanups && ((use->instruction && use->recipe<value_count && map[use->recipe]==UINT32_MAX) ||
            (use->has_value && use->value<value_count && map[use->value]==UINT32_MAX) ||
            (use->block<body->block_count && blocks[use->block]==UINT32_MAX))) {
            XrXirStatus retired=xr_hir_body_retire(ctx->typed_body,use->use);
            if(retired!=XR_XIR_OK){source_fail(ctx,NULL,retired,"typed cleanup use has no owner");goto done;}
            continue;
        }
        if(use->has_value&&!source_region_id(map,value_count,use->value,&value))goto invalid;
        if(use->instruction&&!source_region_id(map,value_count,use->recipe,&recipe))goto invalid;
        if(use->block!=UINT32_MAX&&!source_region_id(blocks,body->block_count,use->block,&block))goto invalid;
        if(use->instruction&&(recipe==UINT32_MAX||recipe<parameters))goto invalid;
        XrXirDeclarations collection_declarations={0};
        XrHirBodyProjection projection={.function=ctx->function,
            .instruction=use->instruction?recipe-parameters:UINT32_MAX,.block=block,
            .value=value,.source_value=use->value,.formal=use->formal,.argument=use->argument,
            .source_value_map=map,.source_value_count=value_count,
            .type=use->type,.has_instruction=use->instruction,.has_value=use->has_value};
        if(use->instruction) {
            if(use->recipe<parameters||use->recipe-parameters>=body->count)goto invalid;
            XrXirInstruction raw_recipe=body->recipes[use->recipe-parameters].instruction;
            projection.operation=raw_recipe.op;projection.source_operands[0]=raw_recipe.args[0];
            projection.source_operands[1]=raw_recipe.args[1];projection.immediate=raw_recipe.immediate;
            projection.type=raw_recipe.type;
            if(raw_recipe.op==XR_XIR_MAP_LITERAL) {
                if(raw_recipe.immediate<0 || (uint64_t)raw_recipe.immediate>=ctx->map_literal_count)goto invalid;
                (void)source_module_view(ctx,&collection_declarations);
                projection.collection_declarations=&collection_declarations;
            }
            if(raw_recipe.args[0]>=parameters&&raw_recipe.args[0]-parameters<body->count) {
                XrXirInstruction producer=body->recipes[raw_recipe.args[0]-parameters].instruction;
                projection.operand_operation=producer.op;projection.operand_immediate=producer.immediate;projection.operand_type=producer.type;
            }
            XrXirInstruction call=raw_recipe;
            if(call.op==XR_XIR_INVOKE_RESULT&&call.immediate>=0&&(uint64_t)call.immediate<body->count)
                call=body->recipes[(uint32_t)call.immediate].instruction;
            projection.call=call;projection.has_call=call.op==XR_XIR_CALL||call.op==XR_XIR_INVOKE||
                call.op==XR_XIR_CALL_INDIRECT||call.op==XR_XIR_INVOKE_INDIRECT||call.op==XR_XIR_CALL_REQUIREMENT||
                xr_xir_op_is_spawn(call.op)||call.op==XR_XIR_GENERATOR_NEW;
            if(xr_xir_op_uses_operand_table(raw_recipe.op)) {
                if(raw_recipe.args[0]>body->operand_count||raw_recipe.args[1]>body->operand_count-raw_recipe.args[0])goto invalid;
                projection.source_arguments=raw_recipe.args[1]?body->operands+raw_recipe.args[0]:NULL;projection.source_argument_count=raw_recipe.args[1];
            }
        }
        if(use->defaulted&&!source_hir_default_projection(ctx,(SourceValue){.id=use->value,.type=use->type},&projection))goto done;
        const char *reason=NULL;
        XrXirStatus status=xr_hir_body_project(ctx->typed_body,use->use,&projection,ctx->request,&reason);
        if(status!=XR_XIR_OK) {
            source_fail(ctx,NULL,status,reason?reason:"typed projection has no current owner");goto done;
        }
    }
    if (seal && body->cleanups && !source_region_type_arguments(ctx,instructions,live_count)) goto done;
    if (seal && !source_region_seal(ctx,map,value_count,root_values,views.points)) goto done;
    ok=true;goto done;
invalid:
    source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source region identity is invalid");
done:
    source_release_plan_free(&releases);
    xr_compile_resources_free(map);return ok;
}
