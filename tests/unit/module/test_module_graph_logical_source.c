/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_module_graph_logical_source.c - Governed source and owned ordinary edges
 */
#include "base/xmalloc.h"
#include "base/xcompile_resources.h"
#include "module/xmodule_graph.h"
#include "toolchain/xcompiler_session.h"
#include "../test_win_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
typedef struct GraphBlock { void *pointer;size_t bytes; } GraphBlock;
static GraphBlock blocks[512];
static size_t attempts,fail_at=SIZE_MAX,live,live_bytes;
static void *graph_malloc(size_t bytes) {
    if (attempts++==fail_at)return NULL;
    void *out=xr_malloc(bytes);CHECK(out);
    size_t i=0;while(i<512 && blocks[i].pointer)++i;CHECK(i<512);
    blocks[i]=(GraphBlock){out,bytes};++live;live_bytes+=bytes;return out;
}
static void graph_free(void *out) {
    if(!out)return;
    size_t i=0;while(i<512 && blocks[i].pointer!=out)++i;CHECK(i<512);
    --live;live_bytes-=blocks[i].bytes;blocks[i]=(GraphBlock){0};xr_free(out);
}
#pragma push_macro("xr_malloc")
#pragma push_macro("xr_free")
#undef xr_malloc
#undef xr_free
#define xr_malloc(bytes) graph_malloc(bytes)
#define xr_free(pointer) graph_free(pointer)
#include "base/xcompile_resources.c"
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_malloc")
#include "base/xfileio.h"
static size_t probes,rollback_retries;
static XrOsIoStatus observe_probe(const XrOsIoPolicy *policy,const char *path,bool allow_links) {
    ++probes;
    return xr_file_probe_owned(policy,path,allow_links);
}
#define xr_file_probe_owned observe_probe
#include "module/xmodule_resolver.c"
#undef xr_file_probe_owned
#include "module/xmodule_graph.c"
static const XrModuleIdentityAuthority script={XR_MODULE_IDENTITY_MEMORY,"logical-root",NULL};
static const XrModuleIdentityAuthority prelude={XR_MODULE_IDENTITY_STDLIB,"prelude",NULL};
static const char ordering[]="export enum Ordering { Relaxed, Acquire, Release, AcquireRelease, SeqCst }";
static XrCompileResourceLimits limits(void) {
    return (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true};
}
static XrModuleStatus probe(XrCompileResourceLimits caps,unsigned mode,XrCompileResourceStats *stats) {
    XrCompileResources *resources=NULL;XrCompilerSession *session=NULL;
    XrModuleResolver *resolver=NULL;XrModuleGraph *graph=NULL;
    XrCompileResourceStatus opened=xr_compile_resources_new(&caps,&resources);
    XrModuleStatus status=xr_module_status_from_resource(opened);
    XrCompileResourceStats baseline={0};
    if(resources)CHECK(xr_compile_resources_stats(resources,&baseline)==XR_COMPILE_RESOURCE_OK);
    if(status==XR_MODULE_OK) {
        XrCompileResourceStatus ss=xr_compile_session_new(resources,&session);
        status=xr_module_status_from_resource(ss);
    }
    if(status==XR_MODULE_OK)status=xr_compile_module_resolver_new(resources,&(XrModuleResolverConfig){0},&resolver);
    if(status==XR_MODULE_OK)status=xr_compile_module_graph_new(resources,session,resolver,&graph);
    if(status==XR_MODULE_OK)status=xr_compile_module_graph_build_source(graph,&script,"export fn entry()->i64{return 41}",NULL);
    if(status==XR_MODULE_OK)status=xr_compile_module_graph_topological_sort(graph);
    if(status==XR_MODULE_OK)status=xr_compile_module_graph_include_logical_source(graph,&prelude,
        "prelude/builtin_symbols.def","<generated Ordering>",ordering,NULL);
    if(status==XR_MODULE_OK) {
        CHECK(graph->entry_index==0 && graph->spec_count==2 && !graph->topo_order && !graph->topo_count);
        CHECK(graph->specs[1].kind==XR_MOD_STDLIB && graph->specs[1].authority.kind==XR_MODULE_IDENTITY_STDLIB);
        CHECK(!strcmp(graph->specs[1].canonical,"stdlib-module-v1:module=7:prelude:path=27:prelude/builtin_symbols.def"));
        CHECK(graph->specs[1].ast && graph->specs[1].status==XR_MODSPEC_RESOLVED);
        status=xr_compile_module_graph_add_dependency(graph,0,1);
    }
    if(status==XR_MODULE_OK)status=xr_compile_module_graph_topological_sort(graph);
    if(status==XR_MODULE_OK) {
        CHECK(graph->topo_count==2 && graph->topo_order[0]==1 && graph->topo_order[1]==0 && graph->entry_index==0);
        int *order=graph->topo_order;
        status=xr_compile_module_graph_add_dependency(graph,0,1);
        if(status==XR_MODULE_OK)CHECK(graph->topo_order==order && graph->specs[0].dep_count==1);
    }
    if(status==XR_MODULE_OK) {
        int *order=graph->topo_order;
        status=xr_compile_module_graph_include_logical_source(graph,&prelude,
            "prelude/builtin_symbols.def","<generated Ordering>",ordering,NULL);
        if(status==XR_MODULE_OK)CHECK(graph->entry_index==0 && graph->spec_count==2 && graph->topo_order==order);
    }
    if(status==XR_MODULE_OK && mode) {
        if(mode==1)status=xr_compile_module_graph_include_logical_source(graph,&prelude,
            "prelude/builtin_symbols.def","<generated Ordering>","export enum Ordering { Wrong }",NULL);
        else if(mode==2)status=xr_compile_module_graph_include_logical_source(graph,&prelude,
            "prelude/builtin_symbols.def","<changed locator>",ordering,NULL);
        else if(mode==3) {
            CHECK(xr_compile_module_graph_add_dependency(graph,-1,1)==XR_MODULE_INVALID && graph->topo_order);
            CHECK(xr_compile_module_graph_add_dependency(graph,0,2)==XR_MODULE_INVALID && graph->topo_order);
            status=xr_compile_module_graph_add_dependency(graph,1,0);
            if(status==XR_MODULE_OK)status=xr_compile_module_graph_topological_sort(graph);
            if(status==XR_MODULE_INVALID)CHECK(graph->has_cycle);
        } else if(mode==4) {
            const XrModuleIdentityAuthority wrong={XR_MODULE_IDENTITY_STDLIB,"prelude","/not-a-real-root"};
            status=xr_compile_module_graph_include_logical_source(graph,&wrong,
                "prelude/builtin_symbols.def","<generated Ordering>",ordering,NULL);
        } else CHECK(false);
    }
    if(stats && resources)CHECK(xr_compile_resources_stats(resources,stats)==XR_COMPILE_RESOURCE_OK);
    xr_compile_module_graph_free(graph);xr_compile_module_resolver_free(resolver);xr_compile_session_free(session);
    if(resources) {XrCompileResourceStats end={0};XrCompileResourceStatus es=xr_compile_resources_stats(resources,&end);if(es!=XR_COMPILE_RESOURCE_OK || end.held_bytes!=baseline.held_bytes)fprintf(stderr,"cleanup status=%d module=%d mode=%u fail=%zu attempts=%zu live=%llu blocks=%zu\n",(int)es,(int)status,mode,fail_at,attempts,(unsigned long long)end.held_bytes,live);CHECK(es==XR_COMPILE_RESOURCE_OK && end.held_bytes==baseline.held_bytes);}
    xr_compile_resources_release(resources);CHECK(!live && !live_bytes);return status;
}
static void fixture_path(char *out,const char *base,const char *name) {
    int length=snprintf(out,XR_TEST_PATH_MAX,"%s/%s",base,name);
    CHECK(length>0 && length<XR_TEST_PATH_MAX);
}
static XrModuleStatus sibling_lookup(const char *root, const char *first, const char *second,
    XrCompileResourceLimits caps, XrCompileResourceStats *stats) {
    XrCompileResources *resources=NULL;
    XrModuleResolver *resolver=NULL;
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,root};
    probes=0;
    XrModuleStatus status=xr_module_status_from_resource(xr_compile_resources_new(&caps,&resources));
    if(status==XR_MODULE_OK)
        status=xr_compile_module_resolver_new(resources,&(XrModuleResolverConfig){0},&resolver);
    XrModuleId a={0},b={0};
    if(status==XR_MODULE_OK)
        status=xr_compile_module_resolver_resolve(resolver,"./value",first,&authority,&a,NULL);
    if(status==XR_MODULE_OK)
        status=xr_compile_module_resolver_resolve(resolver,"./value",second,&authority,&b,NULL);
    if(status==XR_MODULE_OK) {
        CHECK(probes==1 && xr_hashmap_count(resolver->cache)==2 && xr_hashmap_count(resolver->siblings)==1);
        CHECK(!strcmp(a.logical_path,"value.xr") && !strcmp(a.canonical,b.canonical));
        CHECK(a.canonical!=b.canonical && a.logical_path!=b.logical_path && a.source_path!=b.source_path);
        CHECK(a.authority.physical_root!=b.authority.physical_root);
    } else CHECK(!b.canonical && !b.source_path && !b.logical_path && !b.authority.physical_root);
    /* Force a primary rehash, then a simultaneous rehash of both tables.
     * No failed insertion may leave a borrowed key pointing at a rejected id. */
    for(unsigned i=0;i<23 && status==XR_MODULE_OK;++i) {
        char importer[XR_TEST_PATH_MAX],site[32];
        CHECK(snprintf(site,sizeof(site),"site%u.xr",i)>0);
        fixture_path(importer,root,site);
        const char *levels="./././././././././././././value";
        const char *spelling=i<11 ? "./value" : levels+2*(22-i);
        XrModuleId id={0};
        status=xr_compile_module_resolver_resolve(resolver,spelling,importer,&authority,&id,NULL);
        if(status==XR_MODULE_OK) CHECK(!strcmp(a.canonical,id.canonical));
        else {
            CHECK(!id.canonical && !id.source_path && xr_hashmap_count(resolver->cache)==i+2);
            if(i>=11 && resolver->siblings) {
                void *borrowed=NULL;
                CHECK(xr_hashmap_owned_get(resolver->siblings,spelling,&borrowed)==XR_OS_IO_OK && !borrowed);
            }
            if(i==22 && !resolver->siblings && status==XR_MODULE_OUT_OF_MEMORY) {
                CHECK(!resolver->directory && !id.logical_path);
                CHECK(xr_compile_module_resolver_resolve(resolver,spelling,importer,&authority,&id,NULL)==XR_MODULE_OK);
                CHECK(!strcmp(a.canonical,id.canonical) && xr_hashmap_count(resolver->cache)==25);
                CHECK(xr_hashmap_count(resolver->siblings)==1);
                ++rollback_retries;
            }
        }
        xr_compile_module_id_cleanup(&id);
    }
    if(status==XR_MODULE_OK) {
        CHECK(probes==13 && xr_hashmap_count(resolver->cache)==25 && xr_hashmap_count(resolver->siblings)==13);
        if(stats) CHECK(xr_compile_resources_stats(resources,stats)==XR_COMPILE_RESOURCE_OK);
    }
    xr_compile_module_resolver_free(resolver);
    xr_compile_module_id_cleanup(&a);
    if(status==XR_MODULE_OK) CHECK(!strcmp(b.logical_path,"value.xr") && !strcmp(b.authority.physical_root,root));
    xr_compile_module_id_cleanup(&b);
    xr_compile_resources_release(resources);
    CHECK(!live && !live_bytes);
    return status;
}
static void directory_scope(void) {
    char directory[XR_TEST_PATH_MAX]="module-siblings-XXXXXX",root[XR_TEST_PATH_MAX];
    CHECK(xr_test_mkdtemp(directory) && xr_test_realpath_buf(directory,root,sizeof(root)));
    char first[XR_TEST_PATH_MAX],second[XR_TEST_PATH_MAX],nested[XR_TEST_PATH_MAX],folder[XR_TEST_PATH_MAX];
    char value[XR_TEST_PATH_MAX],child[XR_TEST_PATH_MAX];
    fixture_path(first,root,"main.xr");fixture_path(second,root,"sibling.xr");
    fixture_path(folder,root,"inner");CHECK(xr_test_mkdir(folder)==0);
    fixture_path(nested,folder,"main.xr");
    fixture_path(value,root,"value.xr");fixture_path(child,folder,"value.xr");
    FILE *file=fopen(value,"wb");CHECK(file && fclose(file)==0);
    file=fopen(child,"wb");CHECK(file && fclose(file)==0);
    XrCompileResourceStats stats={0};attempts=0;
    CHECK(sibling_lookup(root,first,second,limits(),&stats)==XR_MODULE_OK);
    size_t sites=attempts;CHECK(sites && sites<1000);
    for(size_t i=0;i<sites;++i) {
        attempts=0;fail_at=i;
        CHECK(sibling_lookup(root,first,second,limits(),NULL)==XR_MODULE_OUT_OF_MEMORY && attempts>i);
        fail_at=SIZE_MAX;
    }
    CHECK(rollback_retries==1);
    XrCompileResourceLimits exact={XR_COMPILE_MEMORY_FINITE,stats.peak_bytes,true};
    CHECK(sibling_lookup(root,first,second,exact,NULL)==XR_MODULE_OK);
    ++exact.memory_limit;CHECK(sibling_lookup(root,first,second,exact,NULL)==XR_MODULE_OK);
    exact.memory_limit-=2;CHECK(sibling_lookup(root,first,second,exact,NULL)==XR_MODULE_MEMORY_LIMIT);
    printf("sibling resolution: OOM=%zu held peak=%llu exact/plus/minus physical=0\n",
        sites,(unsigned long long)stats.peak_bytes);

    XrCompileResources *resources=NULL;XrModuleResolver *resolver=NULL;
    XrCompileResourceLimits caps=limits();
    CHECK(xr_compile_resources_new(&caps,&resources)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_module_resolver_new(resources,&(XrModuleResolverConfig){0},&resolver)==XR_MODULE_OK);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,root};
    XrModuleIdentityAuthority project={XR_MODULE_IDENTITY_PROJECT,"app",root};
    XrModuleIdentityAuthority foreign={XR_MODULE_IDENTITY_SCRIPT,NULL,folder};
    XrModuleId a={0},b={0},unchanged={.source_path=second};
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",first,&authority,&a,NULL)==XR_MODULE_OK);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",nested,&foreign,&unchanged,NULL)==XR_MODULE_INVALID);
    CHECK(unchanged.source_path==second && xr_hashmap_count(resolver->cache)==1);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",nested,&authority,&b,NULL)==XR_MODULE_OK);
    CHECK(strcmp(a.canonical,b.canonical) && !strcmp(b.logical_path,"inner/value.xr"));
    xr_compile_module_id_cleanup(&b);
    CHECK(xr_compile_module_resolver_resolve(resolver,"../value",nested,&authority,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(a.canonical,b.canonical) && xr_hashmap_count(resolver->cache)==3);
    xr_compile_module_id_cleanup(&b);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",first,&project,&b,NULL)==XR_MODULE_OK);
    CHECK(strcmp(a.canonical,b.canonical) && !strcmp(b.authority.namespace_id,"app"));
    xr_compile_module_id_cleanup(&b);
    size_t lower_probes=probes;
    XrModuleStatus upper=xr_compile_module_resolver_resolve(resolver,"./VALUE",second,&project,&b,NULL);
    CHECK(probes>lower_probes);
    CHECK((upper==XR_MODULE_OK && xr_hashmap_count(resolver->cache)==5) ||
        (upper==XR_MODULE_NOT_FOUND && xr_hashmap_count(resolver->cache)==4));
    xr_compile_module_id_cleanup(&b);
    char sibling[XR_TEST_PATH_MAX];
    fixture_path(sibling,folder,"other.xr");
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&foreign,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.logical_path,"value.xr") && !strcmp(b.authority.physical_root,folder));
    CHECK(strcmp(a.source_path,b.source_path));
    xr_compile_module_id_cleanup(&b);
    /* Same physical probe but a different importer root and project namespace. */
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&authority,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.logical_path,"inner/value.xr") && !strcmp(b.authority.physical_root,root));
    xr_compile_module_id_cleanup(&b);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&project,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.logical_path,"inner/value.xr") && !strcmp(b.authority.namespace_id,"app"));
    xr_compile_module_id_cleanup(&b);
    project.namespace_id="other";
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&project,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.authority.namespace_id,"other"));
    xr_compile_module_id_cleanup(&b);
    size_t before=probes;
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&foreign,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.logical_path,"value.xr") && !strcmp(b.authority.physical_root,folder));
    xr_compile_module_id_cleanup(&b);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",first,&authority,&b,NULL)==XR_MODULE_OK);
    CHECK(probes==before && !strcmp(b.source_path,a.source_path));
    xr_compile_module_id_cleanup(&b);
    fixture_path(sibling,folder,"../invalid.xr");
    CHECK(xr_compile_module_resolver_resolve(resolver,"./value",sibling,&authority,&unchanged,NULL)==XR_MODULE_INVALID);
    CHECK(unchanged.source_path==second);
#ifndef XR_OS_WINDOWS
    /* A lexical collapse of link/.. would select the wrong file on POSIX. */
    char link_path[XR_TEST_PATH_MAX],deeper[XR_TEST_PATH_MAX];
    fixture_path(link_path,root,"link");fixture_path(deeper,folder,"deeper");
    CHECK(xr_test_mkdir(deeper)==0 && symlink("inner/deeper",link_path)==0);
    CHECK(xr_compile_module_resolver_resolve(resolver,"./link/../value",first,&authority,&b,NULL)==XR_MODULE_OK);
    CHECK(!strcmp(b.logical_path,"inner/value.xr"));
    xr_compile_module_id_cleanup(&b);
    CHECK(xr_test_unlink(link_path)==0 && xr_test_rmdir(deeper)==0);
#endif
    xr_compile_module_id_cleanup(&a);
    xr_compile_module_resolver_free(resolver);xr_compile_resources_release(resources);
    CHECK(!live && !live_bytes);
    CHECK(xr_test_unlink(value)==0 && xr_test_unlink(child)==0);
    CHECK(xr_test_rmdir(folder)==0 && xr_test_rmdir(directory)==0);
}
static size_t deep_graph(size_t failure) {
    enum { count = 32768 };
    XrCompileResources *resources = NULL;
    XrCompileResourceLimits caps = limits();
    CHECK(xr_compile_resources_new(&caps,&resources) == XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats baseline = {0};
    CHECK(xr_compile_resources_stats(resources,&baseline) == XR_COMPILE_RESOURCE_OK);
    ModuleWork work = {resources,XR_MODULE_OK};
    XrModuleSpec *specs = module_calloc(&work,count,sizeof(*specs));
    int *edges = module_calloc(&work,count,sizeof(*edges));
    CHECK(specs && edges && work.status == XR_MODULE_OK);
    /* The fixture owns these two arrays. Sort only borrows their edge views. */
    XrModuleGraph graph = {.resources=resources,.specs=specs,.spec_count=count,.spec_capacity=count};
    for (int i = 0; i < count; ++i) {
        edges[i] = i+1;
        specs[i].logical_path = "node";
        specs[i].dep_indices = &edges[i];
        specs[i].dep_count = specs[i].dep_capacity = i+1 < count ? 1 : 0;
    }
    CHECK(xr_compile_module_graph_topological_sort(&graph) == XR_MODULE_OK);
    CHECK(graph.topo_count == count && !graph.has_cycle && !graph.cycle_desc);
    for (int i = 0; i < count; ++i) CHECK(graph.topo_order[i] == count-1-i);
    int *previous_order = graph.topo_order;
    edges[count-1] = 0;
    specs[count-1].dep_count = specs[count-1].dep_capacity = 1;
    size_t first = attempts;
    if (failure != SIZE_MAX) fail_at = first+failure;
    XrModuleStatus status = xr_compile_module_graph_topological_sort(&graph);
    fail_at = SIZE_MAX;
    size_t sites = attempts-first;
    if (failure == SIZE_MAX) {
        static const char prefix[] = "E0504: circular dependency: node -> node";
        CHECK(status == XR_MODULE_INVALID && graph.has_cycle && graph.cycle_desc);
        CHECK(!strncmp(graph.cycle_desc,prefix,sizeof(prefix)-1));
        CHECK(strlen(graph.cycle_desc) == strlen("E0504: circular dependency: ")+4+8*count);
        for (int i = 0; i < count; ++i)
            CHECK(graph.topo_order[i] == i && specs[i].topo_index == i && specs[i].scc_id == 0);
    } else {
        CHECK(status == XR_MODULE_OUT_OF_MEMORY && sites > failure);
        CHECK(graph.topo_order == previous_order && graph.topo_count == count && !graph.has_cycle && !graph.cycle_desc);
        for (int i = 0; i < count; ++i)
            CHECK(graph.topo_order[i] == count-1-i && specs[i].topo_index == count-1-i && specs[i].scc_id == count-1-i);
    }
    xr_compile_resources_free(graph.topo_order);
    xr_compile_resources_free(graph.cycle_desc);
    xr_compile_resources_free(edges);
    xr_compile_resources_free(specs);
    XrCompileResourceStats end = {0};
    CHECK(xr_compile_resources_stats(resources,&end) == XR_COMPILE_RESOURCE_OK && end.held_bytes == baseline.held_bytes);
    xr_compile_resources_release(resources);
    CHECK(!live && !live_bytes);
    return sites;
}
int main(void) {
    directory_scope();
    XrCompileResourceStats stats={0};attempts=0;
    CHECK(probe(limits(),0,&stats)==XR_MODULE_OK);
    size_t sites=attempts;CHECK(sites && sites<20000);
    for(unsigned mode=1;mode<=4;++mode)CHECK(probe(limits(),mode,NULL)==XR_MODULE_INVALID);
    for(size_t i=0;i<sites;++i) {
        attempts=0;fail_at=i;CHECK(probe(limits(),0,NULL)==XR_MODULE_OUT_OF_MEMORY && attempts>i);fail_at=SIZE_MAX;
    }
    XrCompileResourceLimits exact={XR_COMPILE_MEMORY_FINITE,stats.peak_bytes,true};
    CHECK(probe(exact,0,NULL)==XR_MODULE_OK);
    --exact.memory_limit;
    CHECK(probe(exact,0,NULL)==XR_MODULE_MEMORY_LIMIT);
    printf("logical graph include: actual OOM=%zu allocated=%llu peak=%llu held exact/minus physical=0\n",sites,
        (unsigned long long)stats.allocated_bytes,(unsigned long long)stats.peak_bytes);
    size_t deep_sites = deep_graph(SIZE_MAX);
    CHECK(deep_sites && deep_sites < 32);
    for (size_t i = 0; i < deep_sites; ++i) (void)deep_graph(i);
    printf("deep graph: 32768-module chain and closed cycle, actual OOM=%zu, physical=0\n",deep_sites);
    return 0;
}
