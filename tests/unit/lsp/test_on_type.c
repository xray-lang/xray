/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "app/lsp/xlsp_source_on_type.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
#include "xir_sdk_resource_test.h"
#include "types/xcompile_memory.h"
#include "json_faults.h"
typedef struct Example {const char *text,*indent;XrLspPosition position;char trigger;bool spaces;unsigned replaced;} Example;
static const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_FINITE,UINT64_C(8)*1024*1024,true};
static const Example examples[]={
    {"fn run(){\n","    ",{1,0},'\n',true,0},
    {"fn run(){\nvar x=\"{\"\n  }","",{2,3},'}',true,2},
    {"fn run(){\nif(true){\n       }","    ",{2,8},'}',true,7},
    {"fn run(){ // {\n","    ",{1,0},'\n',true,0},
    {"\tfn run(){\n  ","\t\t",{1,2},'\n',false,2},
    {"fn run(){var r=/[{}]/\n  }","",{1,3},'}',true,2},
    {"fn run(){/*\n",NULL,{1,0},'\n',true,0},
    {"var x=\"\"\"\n",NULL,{1,0},'\n',true,0},
    {"fn run(){\r  }","",{1,3},'}',true,2},
    {"/* \xf0\x9f\x98\x80 } */fn run(){\r\n","    ",{1,0},'\n',true,0},
    {"var x=1;",NULL,{0,8},';',true,0},
    {"",NULL,{0,0},'\n',true,0},
    {"fn run(){\n}",NULL,{1,1},'}',true,0},
    {" \tfn run(){\n","\t\t",{1,0},'\n',false,0},
    {"fn run(){/*\n  }",NULL,{1,3},'}',true,0},
    {"var x=\"unterminated\n",NULL,{1,0},'\n',true,0},
    {"  }",NULL,{0,3},'}',true,0},
    {"",NULL,{1,3},'}',true,2},
    {"fn run(){}",NULL,{0,10},'}',true,0},
    {"fn run(){\n  \n","  ",{2,0},'\n',true,0},
    {"fn run(){\n??","    ",{1,0},'\n',true,0},
    {"var m={\n","    ",{1,0},'\n',true,0},
    {"fn run(){\nvar x=1",NULL,{1,3},'\n',true,0}
};
static void facts(XrJsonValue *result,unsigned mode) {
    const Example *e=&examples[mode];CHECK(result&&result->type==XR_JSON_ARRAY&&result->as.array.count==((e->indent||mode==17)?1:0));
    if(!result->as.array.count)return;
    XrJsonValue *edit=xjson_array_get(result,0),*range=xjson_get_object(edit,"range"),*start=xjson_get_object(range,"start"),*end=xjson_get_object(range,"end"),*text=xjson_get(edit,"newText");
    CHECK(start&&end&&text&&text->type==XR_JSON_STRING&&xjson_get_int(start,"line")==e->position.line&&xjson_get_int(start,"character")==0&&
        xjson_get_int(end,"line")==e->position.line&&xjson_get_int(end,"character")==e->replaced);
    if(mode==17){CHECK(text->string_len==276);for(size_t i=0;i<text->string_len;++i)CHECK(text->as.string[i]==' ');}
    else CHECK(text->string_len==strlen(e->indent)&&!memcmp(text->as.string,e->indent,text->string_len));
}
static XrXirStatus once(unsigned mode,XrCompileResourceLimits caps,XrCompileResourceStats *stats,size_t fault,bool *injected) {
    XrCompileResources *r=NULL;XrCompileResourceStatus made=xr_compile_resources_new(&caps,&r);if(made!=XR_COMPILE_RESOURCE_OK)return xir_compile_resource_status(made);
    char text[512],uri[]="file:///on-type.xr";const Example *e=&examples[mode];strcpy(text,e->text);
    if(mode==17){memset(text,'{',70);memcpy(text+70,"\n  }",5);}
    XlspSourceDocument document={uri,text,sizeof(uri)-1,strlen(text),7};XlspSourceOnTypeInput input={e->position,4,e->spaces,e->trigger};XrJsonValue *result=NULL;
    lsp_json_calls=0;lsp_json_fail=fault;lsp_json_injected=false;
    XrXirStatus status=xlsp_source_on_type_json(r,&document,&input,&result,NULL);
    if(stats){*stats=sdk_stats(r);if(status!=XR_XIR_OK)fprintf(stderr,"On-type mode=%u status=%u\n",mode,(unsigned)status);}
    if(injected)*injected=lsp_json_injected;
    lsp_json_fail=SIZE_MAX;
    lsp_json_injected=false;
    if(status==XR_XIR_OK){facts(result,mode);XrJsonValue *occupied=result;size_t before=runtime_attempts,json_before=lsp_json_calls;
        CHECK(xlsp_source_on_type_json(r,&document,&input,&occupied,NULL)==XR_XIR_BAD_STRUCTURE&&occupied==result&&runtime_attempts==before&&lsp_json_calls==json_before);}
    else CHECK(!result);
    memset(text,'?',sizeof(text));memset(uri,'?',sizeof(uri));xr_compile_resources_release(r);CHECK(!runtime_live&&!runtime_bytes);
    if(status==XR_XIR_OK)facts(result,mode);
    xjson_free(result);
    CHECK(!lsp_json_live&&!lsp_json_bytes);
    return status;
}
static void invalid(void) {
    XrCompileResources *r=sdk_ledger(&limits);XrJsonValue *result=NULL;XlspSourceDocument d={"file:///x.xr","\xf0\x9f\x98\x80",12,4,1};XlspSourceOnTypeInput input={{0,1},4,true,';'};
    CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result);
    input.position=(XrLspPosition){1,0};CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result);
    input.position=(XrLspPosition){0,3};CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result);
    input.position=(XrLspPosition){0,0};d.text="\x80";d.length=1;CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result);
    d.text="";d.length=0;d.uri="file:\0bad";d.uri_length=9;CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result);
    d.uri="file:///x.xr";d.uri_length=12;input.tab_size=0;size_t before=runtime_attempts;CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result&&runtime_attempts==before);
    input.tab_size=4;input.trigger='x';CHECK(xlsp_source_on_type_json(r,&d,&input,&result,NULL)==XR_XIR_BAD_STRUCTURE&&!result&&runtime_attempts==before);
    xr_compile_resources_release(r);CHECK(!runtime_live&&!runtime_bytes&&!lsp_json_live&&!lsp_json_bytes);
}
int main(void) {
    (void)sdk_fixture_malloc;(void)sdk_fixture_free;(void)sdk_unlimited;
    for(unsigned mode=0;mode<sizeof(examples)/sizeof(*examples);++mode) {
        XrCompileResourceStats stats={0};runtime_attempts=0;runtime_fail_at=SIZE_MAX;CHECK(once(mode,limits,&stats,SIZE_MAX,NULL)==XR_XIR_OK);size_t sites=runtime_attempts,json_sites=lsp_json_calls;
        for(size_t i=0;i<sites;++i){runtime_attempts=0;runtime_fail_at=i;CHECK(once(mode,limits,NULL,SIZE_MAX,NULL)==XR_XIR_OUT_OF_MEMORY&&runtime_attempts>i);}runtime_fail_at=SIZE_MAX;
        for(size_t i=0;i<json_sites;++i){bool injected=false;CHECK(once(mode,limits,NULL,i,&injected)==XR_XIR_OUT_OF_MEMORY&&injected);}
        CHECK(stats.peak_bytes&&stats.peak_bytes<UINT64_MAX);for(int delta=-1;delta<=1;++delta){XrCompileResourceLimits exact=limits;exact.memory_limit=delta<0?stats.peak_bytes-1:stats.peak_bytes+(unsigned)delta;CHECK(once(mode,exact,NULL,SIZE_MAX,NULL)==(delta<0?XR_XIR_MEMORY_LIMIT:XR_XIR_OK));}CHECK(once(mode,limits,NULL,SIZE_MAX,NULL)==XR_XIR_OK);
        printf("Source on-type mode=%u SourceFI=%zu JSONFI=%zu prefix lexer/strictUTF16/full indent physical0/0\n",mode,sites,json_sites);
    }
    invalid();return 0;
}
