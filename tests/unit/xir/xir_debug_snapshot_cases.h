/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
static void debug_snapshot_variant(const XrXirSourceRequest *request,unsigned mode) {
    char source[16384];
    size_t length=0;
    for (unsigned i=0;i<128;++i) {
        int n=snprintf(source+length,sizeof(source)-length,
            "fn sample%u(x:i64)->i64{const y=x+%u;return y}\n",i,i);
        CHECK(n>0 && (size_t)n<sizeof(source)-length);
        length+=(size_t)n;
    }
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,length,text_limits(),&result)==XR_XIR_OK);
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(result.checked);
    const XrXirSourceDebugView *debug=xr_xir_compile_source_snapshot_debug(result.snapshot);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result.snapshot);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    XrXirSourceDebugFunction rows[256];
    CHECK(debug && debug->function_count>=128 && debug->function_count<=256 && !debug->global_count);
    memcpy(rows,debug->functions,debug->function_count*sizeof(*rows));
    XrXirSourceDebugView sparse=*debug;
    sparse.functions=rows;
    debug=&sparse;
    for (uint32_t f=0;f<debug->function_count;++f) {
        CHECK(!rows[f].throw_count && !rows[f].handler_count && !rows[f].route_count);
        if (mode==2 || (mode==1 && (f&1))) rows[f].points=NULL;
    }
    size_t attempts=mode==2 ? 2 : 3;
    XrXirSourceSnapshot *copy=NULL;
    CHECK(xr_xir_compile_source_snapshot_copy_v2(context,view,result.checked->construction,&copy)==XR_XIR_OK);
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    for (size_t n=0;n<attempts;n=fault_point_next(n,attempts)) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+n;
        CHECK(xr_xir_compile_source_snapshot_debug_copy(copy,debug,module)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && !xr_xir_compile_source_snapshot_debug(copy));
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    size_t begin=source_fixture_compile_attempts;
    CHECK(xr_xir_compile_source_snapshot_debug_copy(copy,debug,module)==XR_XIR_OK);
    printf("Debug snapshot functions=%u allocations=%zu retained=%zu\n",
        (unsigned)debug->function_count,source_fixture_compile_attempts-begin,source_fixture_compile_bytes-bytes);
    CHECK(source_fixture_compile_attempts-begin==attempts);
    CHECK(xr_xir_compile_source_snapshot_debug_copy(copy,debug,module)==XR_XIR_BAD_STRUCTURE);
    const XrXirSourceDebugView *owned=xr_xir_compile_source_snapshot_debug(copy);
    CHECK(owned && owned->function_count==debug->function_count);
    uint32_t observed=0,unmapped=0;
    for (uint32_t f=0;f<owned->function_count;++f) {
        const XrXirSourceDebugFunction *a=&debug->functions[f],*b=&owned->functions[f];
        CHECK(a->instruction_count==b->instruction_count && a->binding_count==b->binding_count);
        if (a->points && a->instruction_count) {
            CHECK(b->points && b->points!=a->points);
            CHECK(!memcmp(a->points,b->points,a->instruction_count*sizeof(*a->points)));
        } else CHECK(!b->points);
        if (a->binding_count) {
            CHECK(b->bindings && b->bindings!=a->bindings);
            CHECK(!memcmp(a->bindings,b->bindings,a->binding_count*sizeof(*a->bindings)));
            if (!b->points) ++unmapped;
            ++observed;
        } else CHECK(!b->bindings);
    }
    CHECK(observed>=128);
    if (mode==1) CHECK(unmapped && unmapped<observed);
    if (mode==2) CHECK(unmapped==observed);
    memset(rows,0,sizeof(rows));
    xr_xir_compile_source_result_free(&result);
    for (uint32_t f=0;f<owned->function_count;++f) {
        const XrXirSourceDebugFunction *row=&owned->functions[f];
        if (!row->binding_count) continue;
        CHECK(row->bindings[0].declaration);
        if (row->points) CHECK(row->points[0].environment<=row->binding_count);
    }
    xr_xir_compile_source_snapshot_free(copy);
    text_physical_zero();
}
/* Error is built in. A rethrow needs no nominal table, but its operand
 * still needs a proof even when the module has only primitive types. */
static void debug_snapshot_rethrow(const XrXirSourceRequest *request) {
    const char source[] = "fn relay(input:Error) throws(Error)->i64{throw input}\n";
    XrXirSourceResult result = {0};
    CHECK(text_check(request, NULL, source, sizeof(source) - 1, text_limits(), &result) == XR_XIR_OK);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(result.checked);
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(result.snapshot);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    XrXirFunction functions[8];
    CHECK(module && !module->types && module->function_count <= sizeof(functions) / sizeof(*functions));
    CHECK(debug && debug->function_count == module->function_count);
    uint32_t f = 0;
    while (f < debug->function_count && !debug->functions[f].throw_count) ++f;
    CHECK(f < debug->function_count && debug->functions[f].throw_count == 1);
    CHECK(module->functions[f].parameter_count == 1 && debug->functions[f].throw_sites[0].operand == 0);
    XrXirSourceSnapshot *copy = NULL;
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(result.snapshot);
    CHECK(xr_xir_compile_source_snapshot_copy_v2(context, view, result.checked->construction, &copy) == XR_XIR_OK);
    XrXirModule invalid = *module;
    memcpy(functions, module->functions, module->function_count * sizeof(*functions));
    invalid.functions = functions;
    const XrXirType wrong = XR_XIR_I64;
    functions[f].parameters = &wrong;
    CHECK(xr_xir_compile_source_snapshot_debug_copy(copy, debug, &invalid) == XR_XIR_BAD_STRUCTURE);
    CHECK(!xr_xir_compile_source_snapshot_debug(copy));
    CHECK(xr_xir_compile_source_snapshot_debug_copy(copy, debug, module) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    const XrXirSourceDebugView *owned = xr_xir_compile_source_snapshot_debug(copy);
    CHECK(owned && owned->functions[f].throw_count == 1 && owned->functions[f].throw_sites[0].operand == 0);
    xr_xir_compile_source_snapshot_free(copy);
    text_physical_zero();
}
static void debug_snapshot_cases(const XrXirSourceRequest *request) {
    debug_snapshot_rethrow(request);
    for (unsigned mode=0;mode<3;++mode) debug_snapshot_variant(request,mode);
}
