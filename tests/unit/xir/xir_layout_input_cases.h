/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "xir/xxir_layout_input_internal.h"
#include "xir_lower_fixture.h"

/* Read the actual lowered program through the synchronous scratch interface.
 * Return the caller's temporary copy instead of a stable module pointer. */
typedef struct LayoutReads {
    size_t total,fields,indices,adjacent,after_phi;
} LayoutReads;
typedef struct LayoutReader {
    const XrXirModule *module;
    LayoutReads *reads;
    size_t fail;
    bool missing,cycle,parameter;
} LayoutReader;
static XrXirStatus text_layout_head(const XrXirCompileContext *context,const void *opaque,
    uint32_t f,XirInputFunctionHead *output) {
    const LayoutReader *reader=opaque;
    CHECK(context && f<reader->module->function_count);
    const XrXirFunction *fn=reader->module->functions+f;
    *output=(XirInputFunctionHead){fn->name,fn->name_length,fn->parameters,fn->parameter_count,
        fn->result,fn->blocks,fn->block_count,fn->instruction_count,fn->operands,fn->operand_count,
        fn->error_type,fn->consume_parameter_count,fn->consume_parameters,
        fn->escaping_parameter_count,fn->escaping_parameters};
    return XR_XIR_OK;
}
static XrXirStatus text_layout_instruction(const XrXirCompileContext *context,const void *opaque,
    uint32_t f,uint32_t i,XrXirInstruction *storage,const XrXirInstruction **output) {
    const LayoutReader *reader=opaque;
    CHECK(context && f<reader->module->function_count && storage && output);
    const XrXirFunction *fn=reader->module->functions+f;
    CHECK(i<fn->instruction_count);
    LayoutReads *reads=reader->reads;
    if (++reads->total==reader->fail) {
        *output=NULL;
        return reader->missing ? XR_XIR_OK : XR_XIR_BUDGET;
    }
    *storage=fn->instructions[i];
    reads->fields+=storage->op==XR_XIR_FIELD_PLACE;
    reads->indices+=storage->op==XR_XIR_INDEX_PLACE;
    if (i && fn->instructions[i-1].op==XR_XIR_PHI) {
        reads->adjacent+=storage->op==XR_XIR_PHI;
        reads->after_phi+=storage->op==XR_XIR_ARRAY_SET;
    }
    if (storage->op==XR_XIR_FIELD_PLACE) {
        if (reader->cycle) storage->args[0]=fn->parameter_count+i;
        if (reader->parameter) storage->args[0]=0;
    }
    *output=storage;
    return XR_XIR_OK;
}
static void text_layout_reads(const XrXirSourceRequest *request) {
    static const char text[]=
        "struct Row {data:Array<i64>}\n"
        "fn sample(c:bool)->i64 {var a:Array<Row>=[Row{data:[1,2]}];"
        "a[0].data[1]=c?8:9;return a[0].data[1]}\n"
        "enum Pair { L{x:i64,y:i64},R{x:i64,y:i64} }\n"
        "fn pair(p:Pair)->i64 {return match(p) {Pair.L{x,y}, Pair.R{x,y} => x+y}}\n"
        "fn choose(c:bool,x:Slice<i64>,y:Slice<i64>)->i64 {return len(c?x:y)+len(c?y:x)}\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,text,sizeof(text)-1,text_limits(),&result)==XR_XIR_OK);
    XrXirArtifact *closed=NULL,*lowered=NULL;
    const XrXirTarget target=XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_specialize(result.checked,&closed,NULL,NULL)==XR_XIR_OK);
    CHECK(xir_fixture_lower(closed,&target,NULL,&lowered,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&result);
    LayoutReads reads={0};
    LayoutReader reader={.module=&lowered->module,.reads=&reads};
    XirLayoutInput input={xir_metadata_domain_from_module(reader.module),&reader,
        text_layout_head,text_layout_instruction};
    const XrXirCompileContext *context=&lowered->context;
    CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_OK);
    printf("Layout reads=%zu field=%zu index=%zu adjacent=%zu after_phi=%zu\n",
        reads.total,reads.fields,reads.indices,reads.adjacent,reads.after_phi);
    /* Slot, outgoing and path scans each read a row once. The nested store
     * walks its field and index once more, down to the owning Cell. */
    CHECK(reads.fields==4 && reads.indices==4 && reads.adjacent==3 && reads.after_phi==3);
    uint32_t nested=UINT32_MAX;
    for (uint32_t f=0;f<reader.module->function_count;++f)
        if (lowered->layouts[f].path_count==3) nested=f;
    CHECK(nested!=UINT32_MAX && lowered->layouts[nested].outgoing_count==2);
    size_t total=reads.total,live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    for (size_t n=1;n<=total;++n) {
        reads=(LayoutReads){0};
        reader.fail=n;
        CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_BUDGET);
        CHECK(reads.total==n && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    reader.missing=true;
    reads=(LayoutReads){0};
    CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_BAD_STRUCTURE);
    reader.fail=0;
    reader.cycle=true;
    CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_BAD_VALUE);
    reader.cycle=false;
    reader.parameter=true;
    CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_BAD_LAYOUT);
    reader.parameter=false;
    CHECK(xir_layout_input_match(context,&input,&target,lowered->layouts)==XR_XIR_OK);
    CHECK(xir_artifact_verify(lowered,NULL, NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);
    text_physical_zero();
}
