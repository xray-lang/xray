/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_lower_allocations.c - Observe lowering workspace and failure owners
 */
#include "lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_verify.h"
#include "base/xchecks.h"
#include <string.h>

static void *allocations[512];
static size_t attempts, outstanding, fail_at = SIZE_MAX;

static void *observed_allocate(size_t bytes) {
    if (attempts++ == fail_at)
        return NULL;
    void *memory = xr_malloc(bytes);
    CHECK(memory);
    size_t i = 0;
    while (i < 512 && allocations[i])
        ++i;
    CHECK(i < 512);
    allocations[i] = memory;
    ++outstanding;
    return memory;
}
static void observed_free(void *memory) {
    if (!memory)
        return;
    size_t i = 0;
    while (i < 512 && allocations[i] != memory)
        ++i;
    CHECK(i < 512 && outstanding);
    allocations[i] = NULL;
    --outstanding;
    xr_free(memory);
}

/* Source and SSA-core allocations retain their own independent owners. This
 * observer injects every workspace allocation in the actual source adapter. */
#undef xr_malloc
#undef xr_free
#define xr_malloc(n) observed_allocate(n)
#define xr_free(p) observed_free(p)
#include "lir/xlir_lower.c"

static XrLirStatus run(const SourceFixture *fixture) {
    XrLirLowerRequest request = {fixture->closed, fixture->source.snapshot, false, false};
    XrLirLowered output = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_checked(&request, &output, &failure);
    if (status == XR_LIR_OK) {
        CHECK(output.module && output.entry.id);
        OK(xr_lir_verify(output.module, NULL));
    } else {
        CHECK(!output.module && !output.entry.id);
        CHECK(failure.diagnostic.status == status && failure.diagnostic.message[0]);
        if (status == XR_LIR_UNSUPPORTED) {
            CHECK(strstr(failure.diagnostic.message, "ARRAY_NEW is not supported"));
            CHECK(failure.owned_path && failure.diagnostic.source.path == failure.owned_path);
        }
    }
    xr_lir_lowered_free(&output);
    xr_lir_lower_failure_free(&failure);
    CHECK(outstanding == 0);
    return status;
}

static size_t check_allocation_failures(const char *source) {
    SourceFixture fixture = source_fixture(source);
    attempts = 0;
    OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 30);
    for (size_t i = 0; i < total; ++i) {
        attempts = 0;
        fail_at = i;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX;
    attempts = 0;
    OK(run(&fixture));
    source_fixture_free(&fixture);

    return total;
}

int main(void) {
    size_t total = check_allocation_failures("fn add(n:i64)->i64{var i=0\nvar sum=0\nwhile(i<n){"
        "sum=sum+(i<2 ? i : i+1)\ni=i+1}\nreturn sum}\nprint(add(5))\n");
    total += check_allocation_failures("fn child()->i64{return 7}\nfn run(){"
        "scope{for(i in 0..2){go child()}};const jobs=[go child()];const t=jobs[0];"
        "print(await t);print(await t)}\nrun()\n");

    SourceFixture fixture = source_fixture("fn answer()->i64{return len(\"unsupported\")}\nprint(answer())\n");
    OK(run(&fixture));
    source_fixture_free(&fixture);

    total += check_allocation_failures("const[a,b]=[true,false]\nprint(a)\n");

    /* Keep ARRAY_NEW as the failure site. A module slot of this type would
     * instead fail during slot admission, before the array is lowered. */
    fixture = source_fixture("fn child()->bool{return true}\nfn run(){const jobs=[go child()]\n"
        "print(len(jobs))}\nrun()\n");
    attempts = 0;
    CHECK(run(&fixture) == XR_LIR_UNSUPPORTED);
    size_t rejected_attempts = attempts;
    CHECK(rejected_attempts > 0);
    fail_at = rejected_attempts - 1;
    attempts = 0;
    CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    fail_at = SIZE_MAX;
    attempts = 0;
    CHECK(run(&fixture) == XR_LIR_UNSUPPORTED);
    CHECK(attempts == rejected_attempts);
    source_fixture_free(&fixture);
    printf("all %zu lowering workspace allocations and failed diagnostic ownership passed\n",
           total);
    return 0;
}
