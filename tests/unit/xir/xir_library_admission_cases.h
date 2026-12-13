/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_library_admission_cases.h - Checked catalog receiving controls
 *
 * KEY CONCEPT:
 *   Compare the same consumer against the same immutable input while changing
 *   only the request's structural limits.
 */
#include "xir/xxir_library_catalog_internal.h"

static size_t admission_receive(XrXirSourceRequest,XrCompileRequestControl *,XrXirStatus);

/* Produce a real module, then destroy the producing session and packet before
 * importing through a catalog rooted in the consumer's empty directory. */
static XrXirLibraryCatalog *admission_catalog(XrXirCompileContext *context,XrXirSourceRequest receiver) {
    XrModuleIdentityAuthority math={XR_MODULE_IDENTITY_STDLIB,"math",XR_SOURCE_TEXT_STDLIB};
    XrCompilerSession *session=NULL;
    CHECK(xr_compile_session_new(context->resources,&session)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest request={session,XR_SOURCE_TEXT_STDLIB "/math/math.xr",&math,context,
        XR_SOURCE_TEXT_STDLIB,NULL,XR_XIR_LIBRARY,NULL,XR_XIR_HOST_TARGET};
    XrXirSourceResult producer={0}; XrXirSourceDiagnostic diagnostic={0};
    XrXirStatus status=xr_xir_compile_source_check(&request,&producer,&diagnostic,NULL);
    if (status!=XR_XIR_OK) fprintf(stderr,"Math producer %u: %s\n",status,diagnostic.message);
    CHECK(status==XR_XIR_OK);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(producer.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&producer);
    xr_compile_session_free(session);
    XrXirLibraryModuleInput binding={{XR_MODULE_IDENTITY_STDLIB,"math",receiver.stdlib_path},"math/math.xr"};
    XrXirLibraryInput input={packet.bytes,packet.length,{0},&binding,1};
    xr_sha256(packet.bytes,packet.length,input.sha256);
    XrXirLibraryCatalog *catalog=NULL;
    input.sha256[0]^=1;
    CHECK(xr_xir_compile_library_catalog_new_v2(context,&input,1,&catalog)==XR_XIR_BAD_STRUCTURE && !catalog);
    input.sha256[0]^=1;
    status=xr_xir_compile_library_catalog_new_v2(context,&input,1,&catalog);
    if (status!=XR_XIR_OK) fprintf(stderr,"Math catalog %u\n",status);
    CHECK(status==XR_XIR_OK && catalog);
    XrXirLibraryCatalog *second=NULL;
    CHECK(xr_xir_compile_library_catalog_new_v2(context,&input,1,&second)==XR_XIR_OK);
    size_t count=0;
    const XrModuleResourceBinding *row=xr_xir_compile_library_catalog_resources_v2(catalog,&count);
    CHECK(count==1 && xir_library_catalog_owns(catalog,row));
    const XrModuleResourceBinding *other=xr_xir_compile_library_catalog_resources_v2(second,&count);
    CHECK(count==1 && xir_library_catalog_owns(second,other) && other->checked!=row->checked);
    XrModuleResourceBinding clone=*row;
    CHECK(!xir_library_catalog_owns(catalog,&clone) && !xir_library_catalog_owns(catalog,other));
    /* Deliberate fault in private storage. Even equal packets and a shared
     * ledger cannot authorize a substitution at the original row address. */
    receiver.libraries=catalog;
    XrModuleResourceBinding *fault=(XrModuleResourceBinding *)row;
    fault->checked=other->checked;
    CHECK(!xir_library_catalog_owns(catalog,row));
    admission_receive(receiver,NULL,XR_XIR_BAD_STRUCTURE);
    fault->checked=clone.checked;
    fault->checked_module=1;
    CHECK(!xir_library_catalog_owns(catalog,row));
    admission_receive(receiver,NULL,XR_XIR_BAD_STRUCTURE);
    fault->checked_module=0;
    CHECK(xir_library_catalog_owns(catalog,row));
    xr_xir_compile_library_catalog_free(second);
    second=NULL;
    /* Authenticate both digests after removing the target. */
    CHECK(packet.length>=64);
    memset(packet.bytes+20,0,4);
    XrSHA256Context sha;
    xr_sha256_init(&sha);
    xr_sha256_update(&sha,packet.bytes,32);
    xr_sha256_update(&sha,packet.bytes+64,packet.length-64);
    xr_sha256_final(&sha,packet.bytes+32);
    xr_sha256(packet.bytes,packet.length,input.sha256);
    CHECK(xr_xir_compile_library_catalog_new_v2(context,&input,1,&second)==XR_XIR_BAD_LAYOUT && !second);
    memset(packet.bytes,0xa5,packet.length);
    xr_xir_compile_checked_packet_free(&packet);
    return catalog;
}

static size_t admission_receive(XrXirSourceRequest input,XrCompileRequestControl *control,
    XrXirStatus expected) {
    static const char source[]="import math\nprint(math.lerp(1.0,3.0,0.5), math.PI)\n";
    XrXirSourceText text={"root.xr",source,sizeof(source)-1};
    XrXirSourceResult result={0}; XrXirSourceDiagnostic diagnostic={0};
    size_t live=source_fixture_compile_live,held=source_fixture_compile_bytes;
    CHECK(xr_compile_session_new(input.context->resources,&input.session)==XR_COMPILE_RESOURCE_OK);
    if (control) CHECK(xr_compile_session_bind_request(input.session,control)==XR_COMPILE_RESOURCE_OK);
    size_t before=source_fixture_compile_attempts;
    if (expected==XR_XIR_OUT_OF_MEMORY) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=before+64;
    }
    XrXirStatus status=xr_xir_compile_source_check_text(&input,&text,&result,&diagnostic,NULL);
    size_t attempts=source_fixture_compile_attempts-before;
    if (expected==XR_XIR_OUT_OF_MEMORY) {
        source_fixture_compile_fail_at=SIZE_MAX;
        CHECK(source_fixture_compile_injected);
        source_fixture_compile_injected=false;
    }
    if (status!=expected) fprintf(stderr,"Math receiver %u: %s\n",status,diagnostic.message);
    CHECK(status==expected && diagnostic.status==status);
    CHECK(status==XR_XIR_OK ? result.checked && result.snapshot : !result.checked && !result.snapshot);
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(input.session);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==held);
    return attempts;
}

static void library_admission_cases(const XrXirSourceRequest *request) {
    XrCompileResourceLimits limits=text_limits();
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest input=*request;
    input.stdlib_path=request->authority->physical_root;
    input.context=&context;
    XrXirLibraryCatalog *catalog=admission_catalog(&context,input);
    input.libraries=catalog;
    XrXirSourceResult foreign={0};
    CHECK(text_check(&input,"root.xr",entry_text,sizeof(entry_text)-1,text_limits(),&foreign)==XR_XIR_BAD_STRUCTURE);
    CHECK(!foreign.checked && !foreign.snapshot);
    size_t admitted=admission_receive(input,NULL,XR_XIR_OK);
    --context.limits.frame_bytes;
    size_t rechecked=admission_receive(input,NULL,XR_XIR_OK);
    fprintf(stderr,"Math Catalog: %zu exact, %zu different limits\n",admitted,rechecked);
    CHECK(XR_XIR_PARANOID ? admitted==rechecked : admitted<rechecked);
    context.limits.instructions=1;
    admission_receive(input,NULL,XR_XIR_BUDGET);
    context.limits=xr_xir_compile_default_limits();
    admission_receive(input,NULL,XR_XIR_OUT_OF_MEMORY);
    TextCancel state={0,0};
    XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    admission_receive(input,&control,XR_XIR_OK);
    CHECK(state.polls>2);
    state=(TextCancel){0,state.polls/2};
    control=(XrCompileRequestControl){0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    admission_receive(input,&control,XR_XIR_CANCELLED);
    options=(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER};
    control=(XrCompileRequestControl){0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    admission_receive(input,&control,XR_XIR_DEADLINE);
    CHECK(admission_receive(input,NULL,XR_XIR_OK)==admitted);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_resources_release(context.resources);
    text_physical_zero();
}
