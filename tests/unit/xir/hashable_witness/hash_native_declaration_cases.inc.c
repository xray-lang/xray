/* Members of Map and Set, whose ordinals and operations overlap, in one program. */
static const char hash_member_program[]=
    "export fn first(m:Map<i64,i64>,s:Set<i64>,x:i64)->bool{\n"
    "return m.containsKey(x)&&s.contains(x)&&m.containsKey(x)&&s.contains(x)}\n"
    "export fn second(s:Set<string>,m:Map<string,string>,x:string)->bool{\n"
    "return s.contains(x)&&m.containsKey(x)&&m.get(x)!=null}\n"
    "export fn write(){\n"
    "var m:Map<i64,i64>={1:2}\nvar s=Set<i64>()\n"
    "m.set(2,3)\ns.add(2)\nm.set(1,5)\ns.add(1)\n}\n";
static void hash_members(void) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext compile={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&compile.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceResult result={0};
    char text[sizeof(hash_member_program)];memcpy(text,hash_member_program,sizeof(text));
    CHECK(source(&compile,"hash-members.xr",text,XR_XIR_LIBRARY,NULL,NULL,&result)==XR_XIR_OK);
    memset(text,0xa5,sizeof(text));
    XrCompileResourceStats stats={0};
    CHECK(xr_compile_resources_stats(compile.resources,&stats)==XR_COMPILE_RESOURCE_OK);
    uint64_t peak=stats.peak_bytes;CHECK(peak>1);
    XrXirCheckedPacket packet={0},copy={0};
    CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirArtifact *cold=NULL;
    CHECK(xr_xir_compile_checked_read(&compile,packet.bytes,packet.length,&cold,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(cold,&copy,NULL)==XR_XIR_OK);
    CHECK(copy.length && copy.length==packet.length && !memcmp(copy.bytes,packet.bytes,copy.length));
    xr_xir_compile_checked_packet_free(&copy);xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(cold);xr_compile_resources_release(compile.resources);compile.resources=NULL;
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    for(uint64_t budget=peak-1;budget<=peak;++budget) {
        XrCompileResourceLimits finite={XR_COMPILE_MEMORY_FINITE,budget,true};
        CHECK(xr_compile_resources_new(&finite,&compile.resources)==XR_COMPILE_RESOURCE_OK);
        XrXirStatus status=source(&compile,"hash-members.xr",hash_member_program,XR_XIR_LIBRARY,NULL,NULL,&result);
        CHECK(status==(budget==peak?XR_XIR_OK:XR_XIR_MEMORY_LIMIT));
        CHECK((result.checked!=NULL)==(budget==peak) && (result.snapshot!=NULL)==(budget==peak));
        xr_xir_compile_source_result_free(&result);xr_compile_resources_release(compile.resources);compile.resources=NULL;
        CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    }
    fprintf(stderr,"Hash members peak=%llu allocations=%llu\n",
        (unsigned long long)peak,(unsigned long long)stats.allocation_count);
    CHECK(xr_compile_resources_new(&limits,&compile.resources)==XR_COMPILE_RESOURCE_OK);
    source_failures(&compile,"export fn f(m:Map<i64,i64>,s:Set<i64>)->bool{return m.containsKey(1)&&s.contains(1)&&m.containsKey(2)}\n");
    xr_compile_resources_release(compile.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
