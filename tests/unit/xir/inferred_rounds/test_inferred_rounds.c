/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_inferred_rounds.c - The rounds that infer function types come to an end
 *
 * KEY CONCEPT:
 *   A closure can call the variable that it is written to. The compiler infers
 *   the type of both in rounds. The same program with the type of the variable
 *   written out needs hardly any, so its work bounds the work of the inference.
 *   Work is counted in polls of the request, and a check that takes more than
 *   the bound is cancelled there. No clock takes part.
 */
#include "api/xsource_compile.h"
#include "base/xcompile_request.h"
#include "base/xmalloc.h"
#include "types/xcompile_memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)

typedef struct Work { size_t polls, most; } Work;

static bool exhausted(const void *opaque) {
    Work *work = (Work *)opaque;
    return ++work->polls > work->most;
}

static XrXirStatus check(const char *program, Work *work) {
    XrCompileResources *resources = NULL;
    const XrCompileResourceLimits unlimited = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    CHECK(xr_compile_resources_new(&unlimited, &resources) == XR_COMPILE_RESOURCE_OK);
    const XrCompileRequestOptions options = {.cancel_poll = exhausted, .cancel_context = work};
    XrCompileRequestControl control = {0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_bind_request(session, &control) == XR_COMPILE_RESOURCE_OK);
    const XrXirCompileContext compile = {resources, xr_xir_compile_default_limits()};
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "inferred-rounds", NULL};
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
    xr_compile_resources_release(resources);
    return status;
}

/* What stands for the type of the variables, written out or left to infer. */
#define TYPE "@"

/* The program with every TYPE written out or left away. BODY is repeated COPIES
 * times and closed by END. */
static char *spell(const char *head, const char *body, uint32_t copies, const char *end, bool declared) {
    const char *type = declared ? ": fn()" : "";
    const size_t size = (strlen(head) + strlen(body) * copies + strlen(end)) * (strlen(": fn()") + 1) + 1;
    char *text = xr_malloc(size), *to = text;
    CHECK(text);
    for (uint32_t part = 0; part < copies + 2; ++part)
        for (const char *from = !part ? head : part <= copies ? body : end; *from; ++from) {
            if (*from != *TYPE) { *to++ = *from; continue; }
            memcpy(to, type, strlen(type));
            to += strlen(type);
        }
    *to = 0;
    return text;
}

typedef struct Program { const char *name, *head, *body, *end; } Program;

static const char stored[] =
    "var kept: Array<fn()> = []\n"
    "var last: fn()? = null\n"
    "fn leaf() {}\n";

static const Program programs[] = {
    {"a closure calls the variable it is written to", "fn probe() {\n    var a@ = leaf\n",
        "    a = fn() { a() }\n", "    kept.push(a)\n}\nprobe()\n"},
    {"the variable goes to a nullable one", "fn probe() {\n    var a@ = leaf\n",
        "    a = fn() { a() }\n", "    last = a\n}\nprobe()\n"},
    {"two closures call the variables of each other", "fn probe() {\n    var a@ = leaf\n    var b@ = leaf\n",
        "    a = fn() { b() }\n    b = fn() { a() }\n", "    kept.push(a)\n    kept.push(b)\n}\nprobe()\n"},
    {"another closure of the variable writes a module variable", "fn probe() {\n    var a@ = leaf\n",
        "    a = fn() { last = leaf }\n    a = fn() { a() }\n", "    kept.push(a)\n}\nprobe()\n"},
};

static size_t measure(const Program *program, uint32_t copies, bool declared, size_t most) {
    char head[512];
    CHECK(snprintf(head, sizeof(head), "%s%s", stored, program->head) < (int)sizeof(head));
    char *text = spell(head, program->body, copies, program->end, declared);
    Work work = {0, most};
    const XrXirStatus status = check(text, &work);
    if (status != XR_XIR_OK)
        fprintf(stderr, "%s, %u times%s: status %u after %zu polls of %zu\n", program->name, copies,
            declared ? ", declared" : "", (unsigned)status, work.polls, most);
    CHECK(status == XR_XIR_OK);
    xr_free(text);
    return work.polls;
}

int main(void) {
    for (size_t p = 0; p < sizeof(programs) / sizeof(*programs); ++p)
        for (uint32_t copies = 1; copies <= 64; copies *= 8) {
            const size_t declared = measure(&programs[p], copies, true, SIZE_MAX);
            const size_t inferred = measure(&programs[p], copies, false, 2 * declared);
            printf("%s, %u times: %zu polls, declared %zu\n", programs[p].name, copies, inferred, declared);
        }
    return 0;
}
