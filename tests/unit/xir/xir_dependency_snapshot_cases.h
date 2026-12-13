/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
static void dependency_snapshot_cases(const XrXirSourceRequest *request) {
    enum { count = 401 };
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,entry_text,sizeof(entry_text)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(result.checked);
    XrXirSourceView view=*xr_xir_compile_source_snapshot_view(result.snapshot);
    XrXirSourceQueryModule modules[count]={0};
    XrXirSourceDependency rows[count]={0};
    char paths[count][32];
    uint32_t edges[count][4];
    size_t edge_count=0;
    CHECK(view.module_count<=count);
    memcpy(modules,view.modules,view.module_count*sizeof(*modules));
    for (uint32_t i=0;i<count;++i) {
        CHECK(snprintf(paths[i],sizeof(paths[i]),"m%u.xr",(unsigned)i)>0);
        uint32_t module=count-1-i;
        if (module>=view.module_count)
            modules[module]=(XrXirSourceQueryModule){.identity=paths[i],.path=paths[i]};
        uint32_t n=i<4 ? i : 4;
        for (uint32_t j=0;j<n;++j) edges[i][j]=module+j+1;
        edge_count+=n;
        rows[i]=(XrXirSourceDependency){module,XR_XIR_DEPENDENCY_FILE,paths[i],n?edges[i]:NULL,n};
    }
    view.modules=modules;view.module_count=count;
    XrXirSourceSnapshot *copy=NULL;
    CHECK(xr_xir_compile_source_snapshot_copy_v2(context,&view,result.checked->construction,&copy)==XR_XIR_OK);
    XrXirSourceDependencies facts={rows,count,count-1,paths[count-1]};
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    edges[1][0]=0;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    edges[1][0]=count-1;
    rows[0].module=rows[1].module;
    CHECK(xr_xir_compile_source_snapshot_dependencies_copy(copy,&facts)==XR_XIR_BAD_STRUCTURE);
    rows[0].module=count-1;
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
    memset(paths,0,sizeof(paths));memset(edges,0,sizeof(edges));memset(rows,0,sizeof(rows));
    const XrXirSourceDependencies *owned=xr_xir_compile_source_snapshot_dependencies(copy);
    CHECK(owned && owned->count==count && owned->entry==count-1 && !strcmp(owned->entry_path,"m400.xr"));
    for (uint32_t i=0;i<count;++i) {
        const XrXirSourceDependency *row=&owned->entries[i];
        char path[32];
        CHECK(snprintf(path,sizeof(path),"m%u.xr",(unsigned)i)>0);
        CHECK(row->module==count-1-i && row->kind==XR_XIR_DEPENDENCY_FILE && !strcmp(row->path,path));
        CHECK(row->import_count==(i<4 ? i : 4) && !!row->imports==!!i);
        for (uint32_t j=0;j<row->import_count;++j) CHECK(row->imports[j]==count-i+j);
    }
    xr_xir_compile_source_snapshot_free(copy);
    text_physical_zero();
}
