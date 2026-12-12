/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Named re-exports borrow exactly one original declaration. */
/* Fail each allocation of a ninth item. Growth, index replacement and
 * spelling ownership must all preserve earlier aliases on the same owner. */
static size_t named_reexport_owner(size_t fail_at) {
    XrCompileResources *resources=NULL;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrHirItems *items=NULL;
    CHECK(xr_hir_items_new(resources,&items)==XR_COMPILE_RESOURCE_OK);
    XrHirItemSpec spec={"Vector",0,0,1,1,1,XR_HIR_ITEM_DECLARATION};
    uint32_t source=0,alias=0,found=999;
    int binding=0;
    CHECK(xr_hir_items_reserve(items,&spec,&source)==XR_COMPILE_RESOURCE_OK);
    spec=(XrHirItemSpec){"Alias",1,0,1,1,1,XR_HIR_ITEM_REEXPORT};
    CHECK(xr_hir_items_reserve(items,&spec,&alias)==XR_COMPILE_RESOURCE_OK);
    CHECK(!xr_hir_items_bind(items,alias,&binding));
    CHECK(!xr_hir_items_bind_reexport(items,alias,source));
    CHECK(xr_hir_items_bind(items,source,&binding));
    CHECK(xr_hir_items_bind_reexport(items,alias,source));
    CHECK(!xr_hir_items_bind_reexport(items,alias,source));
    CHECK(!xr_hir_items_find(items,1,0,"Alias",&found) && found==999);
    CHECK(xr_hir_items_reexport(items,1,"Alias")==&binding);
    CHECK(!xr_hir_items_reexport(items,0,"Vector"));
    CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    for (uint32_t m=2;m<8;++m) {
        spec.module=m;
        CHECK(xr_hir_items_reserve(items,&spec,&alias)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_hir_items_bind_reexport(items,alias,source));
    }
    char spelling[]="Another";
    spec.module=8;
    spec.name=spelling;
    alias=UINT32_MAX;
    size_t begin=physical_attempts;
    if (fail_at!=SIZE_MAX) {
        physical_fail=begin+fail_at;
        XrCompileResourceStatus status=xr_hir_items_reserve(items,&spec,&alias);
        physical_fail=SIZE_MAX;
        CHECK(status==XR_COMPILE_RESOURCE_OUT_OF_MEMORY && alias==UINT32_MAX);
        CHECK(!xr_hir_items_reexport(items,8,spelling) && !xr_hir_items_errors(items));
        CHECK(xr_hir_items_reexport(items,1,"Alias")==&binding);
        CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    }
    CHECK(xr_hir_items_reserve(items,&spec,&alias)==XR_COMPILE_RESOURCE_OK && alias==8);
    CHECK(xr_hir_items_bind_reexport(items,alias,source));
    memset(spelling,0,sizeof(spelling));
    CHECK(xr_hir_items_reexport(items,8,"Another")==&binding);
    for (uint32_t m=1;m<8;++m) CHECK(xr_hir_items_reexport(items,m,"Alias")==&binding);
    CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    size_t attempts=physical_attempts-begin;
    xr_hir_items_free(items);
    xr_compile_resources_release(resources);
    CHECK(!physical_live&&!physical_bytes);
    return attempts;
}

static XrXirStatus reexport_source_attempt(const XrXirCompileContext *compile,size_t point,size_t *sites) {
    static const char source[]="import { Box } from \"./type-owner\"\n"
        "import { Alias } from \"./type-facade\"\n"
        "fn unwrap(v: Alias)->Box{return v}\n";
    XrCompilerSession *session=NULL;
    CHECK(xr_compile_session_new(compile->resources,&session)==XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,XR_MAP_LIBRARY_ROOT};
    XrXirSourceRequest request={session,XR_MAP_LIBRARY_ROOT "/type-consumer.xr",&authority,compile,
        NULL,NULL,XR_XIR_PROGRAM,NULL,XR_XIR_HOST_TARGET};
    XrXirSourceText text={"type-consumer.xr",source,sizeof(source)-1};
    XrXirSourceResult result={0};
    XrXirSourceDiagnostic diagnostic={0};
    size_t begin=physical_attempts;
    if (point!=SIZE_MAX) physical_fail=begin+point;
    XrXirStatus status=xr_xir_compile_source_check_text(&request,&text,&result,&diagnostic,NULL);
    physical_fail=SIZE_MAX;
    if (sites) *sites=physical_attempts-begin;
    if (status!=(point==SIZE_MAX?XR_XIR_OK:XR_XIR_OUT_OF_MEMORY))
        fprintf(stderr,"re-export allocation %zu: status %u %s\n",point,(unsigned)status,diagnostic.message);
    CHECK((status==XR_XIR_OK)==(result.checked!=NULL));
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(session);
    return status;
}

static void reexport_allocation_failures(void) {
    size_t allocations=named_reexport_owner(SIZE_MAX);
    CHECK(allocations>=3);
    for (size_t point=0;point<allocations;++point) (void)named_reexport_owner(point);

    static const char owner[]="export struct Box { value:i64 }\n";
    static const char facade[]="export { Box as Alias } from \"./type-owner\"\n";
    write_bytes("type-owner.xr",owner,sizeof(owner)-1);
    write_bytes("type-facade.xr",facade,sizeof(facade)-1);
    XrCompileResources *resources=NULL;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    size_t live=physical_live,bytes=physical_bytes,sites=0;
    CHECK(reexport_source_attempt(&compile,SIZE_MAX,&sites)==XR_XIR_OK && sites>0);
    for (size_t point=0;point<sites;++point) {
        CHECK(reexport_source_attempt(&compile,point,NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    CHECK(reexport_source_attempt(&compile,SIZE_MAX,NULL)==XR_XIR_OK);
    xr_compile_resources_release(resources);
    CHECK(!physical_live&&!physical_bytes);
    printf("Named re-exports: %zu HIR and %zu source allocation failures, retry PASS\n",allocations,sites);
}
