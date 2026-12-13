/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "module/xmodule_graph.h"
static void dependency_snapshot_cases(const XrXirSourceRequest *request) {
    enum { count = 401 };
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,entry_text,sizeof(entry_text)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(result.checked);
    XrXirSourceView view=*xr_xir_compile_source_snapshot_view(result.snapshot);
    XrXirSourceQueryModule modules[count]={0};
    XrModuleSpec specs[count]={0};
    int topo[count];
    char paths[count][32];
    int edges[count][4];
    size_t edge_count=0;
    CHECK(view.module_count<=count);
    memcpy(modules,view.modules,view.module_count*sizeof(*modules));
    for (uint32_t i=0;i<count;++i) {
        CHECK(snprintf(paths[i],sizeof(paths[i]),"m%u.xr",(unsigned)i)>0);
        uint32_t module=count-1-i;
        if (module>=view.module_count)
            modules[module]=(XrXirSourceQueryModule){.identity=paths[i],.path=paths[i]};
        int n=i<4 ? (int)i : 4;
        for (int j=0;j<n;++j) edges[i][j]=(int)module+j+1;
        edge_count+=(size_t)n;
        topo[i]=(int)module;
        specs[module]=(XrModuleSpec){.kind=XR_MOD_FILE,.source_path=paths[i],
            .dep_indices=n?edges[i]:NULL,.dep_count=n};
    }
    view.modules=modules;view.module_count=count;
    XrXirSourceSnapshot *copy=NULL;
    CHECK(xr_xir_compile_source_snapshot_copy_v2(context,&view,result.checked->construction,&copy)==XR_XIR_OK);
    XrModuleGraph facts={.specs=specs,.spec_count=count,.entry_index=0,.topo_count=count,.topo_order=topo};
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    edges[1][0]=0;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    edges[1][0]=count-1;
    topo[0]=topo[1];
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    topo[0]=count-1;
    topo[1]=topo[0];
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    topo[1]=count-2;
    edges[1][0]=topo[1];
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    edges[1][0]=-1;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    edges[1][0]=count;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    edges[1][0]=count-1;
    specs[0].dep_count=-1;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    specs[0].dep_count=4;
    specs[0].dep_indices=NULL;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    specs[0].dep_indices=edges[count-1];
    facts.has_cycle=true;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    facts.has_cycle=false;
    facts.entry_index=count;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    facts.entry_index=0;
    specs[0].source_path=NULL;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    specs[0].canonical=paths[count-1];
    specs[1].kind=(XrModuleKind)99;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    specs[1].kind=XR_MOD_STDLIB;
    specs[1].authority.namespace_id=paths[count-2];
    specs[1].source_path=paths[0];
    CHECK(!xr_xir_compile_source_snapshot_dependencies(copy));
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    for (size_t n=0;n<2;++n) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+n;
        CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && !xr_xir_compile_source_snapshot_dependencies(copy));
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    size_t begin=source_fixture_compile_attempts;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_OK);
    printf("Dependency snapshot rows=%u edges=%zu allocations=%zu retained=%zu\n",
        (unsigned)count,edge_count,source_fixture_compile_attempts-begin,source_fixture_compile_bytes-bytes);
    CHECK(source_fixture_compile_attempts-begin==2 && source_fixture_compile_live==live+1);
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    xr_xir_compile_source_result_free(&result);
    memset(paths,0,sizeof(paths));memset(edges,0,sizeof(edges));memset(specs,0,sizeof(specs));memset(topo,0,sizeof(topo));
    const XrXirSourceDependencies *owned=xr_xir_compile_source_snapshot_dependencies(copy);
    CHECK(owned && owned->count==count && owned->entry==count-1 && !strcmp(owned->entry_path,"m400.xr"));
    for (uint32_t i=0;i<count;++i) {
        const XrXirSourceDependency *row=&owned->entries[i];
        char path[32];
        CHECK(snprintf(path,sizeof(path),"m%u.xr",(unsigned)i)>0);
        XrXirSourceDependencyKind kind=i==count-2 ? XR_XIR_DEPENDENCY_STDLIB : XR_XIR_DEPENDENCY_FILE;
        CHECK(row->module==count-1-i && row->kind==kind && !strcmp(row->path,path));
        CHECK(row->import_count==(i<4 ? i : 4) && !!row->imports==!!i);
        for (uint32_t j=0;j<row->import_count;++j) CHECK(row->imports[j]==count-i+j);
    }
    xr_xir_compile_source_snapshot_free(copy);
    text_physical_zero();
}
