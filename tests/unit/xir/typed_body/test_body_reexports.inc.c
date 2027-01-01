/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Named re-exports borrow exactly one original declaration. */
#include "../xir_declarations_fixture.h"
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
    CHECK(!xr_hir_items_bind_reexport(items,alias,source,alias+1));
    CHECK(xr_hir_items_bind(items,source,&binding));
    CHECK(xr_hir_items_bind_reexport(items,alias,source,alias+1));
    CHECK(!xr_hir_items_bind_reexport(items,alias,source,alias+1));
    CHECK(!xr_hir_items_find(items,1,0,"Alias",&found) && found==999);
    CHECK(xr_hir_items_reexport(items,1,"Alias",NULL)==&binding);
    CHECK(!xr_hir_items_reexport(items,0,"Vector",NULL));
    CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    for (uint32_t m=2;m<8;++m) {
        spec.module=m;
        CHECK(xr_hir_items_reserve(items,&spec,&alias)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_hir_items_bind_reexport(items,alias,source,alias+1));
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
        CHECK(!xr_hir_items_reexport(items,8,spelling,NULL) && !xr_hir_items_errors(items));
        CHECK(xr_hir_items_reexport(items,1,"Alias",NULL)==&binding);
        CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    }
    CHECK(xr_hir_items_reserve(items,&spec,&alias)==XR_COMPILE_RESOURCE_OK && alias==8);
    CHECK(xr_hir_items_bind_reexport(items,alias,source,alias+1));
    memset(spelling,0,sizeof(spelling));
    CHECK(xr_hir_items_reexport(items,8,"Another",&found)==&binding && found==alias+1);
    for (uint32_t m=1;m<8;++m) CHECK(xr_hir_items_reexport(items,m,"Alias",NULL)==&binding);
    CHECK(xr_hir_items_binding_module(items,&binding,&found) && found==0);
    size_t attempts=physical_attempts-begin;
    xr_hir_items_free(items);
    xr_compile_resources_release(resources);
    CHECK(!physical_live&&!physical_bytes);
    return attempts;
}

static void reexport_declarations(const XrXirCompileContext *compile,const XrXirModule *module) {
    XrXirDeclarations view=*module->declarations;
    const XrXirTypeBinding *links=view.type_bindings[XR_XIR_BIND_NOMINAL].rows;
    CHECK(links && view.type_bindings[XR_XIR_BIND_NOMINAL].count==2);
    CHECK(links[0].role==XR_XIR_TYPE_FORWARD && links[1].role==XR_XIR_TYPE_SELECT && links[1].upstream==1);
    CHECK(!xr_xir_module_imports(&view,links[1].module,links[0].owner));
    CHECK(xr_xir_imports_type(&view,links[1].module,links[0].owner,XR_XIR_BIND_NOMINAL,links[0].declaration));
    CHECK(!xr_xir_imports_type(&view,links[1].module,links[0].owner,XR_XIR_BIND_NOMINAL,links[0].declaration+1));
    XrXirTypeBinding rows[3];
    view.type_bindings[XR_XIR_BIND_NOMINAL].rows=rows;
    for (unsigned point=0;point<10;++point) {
        rows[0]=links[0]; rows[1]=links[1];
        view.type_bindings[XR_XIR_BIND_NOMINAL].count=2;
        switch(point) {
        case 0: rows[1].selector=links[0].selector;break;
        case 1: rows[1].declaration++;break;
        case 2: rows[1].upstream=0;break;
        case 3: rows[1].upstream=2;break;
        case 4: rows[1].from=links[0].owner;break;
        case 5: rows[0].selector=links[0].name;break;
        case 6: rows[0].owner=links[0].module;break;
        case 7: rows[0].name=view.literal_count;break;
        case 8: rows[0].role=XR_XIR_TYPE_SELECT;break;
        case 9: rows[2]=rows[1]; view.type_bindings[XR_XIR_BIND_NOMINAL].count=3;break;
        }
        CHECK(xir_fixture_declarations_verify(compile,&view,module->types,
            module->function_count,XR_XIR_PROGRAM,NULL)==XR_XIR_BAD_STRUCTURE);
    }
    Cancel cancellation={0,SIZE_MAX};
    XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    size_t live=physical_live,bytes=physical_bytes;
    CHECK(xir_fixture_declarations_verify(compile,module->declarations,module->types,
        module->function_count,XR_XIR_PROGRAM,&control)==XR_XIR_OK);
    size_t polls=cancellation.polls;
    CHECK(polls>0);
    for (size_t point=1;point<=polls;point=fault_point_next(point,polls+1)) {
        cancellation=(Cancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_fixture_declarations_verify(compile,module->declarations,module->types,
            module->function_count,XR_XIR_PROGRAM,&control)==XR_XIR_CANCELLED);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
}
static void reexport_packet(const XrXirCompileContext *compile,XrXirCheckedPacket *packet) {
    XrXirArtifact *copy=NULL;
    size_t begin=physical_attempts,live=physical_live,bytes=physical_bytes;
    CHECK(xr_xir_compile_checked_read(compile,packet->bytes,packet->length,&copy,NULL)==XR_XIR_OK);
    size_t sites=physical_attempts-begin;
    CHECK(sites>0);
    xr_xir_compile_artifact_free(copy);
    copy=NULL;
    for (size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        physical_fail=physical_attempts+point;
        XrXirStatus status=xr_xir_compile_checked_read(compile,packet->bytes,packet->length,&copy,NULL);
        physical_fail=SIZE_MAX;
        CHECK(status==XR_XIR_OUT_OF_MEMORY && !copy);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    CHECK(xr_xir_compile_checked_read(compile,packet->bytes,packet->length,&copy,NULL)==XR_XIR_OK);
    printf("Named re-exports: %zu receive allocation failures, retry PASS\n",sites);
    const XrXirModule *module=xr_xir_compile_artifact_module(copy);
    const XrXirTypeBindings *aliases=&module->declarations->type_bindings[XR_XIR_BIND_NOMINAL];
    CHECK(aliases->count==2);
    const XrXirTypeBinding *row=&aliases->rows[1];
    /* Reject a well-framed, freshly hashed packet with a redirected selector. */
    const uint32_t fields[]={row->module,row->from,row->owner,row->declaration,
        row->role,row->name,row->selector,row->upstream};
    uint8_t pattern[32];
    for (size_t i=0;i<sizeof(pattern);++i) pattern[i]=(uint8_t)(fields[i/4]>>(8*(i%4)));
    size_t offset=0;
    for (size_t i=64;i+sizeof(pattern)<=packet->length;++i) {
        if (memcmp(packet->bytes+i,pattern,sizeof(pattern))) continue;
        CHECK(!offset);
        offset=i;
    }
    CHECK(offset);
    uint32_t wrong=aliases->rows[0].selector;
    for (size_t i=0;i<4;++i) packet->bytes[offset+24+i]=(uint8_t)(wrong>>(8*i));
    XrSHA256Context sha;
    xr_sha256_init(&sha);
    xr_sha256_update(&sha,packet->bytes,32);
    xr_sha256_update(&sha,packet->bytes+64,packet->length-64);
    xr_sha256_final(&sha,packet->bytes+32);
    XrXirArtifact *rejected=NULL;
    CHECK(xr_xir_compile_checked_read(compile,packet->bytes,packet->length,&rejected,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(!rejected);
    memset(packet->bytes,0xa5,packet->length);
    xr_xir_compile_checked_packet_free(packet);
    reexport_declarations(compile,module);
    xr_xir_compile_artifact_free(copy);
}
static XrXirStatus reexport_source_attempt(const XrXirCompileContext *compile,size_t point,size_t *sites) {
    static const char source[]="import { Alias } from \"./type-facade\"\n"
        "fn unwrap(v: Alias)->Alias{return v}\n";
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
    XrXirCheckedPacket packet={0};
    if (point==SIZE_MAX && !sites)
        CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(session);
    if (packet.bytes) reexport_packet(compile,&packet);
    return status;
}

static void reexport_allocation_failures(void) {
    size_t allocations=named_reexport_owner(SIZE_MAX);
    CHECK(allocations>=3);
    for (size_t point=0;point<allocations;point=fault_point_next(point,allocations)) (void)named_reexport_owner(point);

    static const char owner[]="export struct Box { value:i64 }\nexport struct Other { value:i64 }\n";
    static const char facade[]="export { Box as Alias } from \"./type-owner\"\n";
    write_bytes("type-owner.xr",owner,sizeof(owner)-1);
    write_bytes("type-facade.xr",facade,sizeof(facade)-1);
    XrCompileResources *resources=NULL;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    size_t live=physical_live,bytes=physical_bytes,sites=0;
    CHECK(reexport_source_attempt(&compile,SIZE_MAX,&sites)==XR_XIR_OK && sites>0);
    for (size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        CHECK(reexport_source_attempt(&compile,point,NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    CHECK(reexport_source_attempt(&compile,SIZE_MAX,NULL)==XR_XIR_OK);
    xr_compile_resources_release(resources);
    CHECK(!physical_live&&!physical_bytes);
    printf("Named re-exports: %zu HIR and %zu source allocation failures, retry PASS\n",allocations,sites);
}
