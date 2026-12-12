/* A single source owner binds each native member once, including members
 * whose local ordinals or operations overlap across Map and Set. */
#include "shared/xnative_declaration.h"
static const char hash_query_program[]=
    "export fn first(m:Map<i64,i64>,s:Set<i64>,x:i64)->bool{\n"
    "return m.containsKey(x)&&s.contains(x)&&m.containsKey(x)&&s.contains(x)}\n"
    "export fn second(s:Set<string>,m:Map<string,string>,x:string)->bool{\n"
    "return s.contains(x)&&m.containsKey(x)&&m.get(x)!=null}\n"
    "export fn write(){\n"
    "var m:Map<i64,i64>={1:2}\nvar s=Set<i64>()\n"
    "m.set(2,3)\ns.add(2)\nm.set(1,5)\ns.add(1)\n}\n";
static void hash_observations(const XrXirSourceSnapshot *snapshot,bool dump) {
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(snapshot);
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(snapshot);
    CHECK(view && view->complete && syntax && syntax->reference_count==view->reference_count);
    struct Member {uint32_t owner;const char *name;uint32_t uses,id;};
    struct Member methods[]={{XR_NATIVE_DECLARATION_MAP,"containsKey",3,0},{XR_NATIVE_DECLARATION_SET,"contains",3,0},
        {XR_NATIVE_DECLARATION_MAP,"get",1,0},{XR_NATIVE_DECLARATION_MAP,"set",2,0},{XR_NATIVE_DECLARATION_SET,"add",2,0}};
    uint32_t map=0,set=0;
    for(uint32_t i=0;i<view->declaration_count;++i) {
        const XrXirSourceDeclaration *row=&view->declarations[i];
        CHECK(row->id==i+1 && row->range.module<view->module_count && row->name);
        if(dump)printf("decl %u %u %u %u %u %u %s %s %u %u\n",row->id,row->parent,row->kind,row->native_identity,
            row->range.module,row->generic_parent,row->name,row->signature?row->signature:"-",row->type.type,row->type.generic_owner);
        if(row->kind==XR_XIR_SOURCE_TYPE && row->native_identity==XR_NATIVE_DECLARATION_MAP) {
            CHECK(!map);map=row->id;
        }
        if(row->kind==XR_XIR_SOURCE_TYPE && row->native_identity==XR_NATIVE_DECLARATION_SET) {
            CHECK(!set);set=row->id;
        }
        if(row->kind!=XR_XIR_SOURCE_MEMBER || !row->parent || (row->parent!=map && row->parent!=set))continue;
        const XrXirSourceDeclaration *parent=&view->declarations[row->parent-1];
        const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(parent->native_identity);
        const XrNativeMemberDeclaration *member=xr_native_declaration_member(native,row->name);
        CHECK(member && member->id==row->native_identity && row->signature && !strcmp(row->signature,member->signature));
        CHECK(row->type.known && row->generic_parent==parent->id && row->generic_parent_count==native->parameter_count);
        CHECK(row->range.module==parent->range.module && row->parameter_count==member->parameter_count);
        size_t k=0;
        while(k<sizeof(methods)/sizeof(methods[0]) &&
            (methods[k].owner!=native->id || strcmp(row->name,methods[k].name)))++k;
        CHECK(k<sizeof(methods)/sizeof(methods[0]) && !methods[k].id);
        methods[k].id=row->id;
    }
    CHECK(map && set && view->declarations[map-1].range.module!=view->declarations[set-1].range.module);
    for(uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *ref=&view->references[i];
        const XrXirSourceRange *token=&syntax->references[i];
        if(dump)printf("ref %u %u %u %u %d %d %d %d\n",ref->declaration,ref->target,ref->access,token->module,
            token->line,token->column,token->end_line,token->end_column);
        for(size_t k=0;k<sizeof(methods)/sizeof(methods[0]);++k)if(ref->target==methods[k].id) {
            CHECK(ref->declaration==ref->target && ref->access==XR_XIR_SOURCE_CALL && methods[k].uses);
            --methods[k].uses;
        }
    }
    for(size_t k=0;k<sizeof(methods)/sizeof(methods[0]);++k)CHECK(methods[k].id && !methods[k].uses);
}
static void hash_native_declarations(const char *path) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext compile={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&compile.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceResult result={0};
    char text[sizeof(hash_query_program)];memcpy(text,hash_query_program,sizeof(text));
    CHECK(source(&compile,"hash-query.xr",text,XR_XIR_LIBRARY,NULL,NULL,&result)==XR_XIR_OK);
    memset(text,0xa5,sizeof(text));
    XrCompileResourceStats stats={0};
    CHECK(xr_compile_resources_stats(compile.resources,&stats)==XR_COMPILE_RESOURCE_OK);
    uint64_t peak=stats.peak_bytes;CHECK(peak>1);
    hash_observations(result.snapshot,path!=NULL);
    XrXirCheckedPacket packet={0},copy={0};
    CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirArtifact *cold=NULL;
    CHECK(xr_xir_compile_checked_read(&compile,packet.bytes,packet.length,&cold,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(cold,&copy,NULL)==XR_XIR_OK);
    CHECK(copy.length && copy.length==packet.length && !memcmp(copy.bytes,packet.bytes,copy.length));
    if(path) {
        FILE *file=fopen(path,"wb");CHECK(file);
        CHECK(fwrite(packet.bytes,1,packet.length,file)==packet.length && fclose(file)==0);
    }
    xr_xir_compile_checked_packet_free(&copy);xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(cold);xr_compile_resources_release(compile.resources);compile.resources=NULL;
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    for(uint64_t budget=peak-1;budget<=peak;++budget) {
        XrCompileResourceLimits finite={XR_COMPILE_MEMORY_FINITE,budget,true};
        CHECK(xr_compile_resources_new(&finite,&compile.resources)==XR_COMPILE_RESOURCE_OK);
        XrXirStatus status=source(&compile,"hash-query.xr",hash_query_program,XR_XIR_LIBRARY,NULL,NULL,&result);
        CHECK(status==(budget==peak?XR_XIR_OK:XR_XIR_MEMORY_LIMIT));
        CHECK((result.checked!=NULL)==(budget==peak) && (result.snapshot!=NULL)==(budget==peak));
        xr_xir_compile_source_result_free(&result);xr_compile_resources_release(compile.resources);compile.resources=NULL;
        CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    }
    fprintf(stderr,"Hash native observations peak=%llu allocations=%llu\n",
        (unsigned long long)peak,(unsigned long long)stats.allocation_count);
    CHECK(xr_compile_resources_new(&limits,&compile.resources)==XR_COMPILE_RESOURCE_OK);
    source_failures(&compile,"export fn f(m:Map<i64,i64>,s:Set<i64>)->bool{return m.containsKey(1)&&s.contains(1)&&m.containsKey(2)}\n");
    xr_compile_resources_release(compile.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
