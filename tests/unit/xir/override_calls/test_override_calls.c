/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_override_calls.c - The check of calls that many overrides can answer
 *
 * KEY CONCEPT:
 *   A call through a base class can reach the method of every subclass, so a
 *   program with as many calls as subclasses has one link for each pair. The
 *   check may work on every link, and twice the program is four times the work.
 *   It must not look at the other links of a function for each of them, nor at
 *   every target again for each variable. Work is counted in polls of the
 *   request and in bytes allocated, since a walk that polls nothing allocates.
 *   A check that takes more than the bound in polls is cancelled there.
 */
#include "api/xsource_compile.h"
#include "base/xcompile_request.h"
#include "base/xmalloc.h"
#include "types/xcompile_memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)

typedef struct Work { size_t polls, most; uint64_t bytes; } Work;

static bool exhausted(const void *opaque) {
    Work *work = (Work *)opaque;
    return ++work->polls > work->most;
}

static XrXirStatus check(const char *program, Work *work) {
    XrCompileResources *resources = NULL;
    const XrCompileResourceLimits unlimited = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    CHECK(xr_compile_resources_new(&unlimited, &resources) == XR_COMPILE_RESOURCE_OK);
    const XrCompileRequestOptions options = {.cancel_poll = exhausted, .cancel_context = work};
    XrCompileRequestControl control = {0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_bind_request(session, &control) == XR_COMPILE_RESOURCE_OK);
    const XrXirCompileContext compile = {resources, xr_xir_compile_default_limits()};
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "override-calls", NULL};
    XrXirSourceRequest request = {session, NULL, &authority, &compile, NULL, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText source = {NULL, program, strlen(program)};
    XrXirSourceResult result = {0};
    XrXirSourceFailure failure = {0};
    const XrXirStatus status = xr_xir_compile_source_check_text(&request, &source, &result, NULL, &failure);
    if (status != XR_XIR_OK && status != XR_XIR_CANCELLED) {
        XrFrontendRoot root;
        if (xr_frontend_report_root(failure.report, 0, &root)) fprintf(stderr, "%s\n", root.message);
    }
    xr_xir_compile_source_failure_free(&failure);
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(session);
    XrCompileResourceStats stats = {0};
    CHECK(xr_compile_resources_stats(resources, &stats) == XR_COMPILE_RESOURCE_OK);
    work->bytes = stats.allocated_bytes;
    xr_compile_resources_release(resources);
    return status;
}

/* What stands for the number of the class or the call. */
#define NUMBER '@'

/* The base class, one override in each subclass, and the calls between HEAD and END. */
typedef struct Program {
    const char *name, *base, *override, *head, *call, *end;
} Program;

/* own: a variable for each call takes what it gives.
 * lent: a variable for each call is lent to it, and read at the end.
 * panic: a variable for each call is read when any later call panics.
 * returned: each call gives a function, which is called next. */
static const Program programs[] = {
    {"own",
        "    get() -> i64 { return this.n }\n",
        "    override get() -> i64 { return this.n + @ }\n",
        "var t = 0\n", "const s@: S = D@(1)\nt += s@.get()\n", "print(t)\n"},
    {"lent",
        "    add(to: ref i64) { to += this.n }\n",
        "    override add(to: ref i64) { to += @ }\n",
        "fn run(s: S) -> i64 {\n    var t = 0\n",
        "    var v@_ = @\n    defer { print(v@_) }\n    s.add(ref v@_)\n",
        "    return t\n}\nprint(run(D0(1)))\n"},
    {"panic",
        "    get(by: i64) -> i64 { return this.n }\n",
        "    override get(by: i64) -> i64 { return this.n + @ / by }\n",
        "fn run(s: S) -> i64 {\n    var t = 0\n",
        "    var v@_ = @\n    defer { print(v@_) }\n    t += s.get(2)\n    v@_ += t\n",
        "    return t\n}\nprint(run(D0(1)))\n"},
    {"returned",
        "    get() -> fn() -> i64 { return fn() -> i64 { return this.n } }\n",
        "    override get() -> fn() -> i64 { return fn() -> i64 { return this.n + @ } }\n",
        "var t = 0\n", "const s@: S = D@(1)\nconst f@_ = s@.get()\nt += f@_()\n", "print(t)\n"},
};

typedef struct Text { char *at, *end; } Text;

static void append(Text *text, const char *from, uint32_t number) {
    for (; *from; ++from) {
        CHECK(text->end - text->at > 16);
        if (*from == NUMBER) text->at += snprintf(text->at, 16, "%u", number);
        else *text->at++ = *from;
    }
    *text->at = 0;
}

static Work measure(const Program *program, uint32_t count, size_t most) {
    const size_t size = 4096 + (size_t)count * 512;
    char *source = xr_malloc(size);
    CHECK(source);
    Text text = {source, source + size};
    append(&text, "class S { n: i64\n    init(n: i64) { this.n = n }\n", 0);
    append(&text, program->base, 0);
    append(&text, "}\n", 0);
    for (uint32_t i = 0; i < count; ++i) {
        append(&text, "class D@ extends S {\n    init(n: i64) { super(n) }\n", i);
        append(&text, program->override, i);
        append(&text, "}\n", i);
    }
    append(&text, program->head, 0);
    for (uint32_t i = 0; i < count; ++i) append(&text, program->call, i);
    append(&text, program->end, 0);
    Work work = {0, most, 0};
    const XrXirStatus status = check(source, &work);
    if (status != XR_XIR_OK)
        fprintf(stderr, "%s, %u times: status %u after %zu polls of %zu\n", program->name, count,
            (unsigned)status, work.polls, most);
    CHECK(status == XR_XIR_OK);
    xr_free(source);
    return work;
}

/* Up to this size twice the program is less than three times the work, and tables
 * that grow can add to the bytes. A check that compares all targets with one another
 * for each call passes that bound here already. */
#define MOST_CALLS 160
/* The complete verification of a paranoid build adds a little to each round. */
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
#define POLL_GROWTH 4
#else
#define POLL_GROWTH 3
#endif
#define BYTE_GROWTH 4

static void grow(const Program *program) {
    Work half = {0};
    for (uint32_t count = 40; count <= MOST_CALLS; count *= 2) {
        const Work work = measure(program, count, half.polls ? POLL_GROWTH * half.polls : SIZE_MAX);
        printf("%s, %u times: %zu polls, %llu bytes\n", program->name, count, work.polls,
            (unsigned long long)work.bytes);
        CHECK(!half.bytes || work.bytes <= BYTE_GROWTH * half.bytes);
        half = work;
    }
}

int main(void) {
    for (size_t p = 0; p < sizeof(programs) / sizeof(*programs); ++p) grow(&programs[p]);
    return 0;
}
