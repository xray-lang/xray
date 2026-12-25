/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Native optional holes and final operands share one declaration-owned map. */
static void native_named_binding_receivers(void) {
    XrCompileResources *resources=NULL;XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirTypes types={0};XrXirTypedBody *body=NULL;CHECK(xr_xir_typed_body_new(resources,&types,&body)==XR_XIR_OK);
    XrXirTypedBodyScope scope={0};CHECK(xr_xir_typed_body_scope(body,scope,(XrXirTypedBodyOrigin){0},NULL,&scope)==XR_XIR_OK);
    const XrNativeTypeDeclaration *owner=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ARRAY);
    const XrNativeMemberDeclaration *member=xr_native_declaration_member(owner,"fill");CHECK(member);
    XrXirType parameters[]={XR_XIR_I64,XR_XIR_I64,XR_XIR_I64};
    XrXirTypedSignatureInput input={.types=&types,.scope=scope,.family=XR_XIR_TYPED_CALL_NATIVE,.count=3,
        .native_parameters=parameters,.native_owner=XR_NATIVE_DECLARATION_ARRAY,.native_member=member};
    XrNativeMemberDeclaration fabricated=*member;input.native_member=&fabricated;
    XrXirTypedBodySignature signature={0};
    CHECK(xr_xir_typed_body_signature(body,&input,NULL,&signature,NULL)==XR_XIR_BAD_STRUCTURE&&!signature.owner);
    input.native_member=member;input.native_owner=XR_NATIVE_DECLARATION_STRING;
    CHECK(xr_xir_typed_body_signature(body,&input,NULL,&signature,NULL)==XR_XIR_BAD_STRUCTURE&&!signature.owner);
    input.native_owner=XR_NATIVE_DECLARATION_ARRAY;input.count=2;
    CHECK(xr_xir_typed_body_signature(body,&input,NULL,&signature,NULL)==XR_XIR_BAD_STRUCTURE&&!signature.owner);
    input.count=3;signature=binding_signature(body,input);memset(parameters,0xa5,sizeof(parameters));
    XrXirTypedCallBindingError error={0};CHECK(xr_xir_typed_body_call_bind_open(body,signature,NULL,&error)==XR_XIR_OK);
    uint32_t formal=UINT32_MAX;
    CHECK(xr_xir_typed_body_call_bind_argument(body,signature,"end",3,1,false,NULL,&formal,&error)==XR_XIR_OK&&formal==2);
    CHECK(xr_xir_typed_body_call_bind_argument(body,signature,"value",5,1,false,NULL,&formal,&error)==XR_XIR_OK&&formal==0);
    XrXirTypedCallBinding binding={0};CHECK(xr_xir_typed_body_call_bind_seal(body,signature,NULL,&binding,&error)==XR_XIR_OK);
    CHECK(binding.argument_formals[0]==2&&binding.argument_formals[1]==0&&binding.formal_arguments[1]==UINT32_MAX);
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action={0};XrXirInstruction finish={.op=XR_XIR_INVALID,.type=XR_XIR_UNIT};
    CHECK(xr_xir_typed_body_call_finish(body,signature,&finish,NULL,&use,&action)==XR_XIR_BAD_STRUCTURE);
    for(uint32_t a=0;a<2;++a) {
        uint32_t p=binding.argument_formals[a];
        XrXirTypedCallUseInput argument={.types=&types,.scope=scope,.kind=XR_XIR_TYPED_CALL_ACCESS,
            .formal=p,.argument=a,.access=XR_CALL_ARG_PLAIN};
        CHECK(xr_xir_typed_body_call_argument(body,signature,&argument,NULL,&use,&action)==XR_XIR_OK);owned_marker(body,use);
        argument.kind=XR_XIR_TYPED_CALL_VALUE;argument.type=XR_XIR_I64;argument.value=p+10;
        CHECK(xr_xir_typed_body_call_argument(body,signature,&argument,NULL,&use,&action)==XR_XIR_OK);
        owned_projection(body,use,(XrXirTypedBodyProjection){.function=0,.formal=p,.argument=a,
            .type=XR_XIR_I64,.source_value=p+10,.has_value=true,.value=p+10});
    }
    XrXirTypedCallUseInput final={.types=&types,.scope=scope,.kind=XR_XIR_TYPED_CALL_FINAL,.formal=2,.argument=0,
        .type=XR_XIR_I64,.value=12,.check_type=true,.expected=XR_XIR_I64};
    CHECK(xr_xir_typed_body_call_argument(body,signature,&final,NULL,&use,&action)==XR_XIR_BAD_STRUCTURE);
    for(uint32_t p=0;p<3;p+=2) {
        final.formal=p;final.argument=binding.formal_arguments[p];final.value=p+10;
        CHECK(xr_xir_typed_body_call_argument(body,signature,&final,NULL,&use,&action)==XR_XIR_OK);
        owned_projection(body,use,(XrXirTypedBodyProjection){.function=0,.formal=p,.argument=binding.formal_arguments[p],
            .type=XR_XIR_I64,.source_value=p+10,.has_value=true,.value=p+10});
    }
    CHECK(xr_xir_typed_body_call_finish(body,signature,&finish,NULL,&use,&action)==XR_XIR_OK);
    CHECK(xr_xir_typed_body_finish(body,NULL)==XR_XIR_OK);
    parameters[0]=parameters[1]=parameters[2]=XR_XIR_I64;signature=binding_signature(body,input);
    CHECK(xr_xir_typed_body_call_finish(body,signature,&finish,NULL,&use,&action)==XR_XIR_BAD_STRUCTURE);
    xr_xir_typed_body_free(body);xr_compile_resources_release(resources);CHECK(!physical_live&&!physical_bytes);
}
/* Compile a program for its allocations, each of which then fails, and for its
 * cancellation points. A part takes every parts-th of the points visited. */
static void named_source_case(const char *source,size_t part,size_t parts) {
    XrCompileResources *resources=NULL;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    size_t length=strlen(source)+1;
    char text[512];
    CHECK(length<=sizeof(text));
    memcpy(text,source,length);
    XrXirSourceResult result={0};
    size_t first=physical_attempts;
    CHECK(collection_source_receive(&compile,text,NULL,&result)==XR_XIR_OK);
    size_t sites=physical_attempts-first;
    CHECK(sites>0);
    /* The result keeps nothing of the text it was made from. */
    memset(text,0xa5,sizeof(text));
    CHECK(xr_xir_compile_artifact_verify(result.checked,NULL)==XR_XIR_OK);
    collection_source_retire(&result);
    size_t live=physical_live,bytes=physical_bytes;
    size_t step=point_step(sites);
    for (size_t point=part*step;point<sites;point+=parts*step) {
        physical_fail=physical_attempts+point;
        XrXirStatus status=collection_source_receive(&compile,source,NULL,&result);
        physical_fail=SIZE_MAX;
        if (status!=XR_XIR_OUT_OF_MEMORY)
            fprintf(stderr,"Named source fault %zu/%zu status %u\n%s",point,sites,(unsigned)status,source);
        CHECK(status==XR_XIR_OUT_OF_MEMORY && !result.checked && !result.snapshot);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    Cancel cancellation={0,SIZE_MAX};
    XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(collection_source_receive(&compile,source,&control,&result)==XR_XIR_OK);
    size_t polls=cancellation.polls;
    collection_source_retire(&result);
    CHECK(polls>0);
    step=point_step(polls);
    for (size_t point=part*step+1;point<=polls;point+=parts*step) {
        cancellation=(Cancel){0,point};
        control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        XrXirStatus status=collection_source_receive(&compile,source,&control,&result);
        CHECK(status==XR_XIR_CANCELLED && !result.checked && !result.snapshot);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    xr_compile_resources_release(resources);
    CHECK(!physical_live && !physical_bytes);
}
static void named_source_failures(size_t part,size_t parts) {
    CHECK(part<parts);
    static const char *const sources[]={
        "fn initial()->i64{return 10}\nfn addition()->fn(move i64,i64)->i64{return (a,b)=>a+b}\n"
        "fn main(){const xs=[1,2,3];print(xs.reduce(initial:initial(),callback:addition()));"
        "const ys=xs.map(callback:(item,index)=>item+index);print(ys[0])}\nmain()\n",
        "fn main(){var xs=[1,2,3];xs.fill(end:2,value:9);xs.set(value:8,index:0);print(xs[0])}\nmain()\n",
        "fn main(){var xs={\"a\":1};xs.set(value:2,key:\"b\");xs.forEach(callback:(key,value)=>print(value))}\nmain()\n",
        "fn main(){const xs=Set([1,2]);xs.forEach(callback:(value)=>print(value))}\nmain()\n",
        "fn outer()->i64{const base=7;fn add(a:i64,b:i64=2)->i64{return base+a*10+b};return add(a:3)}\nprint(outer())\n",
        "fn outer()->i64{const base=7;fn add(a:i64,b:i64)->i64{return base+a*10+b};return add(b:2,a:3)}\nprint(outer())\n",
    };
    for (size_t i=0;i<sizeof(sources)/sizeof(*sources);++i) named_source_case(sources[i],part,parts);
}
