/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Exact type failures and constant keys retain their original item ordinals. */
#include "xir/xxir_typed_collection.h"
#include "xir/xxir_implementation.h"
static void array_interface_candidates(const XrXirCompileContext *compile) {
    XrXirNominalIdentity classes[3]={{.kind=XR_XIR_NOMINAL_CLASS},{.kind=XR_XIR_NOMINAL_CLASS},
        {.kind=XR_XIR_NOMINAL_CLASS}};
    XrXirNominalTable nominals={.identities=classes,.count=3};
    XrXirTypeNode nodes[3]={0};
    XrXirTypedCollectionEntry entries[4]={0};
    for(uint32_t n=0;n<3;++n) {
        nodes[n]=(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=n}};
        entries[n].value=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+n);
    }
    entries[3]=entries[1];
    XrXirInterfaceDeclaration declarations[2]={0};
    XrXirInterfaceTable interfaces={.declarations=declarations,.count=2};
    XrXirTypes types={.nodes=nodes,.count=3,.nominals=&nominals,.interfaces=&interfaces};
    XrXirImplementation records[]={
        {.nominal_declaration=1,.application={.declaration=1}},
        {.nominal_declaration=0,.application={.declaration=0}},
        {.nominal_declaration=0,.application={.declaration=1}},
        {.nominal_declaration=1,.application={.declaration=0}},
        {.nominal_declaration=2,.application={.declaration=1}}};
    struct XrXirImplementationTable witnesses={.records=records,.count=5};
    XrXirTypedCollectionInput input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.entries=entries,.count=2};
    XrXirTypedArrayInterface shared={.declaration=99};
    CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,NULL,&shared)==XR_XIR_OK && !shared.declaration && !shared.implementations);
    input.count=4;
    witnesses.count=4;
    CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,NULL,&shared)==XR_XIR_OK && !shared.declaration && !shared.implementations);
    witnesses.count=5;
    size_t bytes=physical_bytes,live=physical_live,first=physical_attempts;
    Cancel cancellation={0,SIZE_MAX};
    XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,&control,&shared)==XR_XIR_OK && shared.declaration==2);
    CHECK(shared.count==3 && shared.implementations[0]==0 && shared.implementations[1]==2 && shared.implementations[2]==4);
    CHECK(shared.ordinals[0]==1 && shared.ordinals[1]==0 && shared.ordinals[2]==2 && shared.ordinals[3]==0);
    xr_xir_typed_array_interface_free(&shared);
    size_t sites=physical_attempts-first,polls=cancellation.polls;
    CHECK(sites && polls && physical_live==live && physical_bytes==bytes);
    shared.declaration=99;
    for(size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        physical_fail=physical_attempts+point;
        CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,NULL,&shared)==XR_XIR_OUT_OF_MEMORY);
        physical_fail=SIZE_MAX;
        CHECK(shared.declaration==99 && !shared.implementations && physical_live==live && physical_bytes==bytes);
    }
    for(size_t point=1;point<=polls;point=fault_point_next(point,polls+1)) {
        cancellation=(Cancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,&control,&shared)==XR_XIR_CANCELLED);
        CHECK(shared.declaration==99 && !shared.implementations && physical_live==live && physical_bytes==bytes);
    }
    declarations[1].exported=1;
    CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,NULL,&shared)==XR_XIR_UNSUPPORTED);
    CHECK(shared.declaration==99 && !shared.implementations && physical_live==live && physical_bytes==bytes);
    declarations[1].exported=0;
    records[4].application.declaration=2;
    CHECK(xr_xir_typed_array_shared_interface(compile,&types,&witnesses,&input,NULL,&shared)==XR_XIR_BAD_STRUCTURE);
    CHECK(shared.declaration==99 && !shared.implementations && physical_live==live && physical_bytes==bytes);
}
static void collection_receivers(void) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    array_interface_candidates(&compile);
    XrXirNominalVariant variants[]={{{"A",1},0,0},{{"B",1},0,0}};
    XrXirNominalIdentity identity={.module={"m",1},.name={"Choice",6},.kind=XR_XIR_NOMINAL_ENUM,.variants=variants,.variant_count=2};
    XrXirNominalTable table={.identities=&identity,.count=1};
    XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_I64,.result=XR_XIR_STRING},
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64},{.kind=XR_XIR_TYPE_NOMINAL}};
    XrXirTypes types={.nodes=nodes,.count=3,.nominals=&table};
    XrXirTypedCollectionEntry entries[]={
        {.key=XR_XIR_I64,.value=XR_XIR_STRING,.constant={.kind=XR_XIR_KEY_SCALAR,.bits=1}},
        {.key=XR_XIR_I64,.value=XR_XIR_STRING,.constant={.kind=XR_XIR_KEY_SCALAR,.bits=2}},
        {.key=XR_XIR_I64,.value=XR_XIR_STRING,.constant={.kind=XR_XIR_KEY_SCALAR,.bits=1}}};
    XrXirTypedCollectionInput input={.kind=XR_XIR_TYPED_COLLECTION_MAP,.entries=entries,.count=3};
    XrXirTypedCollection out={0};XrXirTypedCollectionError error={0};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE &&
        error.kind==XR_XIR_TYPED_COLLECTION_DUPLICATE && error.first==0 && error.second==2);
    entries[2].constant.bits=3;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK &&
        out.kind==XR_XIR_TYPED_COLLECTION_MAP && out.key==XR_XIR_I64 && out.value==XR_XIR_STRING && out.operands==6);
    entries[1].value=XR_XIR_I64;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE &&
        error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE && error.expected==XR_XIR_STRING && error.actual==XR_XIR_I64 && error.first==0 && error.second==1);
    entries[1].value=XR_XIR_STRING;entries[1].key=XR_XIR_STRING;entries[1].constant=(XrXirConstantKey){0};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_KEY_TYPE);
    entries[1].key=XR_XIR_I64;
    entries[0]=(XrXirTypedCollectionEntry){.value=(XrXirType)256,.spread=true};
    entries[2].constant.bits=4;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK && out.operands==5);
    entries[1].constant=(XrXirConstantKey){.kind=XR_XIR_KEY_SCALAR,.bits=4};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE &&
        error.kind==XR_XIR_TYPED_COLLECTION_DUPLICATE && error.first==1 && error.second==2);
    input.count=0;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_EMPTY);
    input.has_expected=true;input.expected=(XrXirType)256;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK && out.key==XR_XIR_I64 && out.value==XR_XIR_STRING);
    input.kind=XR_XIR_TYPED_COLLECTION_ARRAY;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_CONTEXT);
    input.has_expected=false;input.count=2;
    entries[0]=(XrXirTypedCollectionEntry){.value=XR_XIR_I64};entries[1]=(XrXirTypedCollectionEntry){.value=XR_XIR_STRING};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE &&
        error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE && error.expected==XR_XIR_I64 && error.actual==XR_XIR_STRING && error.second==1);
    entries[0]=(XrXirTypedCollectionEntry){.value=(XrXirType)257,.spread=true};entries[1]=(XrXirTypedCollectionEntry){.value=XR_XIR_I64};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK && out.value==XR_XIR_I64 && out.operands==2);
    entries[1].value=XR_XIR_STRING;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE &&
        error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE && error.first==0 && error.second==1 && error.expected==XR_XIR_I64 && error.actual==XR_XIR_STRING);
    entries[0].value=XR_XIR_I64;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_SPREAD_SOURCE);
    input.kind=XR_XIR_TYPED_COLLECTION_MAP;
    for(unsigned family=0;family<5;++family) {
        XrXirType key=family==0?XR_XIR_STRING:family==1?XR_XIR_F64:family==2?XR_XIR_F32:family==3?XR_XIR_RUNE:(XrXirType)258;
        entries[0]=(XrXirTypedCollectionEntry){.key=key,.value=XR_XIR_I64};entries[1]=entries[0];
        if(family==0)entries[0].constant=(XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string={"a\0z",3}};
        else entries[0].constant=(XrXirConstantKey){.kind=family==4?XR_XIR_KEY_ENUM:XR_XIR_KEY_SCALAR,.bits=family==3?0x1f600:0};
        entries[1].constant=entries[0].constant;
        if(family==1)entries[1].constant.bits=UINT64_C(0x8000000000000000);
        if(family==2)entries[1].constant.bits=UINT32_C(0x80000000);
        CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_DUPLICATE);
    }
    entries[0]=(XrXirTypedCollectionEntry){.key=XR_XIR_F64,.value=XR_XIR_I64,.constant={.kind=XR_XIR_KEY_SCALAR,.bits=UINT64_C(0x7ff0000000000001)}};
    entries[1]=entries[0];entries[1].constant.bits=UINT64_C(0xfff123456789abcd);
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_DUPLICATE);
    entries[0]=(XrXirTypedCollectionEntry){.key=XR_XIR_STRING,.value=XR_XIR_I64,.constant={.kind=XR_XIR_KEY_STRING,.string={"a\0x",3}}};
    entries[1]=entries[0];entries[1].constant.string=(XrXirLiteral){"a\0y",3};
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK);
    XrCompileResourceStats baseline={0},after={0};CHECK(xr_compile_resources_stats(resources,&baseline)==XR_COMPILE_RESOURCE_OK);
    size_t live=physical_live,bytes=physical_bytes,first=physical_attempts;
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OK);size_t sites=physical_attempts-first;
    CHECK(sites>0);
    for(size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        out=(XrXirTypedCollection){.key=XR_XIR_RUNE,.value=XR_XIR_RUNE,.count=77,.operands=88};
        error=(XrXirTypedCollectionError){.kind=XR_XIR_TYPED_COLLECTION_DUPLICATE,.first=77,.second=88};
        physical_fail=physical_attempts+point;
        CHECK(xr_xir_typed_collection_check(&compile,&types,&input,NULL,&out,&error)==XR_XIR_OUT_OF_MEMORY);
        physical_fail=SIZE_MAX;
        CHECK(out.key==XR_XIR_RUNE && out.value==XR_XIR_RUNE && out.count==77 && out.operands==88 &&
            error.kind==XR_XIR_TYPED_COLLECTION_DUPLICATE && error.first==77 && error.second==88 &&
            physical_live==live && physical_bytes==bytes && xr_compile_resources_stats(resources,&after)==XR_COMPILE_RESOURCE_OK && after.held_bytes==baseline.held_bytes);
    }
    Cancel cancellation={0,SIZE_MAX};XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_collection_check(&compile,&types,&input,&control,&out,&error)==XR_XIR_OK);size_t polls=cancellation.polls;
    for(size_t point=1;point<=polls;point=fault_point_next(point,polls+1)) {
        cancellation=(Cancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_xir_typed_collection_check(&compile,&types,&input,&control,&out,&error)==XR_XIR_CANCELLED && physical_live==live && physical_bytes==bytes);
    }
    char first_key[12289],second_key[12289];memset(first_key,'a',sizeof(first_key));first_key[4095]=0;
    input=(XrXirTypedCollectionInput){.kind=XR_XIR_TYPED_COLLECTION_MAP,.entries=entries,.count=2};
    for(unsigned duplicate=0;duplicate<2;++duplicate) {
        memcpy(second_key,first_key,sizeof(first_key));if(!duplicate)second_key[sizeof(second_key)-1]='b';
        entries[0]=(XrXirTypedCollectionEntry){.key=XR_XIR_STRING,.value=XR_XIR_I64,
            .constant={.kind=XR_XIR_KEY_STRING,.string={first_key,sizeof(first_key)}}};
        entries[1]=entries[0];entries[1].constant.string.bytes=second_key;
        cancellation=(Cancel){0,SIZE_MAX};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_xir_typed_collection_check(&compile,&types,&input,&control,&out,&error)==(duplicate?XR_XIR_BAD_TYPE:XR_XIR_OK));
        polls=cancellation.polls;CHECK(polls>16);
        for(size_t point=1;point<=polls;point=fault_point_next(point,polls+1)) {
            cancellation=(Cancel){0,point};control=(XrCompileRequestControl){0};
            CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
            out=(XrXirTypedCollection){.count=77,.operands=88};error=(XrXirTypedCollectionError){.first=77,.second=88};
            CHECK(xr_xir_typed_collection_check(&compile,&types,&input,&control,&out,&error)==XR_XIR_CANCELLED &&
                out.count==77 && out.operands==88 && error.first==77 && error.second==88 && physical_live==live && physical_bytes==bytes);
        }
    }
    xr_compile_resources_release(resources);CHECK(!physical_live && !physical_bytes);
}
