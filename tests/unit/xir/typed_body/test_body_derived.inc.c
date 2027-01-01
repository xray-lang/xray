/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * An implicit derived constructor must own one parent transaction even
 * after source retirement. Rejected requests publish neither artifact. */
#include "xir/xxir_internal.h"
typedef struct DerivedProbe {
    size_t polls, cancel_at, allocations;
} DerivedProbe;
static bool derived_cancel(const void *opaque) {
    DerivedProbe *probe=(DerivedProbe *)opaque;
    return ++probe->polls==probe->cancel_at;
}
static void derived_receipt(const XrXirCompileContext *compile,XrXirCheckedPacket *packet,uint32_t expected_creates) {
    XrXirArtifact *copy=NULL;
    CHECK(xr_xir_compile_checked_read(compile,packet->bytes,packet->length,&copy,NULL)==XR_XIR_OK);
    memset(packet->bytes,0xa5,packet->length);
    xr_xir_compile_checked_packet_free(packet);
    CHECK(xir_artifact_verify(copy,NULL, NULL)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(copy);
    uint32_t stages=0,creates=0,super_calls=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        uint32_t kind=module->declarations->functions[f].method_kind;
        if(kind==XR_XIR_CONSTRUCTOR_FIELDS)++stages;
        for(uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if(op->op==XR_XIR_CLASS_NEW) {
                CHECK(kind==XR_XIR_CONSTRUCTOR);
                ++creates;
            }
            if(kind==XR_XIR_CONSTRUCTOR_FIELDS && op->op==XR_XIR_CALL &&
                module->declarations->functions[op->immediate].method_kind==XR_XIR_CONSTRUCTOR_FIELDS)
                ++super_calls;
        }
    }
    CHECK(stages==3 && creates==expected_creates && super_calls==2);
    xr_xir_compile_artifact_free(copy);
}
static DerivedProbe derived_attempt(const XrXirCompileContext *compile,size_t point,size_t cancel_at,bool receive) {
    static const char source[]="class Leaf extends Mid{flag:bool=true}\n"
        "class Mid extends Base{items:Array<i64>=[7,8]}\n"
        "class Base{value:string=\"base-owned-value\"}\n"
        "const instance=Leaf()\nconst view:Base?=instance\n";
    DerivedProbe probe={.cancel_at=cancel_at};
    XrCompileRequestOptions options={.cancel_poll=derived_cancel,.cancel_context=&probe};
    XrCompileRequestControl control={0};
    size_t live=physical_live,bytes=physical_bytes;
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrCompilerSession *session=NULL;
    CHECK(xr_compile_session_new(compile->resources,&session)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_bind_request(session,&control)==XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,"derived",NULL};
    XrXirSourceRequest request={session,NULL,&authority,compile,NULL,NULL,XR_XIR_PROGRAM,NULL,XR_XIR_HOST_TARGET};
    XrXirSourceText text={NULL,source,sizeof(source)-1};
    XrXirSourceResult result={0};
    XrXirSourceDiagnostic diagnostic={0};
    size_t begin=physical_attempts;
    if(point!=SIZE_MAX)physical_fail=begin+point;
    XrXirStatus status=xr_xir_compile_source_check_text(&request,&text,&result,&diagnostic,NULL);
    physical_fail=SIZE_MAX;
    probe.allocations=physical_attempts-begin;
    xr_compile_session_free(session);
    XrXirStatus expected=point!=SIZE_MAX?XR_XIR_OUT_OF_MEMORY:cancel_at?XR_XIR_CANCELLED:XR_XIR_OK;
    if(status!=expected)fprintf(stderr,"derived allocation %zu poll %zu: status %u %s\n",point,cancel_at,
        (unsigned)status,diagnostic.message);
    CHECK(status==expected);
    CHECK((status==XR_XIR_OK)==(result.checked!=NULL) && (status==XR_XIR_OK)==(result.snapshot!=NULL));
    if(cancel_at)CHECK(probe.polls==cancel_at);
    XrXirCheckedPacket packet={0};
    if(receive)CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    if(receive)derived_receipt(compile,&packet,3);
    CHECK(physical_live==live && physical_bytes==bytes);
    return probe;
}
/* The producer is retired before two consumers share its relocated helper.
 * An imported class without an openness promise remains file-local. */
static void derived_library(const XrXirCompileContext *compile,const char *owner,bool open_parent,uint32_t expected_creates) {
    static const char consumer[]="import { Base } from \"./derived-base\"\n"
        "class Left extends Base{a:i64=1}\nclass Right extends Base{b:i64=2}\n"
        "print(Left().n,Right().n)\n";
    XrXirSourceResult source={0};XrXirSourceDiagnostic diagnostic={0};
    CHECK(map_library_check(compile,"derived-base.xr",owner,XR_XIR_LIBRARY,NULL,&source,&diagnostic)==XR_XIR_OK);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(source.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,XR_MAP_LIBRARY_ROOT};
    XrXirLibraryModuleInput binding={authority,"derived-base.xr"};
    XrXirLibraryInput input={.packet=packet.bytes,.length=packet.length,.modules=&binding,.module_count=1};
    xr_sha256(packet.bytes,packet.length,input.sha256);XrXirLibraryCatalog *catalog=NULL;
    CHECK(xr_xir_compile_library_catalog_new_v2(compile,&input,1,&catalog)==XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    XrXirStatus status=map_library_check(compile,"derived-consumer.xr",consumer,XR_XIR_PROGRAM,catalog,&source,&diagnostic);
    xr_xir_compile_library_catalog_free(catalog);
    if(status!=(open_parent?XR_XIR_OK:XR_XIR_BAD_TYPE))
        fprintf(stderr,"derived library (%u): %u %s\n",(unsigned)open_parent,(unsigned)status,diagnostic.message);
    if(open_parent) {
        CHECK(status==XR_XIR_OK && source.checked);
        CHECK(xr_xir_compile_checked_write(source.checked,&packet,NULL)==XR_XIR_OK);
    } else {
        CHECK(status==XR_XIR_BAD_TYPE && !source.checked && !source.snapshot);
        CHECK(strstr(diagnostic.message,"E0350: the library does not open class 'Base' for inheritance"));
    }
    xr_xir_compile_source_result_free(&source);
    if(open_parent)derived_receipt(compile,&packet,expected_creates);
}
static void derived_failures(void) {
    XrCompileResources *resources=NULL;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    DerivedProbe probe=derived_attempt(&compile,SIZE_MAX,0,true);
    CHECK(probe.allocations && probe.polls>32);
    for(size_t point=0;point<probe.allocations;point=fault_point_next(point,probe.allocations))(void)derived_attempt(&compile,point,0,false);
    for(size_t n=1;n<=32;++n)(void)derived_attempt(&compile,SIZE_MAX,n*probe.polls/32,false);
    (void)derived_attempt(&compile,SIZE_MAX,0,true);
    derived_library(&compile,"class Token {\n"
        "    value: i64 = 7\n"
        "}\n"
        "export open class Base {\n"
        "    private item: Token = Token()\n"
        "    n: i64 = 41\n"
        "}\n",true,4);
    derived_library(&compile,"class Token {\n"
        "    value: i64 = 7\n"
        "}\n"
        "export open class Base {\n"
        "    protected item: Token\n"
        "    n: i64\n"
        "    init() {\n"
        "        this.item = Token()\n"
        "        this.n = 41\n"
        "    }\n"
        "}\n",true,4);
    derived_library(&compile,"export open class Base{n:i64\ninit(){this.n=41}}\n",true,3);
    derived_library(&compile,"fn keep<T>(value:move T)->T{return value}\n"
        "export open class Base{n:i64\ninit(){this.n=keep<i64>(41)}}\n",true,3);
    derived_library(&compile,"fn note(value:i64)->i64{return value}\n"
        "export open class Base{n:i64\ninit(){const step=fn()->i64{return 40}\ndefer{note(1)}\nthis.n=step()\nthis.n+=1}}\n",true,3);
    derived_library(&compile,"export open class Base{n:i64=41}\n",true,3);
    derived_library(&compile,"export class Base{n:i64=41}\n",false,3);
    derived_library(&compile,"export class Base{n:i64\ninit(){this.n=41}}\n",false,3);
    xr_compile_resources_release(resources);
    CHECK(!physical_live&&!physical_bytes);
    printf("Implicit derived constructors: %zu allocation failures, 32 cancellations, retry PASS\n",probe.allocations);
}
