/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_clock.c - Fatal clock failures in native and bytecode roots
 *
 * KEY CONCEPT:
 *   Only physical OS readings are replaced. The production runtime boundary,
 *   Source lowering and VM execution report the actual failures.
 */
#include "../lir/lir_source_fixture.h"
#include "../vm/vm_death.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_c.h"
#include "lir/xlir_inline.h"
#include "lir/xlir_sccp.h"
#include "vm/register/xrbc_lir.h"
#include "shared/xr_time_offset.h"
#define xr_time_realtime_ns observed_realtime
#define xr_time_process_cpu_ns observed_cpu
#define xr_time_monotonic_ns observed_monotonic
#define xr_time_utc_offset_at observed_offset
XR_FUNC uint64_t observed_realtime(void);
XR_FUNC uint64_t observed_cpu(void);
XR_FUNC uint64_t observed_monotonic(void);
XR_FUNC bool observed_offset(int64_t seconds, int64_t *minutes);
#include "runtime/native/xnative_execution.c"
#undef xr_time_realtime_ns
#undef xr_time_process_cpu_ns
#undef xr_time_monotonic_ns
#undef xr_time_utc_offset_at

static uint64_t readings[3] = {1000000, 0, 2000000};
XR_FUNC uint64_t observed_realtime(void) { return readings[0]; }
XR_FUNC uint64_t observed_cpu(void) { return readings[1]; }
XR_FUNC uint64_t observed_monotonic(void) { return readings[2]; }
static int64_t last_seconds;
static bool expect_range;
XR_FUNC bool observed_offset(int64_t seconds, int64_t *minutes) {
    if (expect_range) CHECK(seconds == INT64_MAX);
    last_seconds = seconds;
    return xr_time_utc_offset_at(seconds, minutes);
}
static const XrtSourceLocation points[] = {
    {"clock.xr", 8, 7, 9, 7, 12}, {"outer.xr", 8, 8, 2, 8, 4}};
const XrtSourceMap xrt_standalone_source_map = {points, 2, NULL, 0};

typedef struct ClockCall { uint32_t kind, source; bool after; int64_t result, seconds; } ClockCall;
static void invoke(void *opaque) {
    ClockCall *call = opaque;
    int64_t result;
    switch (call->kind) {
    case 1: result = xrt_clock_realtime_nanos(call->source); break;
    case 2: result = xrt_clock_process_cpu_nanos(call->source); break;
    case 4: result = xrt_clock_utc_offset_at(call->seconds, call->source); break;
    default: result = xrt_clock_monotonic_nanos(call->source); break;
    }
    call->result = result;
    call->after = true;
}
static void callback(void) { fputs("EXIT_CALLBACK\n", stderr); }

static void embedded(void) {
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(points, 2, &owner) == XRT_LOCATION_OK);
    for (uint32_t kind=1; kind<=3; ++kind) {
        ClockCall call = {.kind=kind, .source=1};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(owner, &failure, invoke, &call) == XRT_EXECUTION_COMPLETED);
        CHECK(call.after && call.result == (int64_t)readings[kind-1]);
        for (uint32_t attack=0; attack<2; ++attack) {
            if (kind == 2 && !attack) continue; // CPU zero is a real successful reading.
            uint64_t saved = readings[kind-1];
            readings[kind-1] = attack ? UINT64_MAX : 0;
            call.after = false;
            const char *clock = kind == 1 ? "realtime" : kind == 2 ? "process-cpu" : "monotonic";
            char expected[128];
            int length = snprintf(expected, sizeof(expected), "xray: host clock %s %s at clock.xr:7:9-7:12\n",
                clock, attack ? "out of range" : "read failed");
            CHECK(length > 0 && (size_t)length < sizeof(expected));
            VM_FATAL(xrt_run_embedded(owner, &failure, invoke, &call), expected);
            readings[kind-1] = saved;
            CHECK(xrt_run_embedded(owner, &failure, invoke, &call) == XRT_EXECUTION_COMPLETED);
            CHECK(call.after);
        }
    }
    xrt_locations_release(owner);
}
static void embedded_offset(void) {
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(points, 2, &owner) == XRT_LOCATION_OK);
    const int64_t timestamps[] = {0, 1700000000, 1719792000};
    for (size_t i=0; i<sizeof(timestamps)/sizeof(*timestamps); ++i) {
        int64_t expected = INT64_MIN;
        CHECK(xr_time_utc_offset_at(timestamps[i], &expected));
        ClockCall call = {.kind=4, .source=1, .result=INT64_MIN, .seconds=timestamps[i]};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(owner, &failure, invoke, &call) == XRT_EXECUTION_COMPLETED);
        CHECK(call.after && call.result == expected && last_seconds == timestamps[i]);
    }
    int64_t untouched = 91;
    CHECK(!xr_time_utc_offset_at(INT64_MAX, &untouched) && untouched == 91);
    ClockCall call = {.kind=4, .source=1, .result=91, .seconds=INT64_MAX};
    XrtExecutionFailure failure = {0};
    expect_range = true;
    VM_FATAL(xrt_run_embedded(owner, &failure, invoke, &call),
        "xray: host clock utc-offset out of range at clock.xr:7:9-7:12\n");
    expect_range = false;
    call.seconds = 1700000000;
    CHECK(xrt_run_embedded(owner, &failure, invoke, &call) == XRT_EXECUTION_COMPLETED && call.after);
    xrt_locations_release(owner);
}
static void nested_root(void *opaque) {
    XrtLocationOwner *outer = opaque, *inner = NULL;
    CHECK(xrt_locations_create(points, 1, &inner) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    ClockCall call = {.kind=3, .source=1};
    readings[2] = 0;
    CHECK(xrt_locations_count(outer) == 2);
    (void)xrt_run_embedded(inner, &failure, invoke, &call);
    exit(2);
}
static void nested(void) {
    XrtLocationOwner *owner = NULL;
    XrtExecutionFailure failure = {0};
    CHECK(xrt_locations_create(points, 2, &owner) == XRT_LOCATION_OK);
    VM_FATAL(xrt_run_embedded(owner, &failure, nested_root, owner),
        "xray: host clock monotonic read failed at clock.xr:7:9-7:12\n");
    ClockCall call = {.kind=3, .source=2};
    CHECK(xrt_run_embedded(owner, &failure, invoke, &call) == XRT_EXECUTION_COMPLETED);
    CHECK(call.after && call.result == 2000000);
    xrt_locations_release(owner);
}
#define OFFSET_FAILURE "xray: host clock utc-offset out of range at <embedded stdlib>/time/time.xr:45:5-45:5\n"
static void source_failure(bool offset) {
    SourceFixture source = source_fixture(offset ?
        "import time\nprint(time.localOffsetAt(9223372036854775807))\nprint(99)\n" :
        "import time\nprint(time.nanos())\nprint(99)\n");
    XrLirLowered lir = {0};
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    OK(xr_lir_lower_program_checked(&request, &lir, NULL));
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(lir.module, lir.entry, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    source_fixture_free(&source); xr_lir_lowered_free(&lir);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    if (!offset) readings[2] = 0;
    expect_range = offset;
    VM_FATAL_ARG(xr_rbc_execution_run(execution), offset ? OFFSET_FAILURE :
        "xray: host clock monotonic read failed at <embedded stdlib>/time/time.xr:40:5-40:5\n",
        offset ? "offset" : "nanos");
    expect_range = false;
    xr_rbc_execution_free(&execution);
    xr_rbc_program_destroy(program);
    readings[2] = 2000000;
}
static void emit_offset_range(const char *path, unsigned mode) {
    SourceFixture source=source_fixture("import time\nfn invalid(){\n"
        "time.localOffsetAt(9223372036854775807)\nprint(99)\n}\ninvalid()\n");
    XrLirLowered lir={0};XrLirLowerRequest request={source.closed,source.source.snapshot,false, false};
    OK(xr_lir_lower_program_checked(&request,&lir,NULL));source_fixture_free(&source);
    unsigned passes=mode==0?0:mode==3?4:1;
    for(unsigned p=0;p<passes;++p) {
        XrLirModule *next=NULL;uint32_t ordinal=lir.entry.id-1;
        bool inlining=mode==2 || (mode==3 && (p==1 || p==2));
        OK(inlining?xr_lir_inline(lir.module,&next):xr_lir_sccp(lir.module,&next));
        xr_lir_lowered_free(&lir);lir.module=next;OK(xr_lir_function_at(next,ordinal,&lir.entry));
    }
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrLirCRequest emit={lir.module,lir.entry,resources,"offset-range.c",NULL};XrLirCOutput output={0};
    CHECK(xr_lir_emit_c(&emit,&output,NULL)==XR_LIR_C_OK && output.bytes && output.length);
    XrRbcProgram *program=NULL;CHECK(xr_rbc_compile(lir.module,lir.entry,&program,NULL)==XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lir);xr_compile_resources_release(resources);
    XrRbcExecution *execution=NULL;CHECK(xr_rbc_program_prepare(program,NULL,0,&execution)==XR_RBC_OK);
    char argument[2] = {(char)('0' + mode), 0};
    expect_range = true;
    VM_FATAL_ARG(xr_rbc_execution_run(execution), OFFSET_FAILURE, argument);
    expect_range = false;
    xr_rbc_execution_free(&execution);
    xr_rbc_program_destroy(program);
    CHECK(path);
    FILE *file=NULL;
#if defined(XR_OS_WINDOWS)
    CHECK(!fopen_s(&file,path,"wb"));
#else
    file=fopen(path,"wb");
#endif
    CHECK(file && fwrite(output.bytes,1,output.length,file)==output.length && !fclose(file));
    xr_lir_c_output_free(&output);
}
int main(int argc, char **argv) {
#if defined(XR_OS_WINDOWS)
    (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (vm_death_child(argc, argv)) {
        VM_REPLAY(embedded());
        VM_REPLAY(embedded_offset());
        VM_REPLAY(nested());
        VM_REPLAY(source_failure(!strcmp(vm_death_argument, "offset")));
        VM_REPLAY(emit_offset_range(NULL, (unsigned)(vm_death_argument[0]-'0')));
        return 2;
    }
    if (argc==4 && !strcmp(argv[1],"emit-offset") && strlen(argv[3])==1 && argv[3][0]>='0' && argv[3][0]<='3') {
        emit_offset_range(argv[2],(unsigned)(argv[3][0]-'0'));return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "offset")) {
        embedded_offset();
        source_failure(true);
        puts("UTC offset exact timestamps and fatal out-of-range diagnostics passed");
        return 0;
    }
    if (argc > 1) {
        ClockCall call = {.kind=3, .source=!strcmp(argv[1], "unknown") ? 0 : 1};
        readings[2] = !strcmp(argv[1], "range") ? UINT64_MAX : 0;
        if (!strcmp(argv[1], "bad-source")) call.source = 3;
        if (!strncmp(argv[1], "offset-", 7)) {
            call.kind = 4; call.seconds = INT64_MAX;
            call.source = !strcmp(argv[1], "offset-unknown") ? 0 :
                !strcmp(argv[1], "offset-bad-source") ? 3 : 1;
        }
        CHECK(atexit(callback) == 0);
        xrt_run_standalone(&xrt_standalone_source_map, invoke, &call, 0, xrt_task_runtime());
        fputs("AFTER_CALL\n", stderr); return 77;
    }
    embedded();
    nested();
    source_failure(false);
    puts("Embedded, nested and bytecode clock diagnostics passed");
    return 0;
}
