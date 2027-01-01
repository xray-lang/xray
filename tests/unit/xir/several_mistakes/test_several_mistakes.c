/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_several_mistakes.c - A check that goes on after a mistake can still end early
 *
 * KEY CONCEPT:
 *   A program with mistakes is read several times. When memory runs out or the
 *   caller cancels in a later reading, the answer is that and not the mistakes
 *   that are known so far.
 */
#include "../../fault_points.h"
#include "api/xsource_compile.h"
#include "types/xcompile_memory.h"
#include "base/xcompile_request.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
#include "../xir_sdk_resource_test.h"

typedef struct Cancel { size_t polls, after; } Cancel;

static bool cancelled(const void *opaque) {
    Cancel *cancel = (Cancel *)opaque;
    return ++cancel->polls >= cancel->after;
}

/* A type nobody declares, a wrong result, a borrow that only the checker
 * sees and a constant that changes. */
static const char program[] =
    "struct Point { x: Missing }\n"
    "fn text() -> i64 { return \"one\" }\n"
    "fn view() -> i64 {\n"
    "    var numbers = [1, 2, 3]\n"
    "    const first: Slice<i64> = numbers[0:2]\n"
    "    numbers = [5]\n"
    "    return first[0]\n"
    "}\n"
    "fn fixed() -> i64 {\n"
    "    const n = 1\n"
    "    n = 2\n"
    "    return n\n"
    "}\n"
    "print(text() + view() + fixed())\n";
static const struct { uint32_t line; const char *code; } mistakes[] = {
    {1, "E0351"}, {2, "E0352"}, {6, "E0382"}, {11, "E0353"},
};
enum { MISTAKES = sizeof(mistakes) / sizeof(*mistakes) };

static XrXirStatus check(XrCompileResources *resources, XrCompileRequestControl *control, XrXirSourceFailure *failure) {
    const XrXirCompileContext compile = {resources, xr_xir_compile_default_limits()};
    XrCompilerSession *session = NULL;
    XrCompileResourceStatus resource = xr_compile_session_new(resources, &session);
    if (resource == XR_COMPILE_RESOURCE_OK && control)
        resource = xr_compile_session_bind_request(session, control);
    if (resource != XR_COMPILE_RESOURCE_OK) {
        xr_compile_session_free(session);
        return xir_compile_resource_status(resource);
    }
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "several-mistakes", NULL};
    XrXirSourceRequest request = {session, NULL, &authority, &compile, NULL, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    /* The reports keep what they quote after the text is gone. */
    char *text = xr_malloc(sizeof(program));
    CHECK(text);
    memcpy(text, program, sizeof(program));
    XrXirSourceText source = {NULL, text, sizeof(program) - 1};
    XrXirSourceResult result = {0};
    XrXirStatus status = xr_xir_compile_source_check_text(&request, &source, &result, NULL, failure);
    CHECK(!result.checked && !result.snapshot);
    memset(text, 0xa5, sizeof(program));
    xr_free(text);
    xr_compile_session_free(session);
    return status;
}

static bool nothing_left(XrCompileResources *resources, uint64_t held) {
    return sdk_stats(resources).held_bytes == held;
}

int main(void) {
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    const uint64_t held = sdk_stats(resources).held_bytes;
    XrXirSourceFailure failure = {0};
    const size_t before = runtime_attempts;
    CHECK(check(resources, NULL, &failure) == XR_XIR_BAD_TYPE);
    const size_t sites = runtime_attempts - before;
    XrFrontendReportInfo info;
    CHECK(xr_frontend_report_info(failure.report, &info) && info.roots == MISTAKES);
    for (uint32_t i = 0; i < MISTAKES; ++i) {
        XrFrontendRoot root;
        CHECK(xr_frontend_report_root(failure.report, i, &root));
        CHECK(root.primary.line == (int32_t)mistakes[i].line && !strncmp(root.message, mistakes[i].code, 5));
        /* Only the constant that changes has one certain remedy. */
        CHECK(!root.fix == (i + 1 < MISTAKES));
        if (!root.fix) continue;
        CHECK(!strcmp(root.fix->title, "Declare `n` with `var`") && !strcmp(root.fix->text, "var"));
        CHECK(root.fix->location.utf16_line == 9 && root.fix->location.utf16_column == 4);
        CHECK(root.fix->location.utf16_end_line == 9 && root.fix->location.utf16_end_column == 9);
    }
    xr_xir_compile_source_failure_free(&failure);
    CHECK(sites > 0 && nothing_left(resources, held));

    const size_t live = runtime_live;
    for (size_t point = 0; point < sites; point = fault_point_next(point, sites)) {
        runtime_fail_at = runtime_attempts + point;
        const XrXirStatus status = check(resources, NULL, &failure);
        runtime_fail_at = SIZE_MAX;
        if (status != XR_XIR_OUT_OF_MEMORY)
            fprintf(stderr, "allocation %zu of %zu failed, but the status is %u\n", point, sites, (unsigned)status);
        CHECK(status == XR_XIR_OUT_OF_MEMORY);
        xr_xir_compile_source_failure_free(&failure);
        CHECK(runtime_live == live && nothing_left(resources, held));
    }

    Cancel cancel = {0, SIZE_MAX};
    const XrCompileRequestOptions options = {.cancel_poll = cancelled, .cancel_context = &cancel};
    XrCompileRequestControl control = {0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    CHECK(check(resources, &control, &failure) == XR_XIR_BAD_TYPE);
    xr_xir_compile_source_failure_free(&failure);
    const size_t polls = cancel.polls;
    CHECK(polls > 0);
    for (size_t point = 1; point <= polls; point = fault_point_next(point, polls + 1)) {
        cancel = (Cancel){0, point};
        control = (XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        const XrXirStatus status = check(resources, &control, &failure);
        if (status != XR_XIR_CANCELLED)
            fprintf(stderr, "poll %zu of %zu cancelled, but the status is %u\n", point, polls, (unsigned)status);
        CHECK(status == XR_XIR_CANCELLED);
        xr_xir_compile_source_failure_free(&failure);
        CHECK(runtime_live == live && nothing_left(resources, held));
    }
    xr_compile_resources_release(resources);
    CHECK(!runtime_live && !runtime_bytes);
    printf("%d mistakes reported; %zu failed allocations and %zu cancelled polls answered as such\n", (int)MISTAKES, sites, polls);
    return 0;
}
