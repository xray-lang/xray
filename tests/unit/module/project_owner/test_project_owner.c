/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "../../xir/xir_construction_fixture.h"
#include "module/xproject.h"
#include "api/xsource_authority.h"
#include "app/cli/xcli_fs.h"
#include "xir/xxir_library_catalog.h"
#include "base/xcompile_resources.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while(0)
typedef struct Allocation { void *pointer; size_t bytes; } Allocation;
static Allocation allocations[8192];
static size_t attempts, fail_at = SIZE_MAX, physical_live, physical_total, physical_peak, block_count;
static void *observed_alloc(size_t bytes) {
    if (attempts++ == fail_at) return NULL;
    void *pointer = xr_malloc(bytes); CHECK(pointer);
    size_t i = 0; while (i < 8192 && allocations[i].pointer) ++i; CHECK(i < 8192);
    allocations[i] = (Allocation){pointer,bytes}; ++block_count; physical_live += bytes; physical_total += bytes;
    if (physical_live > physical_peak) physical_peak = physical_live; return pointer;
}
static void observed_free(void *pointer) {
    if (!pointer) return;
    size_t i = 0; while (i < 8192 && allocations[i].pointer != pointer) ++i; CHECK(i < 8192);
    physical_live -= allocations[i].bytes; --block_count; allocations[i] = (Allocation){0}; xr_free(pointer);
}
#undef xr_malloc
#undef xr_free
#define xr_malloc(bytes) observed_alloc(bytes)
#define xr_free(pointer) observed_free(pointer)
#include "base/xcompile_resources.c"

static const XrCompileResourceLimits unlimited={XR_COMPILE_MEMORY_ORDINARY,0,true};
static const XrTomlParseLimits parse_limits={1024*1024,64};
static char root_path[4096], entry_path[4096];
static XrCompileResourceStats measured;
static void reset(size_t failure) {
    CHECK(!physical_live&&!block_count);attempts=physical_total=physical_peak=0;fail_at=failure;
}
static XrCompileResourceStats stats(XrCompileResources *owner) {
    XrCompileResourceStats value;CHECK(xr_compile_resources_stats(owner,&value)==XR_COMPILE_RESOURCE_OK);
    CHECK(value.held_bytes==physical_live&&value.allocated_bytes==physical_total&&value.peak_bytes==physical_peak);return value;
}
static XrManifestStatus pipeline(XrCompileResources *owner, bool validate) {
    XrOsIoPolicy policy=xr_compile_io_policy(owner);XrProject *project=NULL;XrProjectAuthority *authority=NULL;
    XrManifestDiagnostic diagnostic={0};XrManifestStatus status=xr_project_load_owned(&policy,root_path,&parse_limits,&project,&diagnostic);
    if (status!=XR_MANIFEST_OK) { if(validate)fprintf(stderr,"load: %s\n",diagnostic.message);CHECK(!project);return status; }
    CHECK(xr_native_package_plan_uses_policy(project->native_plan,&policy));
    status=xr_project_authority_build_owned(project,&authority,&diagnostic);
    if(status==XR_MANIFEST_OK&&validate) {
        const XrNativePackagePlan *plan=project->native_plan;
        CHECK(plan->export_count&&!strcmp(plan->exports[0].xray_name,"answer")&&plan->layout_count&&!strcmp(plan->layouts[0].xray_type,"Point"));
        CHECK(plan->symbol_count&&!strcmp(plan->symbols[0].native_name,"owner_answer"));
    }
    if(status==XR_MANIFEST_OK) {
        XrXirCompileContext context={owner,xr_xir_compile_default_limits()};XrSourceAuthority *graph=NULL;
        status=xr_source_authority_open(&context,entry_path,NULL,&parse_limits,&graph,&diagnostic);
        if(status==XR_MANIFEST_OK&&validate)CHECK(xr_source_authority_project(graph)&&
            xr_source_authority_entry(graph)->kind==XR_MODULE_IDENTITY_PROJECT&&
            xr_lockfile_uses_policy(xr_source_authority_lockfile(graph),&policy));
        xr_source_authority_close(graph);
    }
    xr_project_free_owned(project);
    if(status==XR_MANIFEST_OK&&validate) {
        const XrModuleIdentityAuthority *view=xr_project_authority_view(authority);
        CHECK(view&&view->kind==XR_MODULE_IDENTITY_PROJECT&&strcmp(view->namespace_id,"owner-test")==0);
    }
    if(validate&&status!=XR_MANIFEST_OK)fprintf(stderr,"pipeline: %s\n",diagnostic.message);
    xr_project_authority_free_owned(authority);return status;
}
static size_t run(const XrCompileResourceLimits *limits, size_t failure, XrManifestStatus expected) {
    reset(failure);XrCompileResources *owner=NULL;
    XrCompileResourceStatus init=xr_compile_resources_new(limits,&owner);
    if(init!=XR_COMPILE_RESOURCE_OK) { CHECK(!owner&&!physical_live);CHECK(expected==(init==XR_COMPILE_RESOURCE_MEMORY_LIMIT?XR_MANIFEST_MEMORY_LIMIT:XR_MANIFEST_OUT_OF_MEMORY));return attempts; }
    DWORD before=0,after=0;CHECK(GetProcessHandleCount(GetCurrentProcess(),&before));
    XrManifestStatus status=pipeline(owner,expected==XR_MANIFEST_OK);
    if(status!=expected||block_count!=1)fprintf(stderr,"failure=%zu memory=%llu expected=%d actual=%d blocks=%zu\n",failure,(unsigned long long)limits->memory_limit,expected,status,block_count);
    CHECK(status==expected&&block_count==1);CHECK(GetProcessHandleCount(GetCurrentProcess(),&after)&&before==after);
    measured=stats(owner);xr_compile_resources_release(owner);CHECK(!physical_live&&!block_count);return attempts;
}
static void qualify(void) {
    size_t count=run(&unlimited,SIZE_MAX,XR_MANIFEST_OK);XrCompileResourceStats baseline=measured;
    for(size_t i=0;i<count;++i) { run(&unlimited,i,XR_MANIFEST_OUT_OF_MEMORY);CHECK(attempts==i+1); }
    for(unsigned below=0;below<2;++below) {
        XrCompileResourceLimits limits={XR_COMPILE_MEMORY_FINITE,baseline.peak_bytes-below,true};
        run(&limits,SIZE_MAX,below?XR_MANIFEST_MEMORY_LIMIT:XR_MANIFEST_OK);
    }
    printf("project native: %zu real OOM, held exact-minus1, physical/handles zero PASS\n",count);

}

static XrOsIoStatus forwarded_alloc(void *context, size_t bytes, void **output) {
    XrOsIoPolicy real=xr_compile_io_policy(context);return real.alloc(context,bytes,output);
}
static XrXirLibraryCatalog *real_catalog(const XrXirCompileContext *context) {
    const XrXirInstruction ops[]={{XR_XIR_RETURN,XR_XIR_UNIT,{0,0},{0,0},0,{0,0}}};
    const XrXirBlock block={0,1,0};
    const XrXirFunction function={"init",4,NULL,0,XR_XIR_UNIT,&block,1,ops,1,NULL,0,.error_type=XR_XIR_NEVER};
    const char canonical[]="module-id-v1:kind=6:script:namespace=0::path=6:lib.xr";
    XrXirSourceModule source={canonical,sizeof(canonical)-1,NULL,0,0, 0,XR_XIR_MODULE_FRESH_STORAGE};
    const XrXirFunctionIdentity name={0};
    XrXirDeclarations declarations={.modules=&source, .module_count=1, .functions=&name, .slots=NULL, .slot_count=0, .literals=NULL, .literal_count=0, .root_module=UINT32_MAX, .entry_function=UINT32_MAX, .implementations=NULL, .map_literals=NULL, .map_literal_count=0};
    XrXirModule module={XR_XIR_BUILT,&function,1,&declarations,NULL,NULL,NULL,XR_XIR_LIBRARY,NULL};
    XrXirArtifact *artifact=NULL;XrXirCheckedPacket packet={0};
    CHECK(xir_fixture_check(context, &module, &artifact, NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(artifact,&packet,NULL)==XR_XIR_OK);
    XrXirLibraryInput input={packet.bytes,packet.length,{0}, (XrXirLibraryModuleInput[]){{{XR_MODULE_IDENTITY_SCRIPT,NULL,root_path},"lib.xr"}},1};
    xr_sha256(packet.bytes,packet.length,input.sha256);XrXirLibraryCatalog *catalog=NULL;
    CHECK(xr_xir_compile_library_catalog_new_v2(context,&input,1,&catalog)==XR_XIR_OK);
    xr_xir_compile_artifact_free(artifact);xr_xir_compile_checked_packet_free(&packet);return catalog;
}
static void ownership_rejections(void) {
    reset(SIZE_MAX);XrCompileResources *one=NULL,*two=NULL;
    CHECK(xr_compile_resources_new(&unlimited,&one)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_resources_new(&unlimited,&two)==XR_COMPILE_RESOURCE_OK);
    XrOsIoPolicy first=xr_compile_io_policy(one),other=xr_compile_io_policy(two),forged=first;forged.alloc=forwarded_alloc;
    const char text[]="[[export.c]]\nxray='answer'\nsymbol='answer'\n";
    XrTomlValue *document=NULL;CHECK(xtoml_parse_owned(&first,text,sizeof(text)-1,&parse_limits,&document)==XR_TOML_PARSE_OK);
    CHECK(xtoml_owned_uses_policy(document,&first)&&!xtoml_owned_uses_policy(document,&other)&&!xtoml_owned_uses_policy(document,&forged));
    XrNativePackagePlan *plan=NULL;size_t before=attempts;
    CHECK(xr_native_package_plan_parse_owned(&other,document,root_path,&plan,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!plan&&attempts==before);
    CHECK(xr_native_package_plan_parse_owned(&forged,document,root_path,&plan,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!plan&&attempts==before);
    CHECK(xr_native_package_plan_parse_owned(&first,document,root_path,&plan,NULL)==XR_MANIFEST_OK);
    CHECK(xr_native_package_plan_uses_policy(plan,&first)&&!xr_native_package_plan_uses_policy(plan,&forged));
    xtoml_owned_free(document);xr_compile_resources_release(one);xr_compile_resources_release(two);
    CHECK(plan->export_count==1&&!strcmp(plan->exports[0].symbol,"answer"));
    xr_native_package_plan_free_owned(plan);CHECK(!physical_live&&!block_count);

    reset(SIZE_MAX);one=NULL;two=NULL;CHECK(xr_compile_resources_new(&unlimited,&one)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_resources_new(&unlimited,&two)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext a={one,xr_xir_compile_default_limits()},b={two,xr_xir_compile_default_limits()};XrXirLibraryCatalog *catalog=NULL;
    catalog=real_catalog(&a);
    XrSourceAuthority *authority=NULL;before=attempts;
    CHECK(xr_source_authority_open(&b,entry_path,catalog,&parse_limits,&authority,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!authority&&before==attempts);
    CHECK(xr_source_authority_open(&a,entry_path,catalog,&parse_limits,&authority,NULL)==XR_MANIFEST_OK);
    xr_compile_resources_release(one);xr_compile_resources_release(two);
    CHECK(xr_source_authority_entry(authority)->kind==XR_MODULE_IDENTITY_PROJECT);
    xr_source_authority_close(authority);xr_xir_compile_library_catalog_free(catalog);CHECK(!physical_live&&!block_count);
    puts("foreign DOM/callback table/Catalog and producer release lifetime PASS");
}
static const char *const rejected[] = {
    "[native]\nunknown=true\n",
    "[native]\nname='p'\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='unknown'\nvm='unsupported'\n",
    "[native]\nname='p'\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='shipping'\nvm='unsupported'\n",
    "[native]\nname=42\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='exploratory'\nvm='unsupported'\n",
    "[[export.c]]\nxray='f'\nsymbol='bad-name'\n",
    "[[export.c]]\nxray='f'\nsymbol='f'\n[[export.c]]\nxray='f'\nsymbol='g'\n",
    "[[export.c]]\nxray='f'\nsymbol='f'\nvisibility='internal'\n",
    "[[link.symbol]]\nxray='f'\n",
    "[[freestanding.entry]]\nxray='f'\nsymbol='f'\nkind='interrupt'\nsection='irq'\n",
    "[native]\nname='p'\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='exploratory'\nvm='unsupported'\n[[native.unit]]\nname='c'\nkind='c'\npurpose='test'\nsources=['owner.c','owner.c']\nsource_hashes=['abc']\n",
    "[native]\nname='p'\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='exploratory'\nvm='unsupported'\n[native.target.'a..b']\nprofile='release'\n",
    "[native]\nname='p'\nversion='1'\nlicense='MIT'\nsource='local'\naudit_mode='exploratory'\nvm='unsupported'\n[[native.layout]]\nxray_type='T'\nc_type='T'\nheader='../escape.h'\nassert={size=true,align=true,fields=true}\n"
};
static size_t reject_case(const char *text, size_t failure, XrManifestStatus expected) {
    reset(failure);XrCompileResources *owner=NULL;
    if(xr_compile_resources_new(&unlimited,&owner)!=XR_COMPILE_RESOURCE_OK) { CHECK(expected==XR_MANIFEST_OUT_OF_MEMORY&&!physical_live);return attempts; }
    XrOsIoPolicy policy=xr_compile_io_policy(owner);XrTomlValue *document=NULL;XrNativePackagePlan *plan=NULL;
    XrTomlParseStatus parsed=xtoml_parse_owned(&policy,text,strlen(text),&parse_limits,&document);
    XrManifestStatus status=parsed==XR_TOML_PARSE_OUT_OF_MEMORY?XR_MANIFEST_OUT_OF_MEMORY:parsed==XR_TOML_PARSE_OK?
        xr_native_package_plan_parse_owned(&policy,document,root_path,&plan,NULL):XR_MANIFEST_INVALID;
    CHECK(status==expected&&!plan);xtoml_owned_free(document);xr_compile_resources_release(owner);CHECK(!physical_live&&!block_count);return attempts;
}
static void reject_gates(void) {
    size_t total=0;
    for(size_t i=0;i<sizeof(rejected)/sizeof(rejected[0]);++i) {
        size_t sites=reject_case(rejected[i],SIZE_MAX,XR_MANIFEST_INVALID);total+=sites;
        for(size_t j=0;j<sites;++j) { reject_case(rejected[i],j,XR_MANIFEST_OUT_OF_MEMORY);CHECK(attempts==j+1); }
    }
    CHECK(reject_case("[project]\nname='p'\n",SIZE_MAX,XR_MANIFEST_NOT_FOUND)>0);
    printf("12 independent manifest rejections, %zu actual OOM cleanup points PASS\n",total);
}

static const char complete_contract[] =
    "[native]\n"
    "name='full'\n"
    "version='1.0.0'\n"
    "license='MIT'\n"
    "source='local'\n"
    "audit_mode='exploratory'\n"
    "vm='unsupported'\n"
    "[[native.unit]]\n"
    "name='platform'\n"
    "kind='platform'\n"
    "purpose='host function'\n"
    "optimization='none'\nvisibility='default'\nwarnings='strict'\n"
    "[[native.symbol]]\n"
    "xray='invoke'\n"
    "native='host_invoke'\n"
    "kind='function'\n"
    "calling_convention='c'\n"
    "unit='platform'\n"
    "[native.symbol.contract]\n"
    "params=[{index=0,access='none',escape='noescape',ownership='value',output='none',nullable=false}]\n"
    "return={ownership='value',nullable=false,validity='always'}\n"
    "effects=['foreign']\n"
    "callbacks=[{index=0,context_index=-1,escape='noescape',thread='caller',lifetime='call',runtime_attach='not-required',reentrant=true}]\n"
    "failure='none'\n"
    "allocation='none'\n"
    "blocking='never'\n"
    "suspend='never'\n"
    "io='none'\n"
    "sync='none'\n"
    "panic='never'\n"
    "error='none'\n"
    "[[native.capability]]\n"
    "type='Host'\n"
    "request='share'\n"
    "attestation='test'\n"
    "scope='local'\n"
    "[[link.symbol]]\n"
    "xray='invoke'\n"
    "section='host'\n"
    "used=true\n"
    "weak=false\n"
    "[[freestanding.entry]]\n"
    "xray='start'\n"
    "symbol='start'\n"
    "kind='start'\n"
    "section='start'\n";

static size_t contract_case(size_t failure,XrManifestStatus expected) {
    reset(failure);XrCompileResources *owner=NULL;XrCompileResourceLimits limits=unlimited;
    if(xr_compile_resources_new(&limits,&owner)!=XR_COMPILE_RESOURCE_OK) { CHECK(expected==XR_MANIFEST_OUT_OF_MEMORY||expected==XR_MANIFEST_MEMORY_LIMIT);return attempts; }
    XrOsIoPolicy policy=xr_compile_io_policy(owner);XrTomlValue *document=NULL;XrNativePackagePlan *plan=NULL;
    XrTomlParseStatus parsed=xtoml_parse_owned(&policy,complete_contract,sizeof(complete_contract)-1,&parse_limits,&document);
    XrManifestStatus status=parsed==XR_TOML_PARSE_OUT_OF_MEMORY?XR_MANIFEST_OUT_OF_MEMORY:parsed==XR_TOML_PARSE_MEMORY_LIMIT?XR_MANIFEST_MEMORY_LIMIT:
        parsed==XR_TOML_PARSE_OK?xr_native_package_plan_parse_owned(&policy,document,root_path,&plan,NULL):XR_MANIFEST_INVALID;
    CHECK(status==expected);
    if(status==XR_MANIFEST_OK){
        CHECK(plan->symbol_count==1&&plan->symbols[0].contract.complete&&plan->symbols[0].contract.callback_count==1);
        CHECK(plan->entry_count==1&&plan->link_symbol_count==1&&plan->unit_count==1&&plan->capability_count==1&&!plan->capabilities[0].verified);
    }
    xr_native_package_plan_free_owned(plan);xtoml_owned_free(document);xr_compile_resources_release(owner);CHECK(!physical_live&&!block_count);return attempts;
}
static void contract_overflow_rejections(void) {
    const char *values[]={"4294967296","-1"};
    for(size_t i=0;i<2;++i) {
        reset(SIZE_MAX);XrCompileResources *owner=NULL;CHECK(xr_compile_resources_new(&unlimited,&owner)==XR_COMPILE_RESOURCE_OK);
        XrOsIoPolicy policy=xr_compile_io_policy(owner);char input[4096];const char *index=strstr(complete_contract,"index=0");CHECK(index);
        size_t prefix=(size_t)(index-complete_contract);memcpy(input,complete_contract,prefix);
        CHECK(snprintf(input+prefix,sizeof(input)-prefix,"index=%s%s",values[i],index+7)>0);
        XrTomlValue *document=NULL;XrNativePackagePlan *plan=NULL;
        CHECK(xtoml_parse_owned(&policy,input,strlen(input),&parse_limits,&document)==XR_TOML_PARSE_OK);
        CHECK(xr_native_package_plan_parse_owned(&policy,document,root_path,&plan,NULL)==XR_MANIFEST_INVALID&&!plan);
        xtoml_owned_free(document);xr_compile_resources_release(owner);CHECK(!physical_live&&!block_count);
    }
}
static void contract_gates(void) {
    size_t sites=contract_case(SIZE_MAX,XR_MANIFEST_OK);
    for(size_t i=0;i<sites;++i)CHECK(contract_case(i,XR_MANIFEST_OUT_OF_MEMORY)==i+1);
    printf("typed parameter/return/callback, capability, link and entry: %zu real OOM PASS\n",sites);fflush(stdout);
}

typedef struct FaultPolicy { XrCompileResources *owner; XrOsIoStatus failure; bool fail_alloc; } FaultPolicy;
static XrOsIoStatus fault_alloc(void *opaque,size_t bytes,void **out) {
    FaultPolicy *fault=opaque;if(fault->fail_alloc)return fault->failure;
    XrOsIoPolicy policy=xr_compile_io_policy(fault->owner);return policy.alloc(policy.context,bytes,out);
}
static void fault_free(void *opaque,void *memory) {(void)opaque;xr_compile_resources_free(memory);}
static void typed_failures(void) {
    reset(SIZE_MAX);XrCompileResources *owner=NULL;CHECK(xr_compile_resources_new(&unlimited,&owner)==XR_COMPILE_RESOURCE_OK);
    FaultPolicy fault={owner,XR_OS_IO_OK,false};XrOsIoPolicy policy={&fault,fault_alloc,fault_free};
    const char text[]="[[export.c]]\nxray='answer'\nsymbol='answer'\n";XrTomlValue *document=NULL;
    CHECK(xtoml_parse_owned(&policy,text,sizeof(text)-1,&parse_limits,&document)==XR_TOML_PARSE_OK);
    XrOsIoStatus failures[]={XR_OS_IO_IO,XR_OS_IO_OUT_OF_MEMORY,XR_OS_IO_MEMORY_LIMIT};
    XrManifestStatus expected[]={XR_MANIFEST_IO,XR_MANIFEST_OUT_OF_MEMORY,XR_MANIFEST_MEMORY_LIMIT};
    for(unsigned i=0;i<3;++i) {
        fault.failure=failures[i];fault.fail_alloc=true;
        XrProject *project=NULL;XrNativePackagePlan *plan=NULL;size_t live=physical_live;
        CHECK(xr_project_load_owned(&policy,root_path,&parse_limits,&project,NULL)==expected[i]&&!project);
        CHECK(xr_native_package_plan_parse_owned(&policy,document,root_path,&plan,NULL)==expected[i]&&!plan);
        CHECK(physical_live==live);
    }
    fault.fail_alloc=false;xtoml_owned_free(document);xr_compile_resources_release(owner);CHECK(!physical_live);
    puts("allocation policy IO, OOM and MEMORY_LIMIT preserve first cause/output/live PASS");
}
static void unc_gates(const XrOsIoPolicy *policy,const XrXirCompileContext *context) {
    char root[4096],entry[4096],share[64],manifest[80];
    CHECK(snprintf(root,sizeof(root),"\\\\localhost\\%c$%s",root_path[0],root_path+2)>0);
    DWORD attributes=GetFileAttributesA(root);
    if(attributes==INVALID_FILE_ATTRIBUTES) {
        printf("UNC administrative share NOT_RUN: Win32 error %lu\n",(unsigned long)GetLastError());return;
    }
    XrProject *project=NULL;XrSourceAuthority *authority=NULL;
    CHECK(xr_project_load_owned(policy,root,&parse_limits,&project,NULL)==XR_MANIFEST_OK&&project->native_plan);
    xr_project_free_owned(project);
    CHECK(snprintf(entry,sizeof(entry),"%s\\sub\\inner.xr",root)>0);
    CHECK(xr_source_authority_open(context,entry,NULL,&parse_limits,&authority,NULL)==XR_MANIFEST_OK);
    CHECK(xr_source_authority_entry(authority)->kind==XR_MODULE_IDENTITY_PROJECT);
    xr_source_authority_close(authority);
    CHECK(snprintf(share,sizeof(share),"\\\\localhost\\%c$\\",root_path[0])>0);
    CHECK(snprintf(manifest,sizeof(manifest),"%sxray.toml",share)>0);
    attributes=GetFileAttributesA(manifest);char *found=NULL;
    XrOsIoStatus status=xr_source_find_project_root(policy,share,&found);
    CHECK(status==(attributes==INVALID_FILE_ATTRIBUTES?XR_OS_IO_NOT_FOUND:XR_OS_IO_OK));
    if(found)policy->free(policy->context,found);
    puts("actual UNC project/native/GraphAuthority and share-root traversal PASS");
}
static void path_and_schema_gates(const char *script_path) {
    reset(SIZE_MAX);XrCompileResources *owner=NULL;CHECK(xr_compile_resources_new(&unlimited,&owner)==XR_COMPILE_RESOURCE_OK);
    XrOsIoPolicy policy=xr_compile_io_policy(owner);XrXirCompileContext context={owner,xr_xir_compile_default_limits()};
    XrSourceAuthority *graph=NULL;XrProject *project=NULL;char *found=NULL;char path[4096];
    CHECK(xr_source_authority_open(&context,"relative.xr",NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!graph);
    CHECK(xr_source_authority_open(&context,"/drive-relative.xr",NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!graph);
    CHECK(xr_project_load_owned(&policy,"/drive-relative",&parse_limits,&project,NULL)==XR_MANIFEST_BAD_ARGUMENT&&!project);
    CHECK(xr_source_find_project_root(&policy,".",&found)==XR_OS_IO_BAD_ARGUMENT&&!found);
    char drive[]={root_path[0],':','\\',0},root_manifest[]={root_path[0],':','\\','x','r','a','y','.','t','o','m','l',0};
    DWORD attr=GetFileAttributesA(root_manifest);XrOsIoStatus drive_status=xr_source_find_project_root(&policy,drive,&found);
    CHECK(drive_status==(attr==INVALID_FILE_ATTRIBUTES?XR_OS_IO_NOT_FOUND:XR_OS_IO_OK));
    if(found){CHECK(!strcmp(found,drive));xr_compile_resources_free(found);found=NULL;}
    CHECK(xr_source_find_project_root(&policy,entry_path,&found)==XR_OS_IO_BAD_ARGUMENT&&!found);
    snprintf(path,sizeof(path),"%s\\absent.xr",root_path);
    CHECK(xr_source_authority_open(&context,path,NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_NOT_FOUND&&!graph);
    CHECK(xr_source_authority_open(&context,script_path,NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_OK);
    CHECK(!xr_source_authority_project(graph)&&xr_source_authority_entry(graph)->kind==XR_MODULE_IDENTITY_SCRIPT);
    xr_source_authority_close(graph);graph=NULL;
    snprintf(path,sizeof(path),"%s\\bad\\main.xr",root_path);
    CHECK(xr_source_authority_open(&context,path,NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_INVALID&&!graph);
    snprintf(path,sizeof(path),"%s\\package",root_path);
    CHECK(xr_project_load_owned(&policy,path,&parse_limits,&project,NULL)==XR_MANIFEST_OK);
    char package_entry[4096];CHECK(snprintf(package_entry,sizeof(package_entry),"%s\\main.xr",path)>0);
    CHECK(xr_source_authority_open(&context,package_entry,NULL,&parse_limits,&graph,NULL)==XR_MANIFEST_OK);
    CHECK(xr_source_authority_entry(graph)->kind==XR_MODULE_IDENTITY_PACKAGE&&!xr_source_authority_lockfile(graph));
    xr_source_authority_close(graph);graph=NULL;
    XrProjectAuthority *authority=NULL;CHECK(xr_project_authority_build_owned(project,&authority,NULL)==XR_MANIFEST_OK);
    CHECK(strcmp(xr_project_authority_view(authority)->namespace_id,"owner/package@1.2.3")==0);
    xr_project_authority_free_owned(authority);xr_project_free_owned(project);project=NULL;authority=NULL;
    snprintf(path,sizeof(path),"%s\\badversion",root_path);
    CHECK(xr_project_load_owned(&policy,path,&parse_limits,&project,NULL)==XR_MANIFEST_OK);
    CHECK(xr_project_authority_build_owned(project,&authority,NULL)==XR_MANIFEST_INVALID&&!authority);xr_project_free_owned(project);project=NULL;
    snprintf(path,sizeof(path),"%s\\sub",root_path);
    CHECK(xr_project_load_owned(&policy,path,&parse_limits,&project,NULL)==XR_MANIFEST_NOT_FOUND&&!project);
    XrTomlParseLimits tiny={4,64};
    CHECK(xr_project_load_owned(&policy,root_path,&tiny,&project,NULL)==XR_MANIFEST_LIMIT&&!project);
    CHECK(xr_project_load_owned(&policy,root_path,&parse_limits,&project,NULL)==XR_MANIFEST_OK);
    XrProject *canary=project;
    CHECK(xr_project_load_owned(&policy,root_path,&parse_limits,&canary,NULL)==XR_MANIFEST_BAD_ARGUMENT&&canary==project);
    xr_project_free_owned(project);unc_gates(&policy,&context);xr_compile_resources_release(owner);CHECK(!physical_live&&!block_count);
    puts("absolute input, script/project authority, invalid nearer manifest, exact package version, and limits PASS");
}
#include "entry_text_cases.h"
int main(int argc, char **argv) {
    CHECK(argc>=3&&strlen(argv[1])<sizeof(root_path));strcpy(root_path,argv[1]);
    CHECK(snprintf(entry_path,sizeof(entry_path),"%s\\sub\\inner.xr",root_path)>0);
    DWORD handles_before=0,handles_after=0;CHECK(GetProcessHandleCount(GetCurrentProcess(),&handles_before));
    if(argc==3)qualify();
    entry_text_failure_matrix();entry_text_boundaries(argv[2]);
    ownership_rejections();reject_gates();contract_overflow_rejections();contract_gates();typed_failures();path_and_schema_gates(argv[2]);
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&handles_after)&&handles_before==handles_after);
    puts("all fixture Windows handle delta zero PASS");return 0;
}
