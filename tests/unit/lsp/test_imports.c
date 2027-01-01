/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "app/lsp/xlsp_source_imports.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
#include "xir_sdk_resource_test.h"
#include "types/xcompile_memory.h"

static const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_FINITE,UINT64_C(8)*1024*1024,true};
static const char *const sources[]={
    "import \"./util\" as u\n",
    "// import \"./fake\"\nfn text()->string{return \"import \\\"./fake\\\"\"}\nimport { value as x } from \"./u\xf0\x9f\x98\x80til\"\n",
    "import \"\"\"\n    ./util\n    \"\"\"\n",
    "fn value()->i64{return 1}",
    "import time as t\nimport { sleep } from time\n",
    "// \xf0\x9f\x98\x80\r\nimport \"./util\";\rimport time\n",
    "fn pattern(){var pattern=re\"import {fake}\"}\nimport \"./util\"\n",
    "/* \xf0\x9f\x98\x80 */ import \"./util\"\n",
    "import \"./util\"\nexport * from \"./other\"",
    "export { value as selected } from time\n",
    "export * from \"\"\"\n    ./util\n    \"\"\"\n",
    "/* \xf0\x9f\x98\x80 */ export * from \"./util\";\r\nexport { value as x } from \"./util\";\rexport * from time\n"
};
static void span(XrLspRange r,uint32_t line,uint32_t column,uint32_t end_line,uint32_t end_column) {
    if(r.start.line!=line||r.start.character!=column||r.end.line!=end_line||r.end.character!=end_column)
        fprintf(stderr,"import range got %u:%u..%u:%u expected %u:%u..%u:%u\n",r.start.line,r.start.character,r.end.line,r.end.character,line,column,end_line,end_column);
    CHECK(r.start.line==line&&r.start.character==column&&r.end.line==end_line&&r.end.character==end_column);
}
static void facts(const XlspSourceImports *owner,unsigned mode) {
    size_t count=SIZE_MAX;const XlspSourceImport *items=xlsp_source_imports_items(owner,&count);
    CHECK(count==(mode==3?0:mode==4||mode==5||mode==8?2:mode==11?3:1));if(!count)return;CHECK(items);
    if(mode==0){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,7,0,15);}
    else if(mode==1){CHECK(!strcmp(items[0].specifier,"./u\xf0\x9f\x98\x80til")&&items[0].quoted);span(items[0].range,2,27,2,37);}
    else if(mode==2){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,7,2,7);}
    else if(mode==4){CHECK(!strcmp(items[0].specifier,"time")&&!items[0].quoted);span(items[0].range,0,7,0,11);
        CHECK(!strcmp(items[1].specifier,"time")&&!items[1].quoted);span(items[1].range,1,22,1,26);}
    else if(mode==5){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,1,7,1,15);
        CHECK(!strcmp(items[1].specifier,"time")&&!items[1].quoted);span(items[1].range,2,7,2,11);}
    else if(mode==6){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,1,7,1,15);}
    else if(mode==7){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,16,0,24);}
    else if(mode==8){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,7,0,15);
        CHECK(!strcmp(items[1].specifier,"./other")&&items[1].quoted);span(items[1].range,1,14,1,23);}
    else if(mode==9){CHECK(!strcmp(items[0].specifier,"time")&&!items[0].quoted);span(items[0].range,0,34,0,38);}
    else if(mode==10){CHECK(!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,14,2,7);}
    else {CHECK(mode==11&&!strcmp(items[0].specifier,"./util")&&items[0].quoted);span(items[0].range,0,23,0,31);
        CHECK(!strcmp(items[1].specifier,"./util")&&items[1].quoted);span(items[1].range,1,27,1,35);
        CHECK(!strcmp(items[2].specifier,"time")&&!items[2].quoted);span(items[2].range,2,14,2,18);}
}
static XrXirStatus once(unsigned mode,XrCompileResourceLimits caps,XrCompileResourceStats *stats) {
    XrCompileResources *r=NULL;XlspSourceImports *owner=NULL;
    XrCompileResourceStatus made=xr_compile_resources_new(&caps,&r);
    if(made!=XR_COMPILE_RESOURCE_OK)return xir_compile_resource_status(made);
    char text[256],uri[]="file:///imports.xr";size_t length=strlen(sources[mode]);CHECK(length<sizeof(text));memcpy(text,sources[mode],length+1);
    XlspSourceDocument document={uri,text,sizeof(uri)-1,length,1};XrXirStatus status=xlsp_source_imports_build(r,&document,&owner);
    if(stats&&status!=XR_XIR_OK)fprintf(stderr,"Import observation mode=%u status=%u\n",mode,(unsigned)status);
    memset(text,'?',sizeof(text));memset(uri,'?',sizeof(uri));
    if(status==XR_XIR_OK){facts(owner,mode);XlspSourceImports *occupied=owner;size_t before=runtime_attempts;
        CHECK(xlsp_source_imports_build(r,&document,&occupied)==XR_XIR_BAD_STRUCTURE&&occupied==owner&&runtime_attempts==before);}
    else CHECK(!owner);
    if(stats)*stats=sdk_stats(r);
    xr_compile_resources_release(r);
    if(status==XR_XIR_OK)facts(owner,mode);
    xlsp_source_imports_free(owner);
    CHECK(!runtime_live&&!runtime_bytes);
    return status;
}
/* A mistake elsewhere in the text hides no import that can be read. A lone
 * carriage return ends no line, so what follows one is part of a mistake. */
static void recovered(void) {
    XrCompileResources *r=sdk_ledger(&limits);
    static const struct {const char *text;size_t count;} texts[]={
        {"// \xf0\x9f\x98\x80\r\nimport \"./util\"\rimport time\n",1},{"import {",0},
        {"import time\nimport \"./util\"\nvar *** = ;\n",2},
        {"var *** = ;\nimport time\n",1}};
    for(size_t i=0;i<sizeof(texts)/sizeof(*texts);++i) {
        XlspSourceDocument document={"file:///imports.xr",texts[i].text,18,strlen(texts[i].text),0};
        XlspSourceImports *owner=NULL;size_t count=SIZE_MAX;
        CHECK(xlsp_source_imports_build(r,&document,&owner)==XR_XIR_OK&&owner);
        (void)xlsp_source_imports_items(owner,&count);
        if(count!=texts[i].count)fprintf(stderr,"recovered text %zu has %zu imports\n",i,count);
        CHECK(count==texts[i].count);xlsp_source_imports_free(owner);
    }
    xr_compile_resources_release(r);CHECK(!runtime_live&&!runtime_bytes);
}
static void rejected(void) {
    XrCompileResources *r=sdk_ledger(&limits);XlspSourceImports *owner=NULL;
    XlspSourceDocument document={"file:///imports.xr","\x80",18,1,0};
    CHECK(xlsp_source_imports_build(r,&document,&owner)==XR_XIR_BAD_STRUCTURE&&!owner);
    document.text="";document.length=0;document.uri="file:\0bad";document.uri_length=9;
    CHECK(xlsp_source_imports_build(r,&document,&owner)==XR_XIR_BAD_STRUCTURE&&!owner);
    xr_compile_resources_release(r);CHECK(!runtime_live&&!runtime_bytes);
}
int main(void) {
    (void)sdk_fixture_malloc;(void)sdk_fixture_free;(void)sdk_unlimited;
    for(unsigned mode=0;mode<sizeof(sources)/sizeof(*sources);++mode) {
        XrCompileResourceStats stats={0};runtime_attempts=0;runtime_fail_at=SIZE_MAX;
        CHECK(once(mode,limits,&stats)==XR_XIR_OK);size_t sites=runtime_attempts;CHECK(sites);
        for(size_t i=0;i<sites;++i){runtime_attempts=0;runtime_fail_at=i;CHECK(once(mode,limits,NULL)==XR_XIR_OUT_OF_MEMORY&&runtime_attempts>i);}
        runtime_fail_at=SIZE_MAX;
        CHECK(stats.peak_bytes&&stats.peak_bytes<UINT64_MAX);
        for(int delta=-1;delta<=1;++delta) {
            XrCompileResourceLimits exact=limits;
            exact.memory_limit=delta<0?stats.peak_bytes-1:stats.peak_bytes+(unsigned)delta;
            CHECK(once(mode,exact,NULL)==(delta<0?XR_XIR_MEMORY_LIMIT:XR_XIR_OK));
        }
        CHECK(once(mode,limits,NULL)==XR_XIR_OK);
        printf("Source imports mode=%u SourceFI=%zu exactToken/UTF16, producer death, physical0/0\n",mode,sites);
    }
    recovered();rejected();return 0;
}
