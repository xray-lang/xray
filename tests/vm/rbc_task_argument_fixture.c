/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * rbc_task_argument_fixture.c - Source-backed task capture for VM fault injection.
 */
#include "../lir/lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "vm/register/xrbc_lir.h"

XrRbcProgram *rbc_task_argument_fixture(void) {
    SourceFixture source = source_fixture(
        "fn send(first: Sender<i64>, hi: i64, input: Receiver<i64>, second: Sender<i64>) {\n"
        "    _ = first.send(hi)\n"
        "    _ = second.send(input.recvOr(-1))\n"
        "}\n"
        "fn run() {\n"
        "    const (tx, rx) = Channel<i64>(0)\n"
        "    const (feed, input) = Channel<i64>(2)\n"
        "    _ = feed.send(-7000000000)\n"
        "    const job = go send(tx, 9000000000, input, tx)\n"
        "    assert(rx.recvOr(-2) == 9000000000)\n"
        "    assert(rx.recvOr(-2) == -7000000000)\n"
        "    await job\n"
        "    const (late, out) = Channel<i64>(2)\n"
        "    _ = feed.send(23)\n"
        "    const other = go send(late, 17, input, late)\n"
        "    await other\n"
        "    assert(out.recvOr(-3) == 17)\n"
        "    assert(out.recvOr(-4) == 23)\n"
        "}\nrun()\n");
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    OK(xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered, &failure));
    source_fixture_free(&source);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    return program;
}
