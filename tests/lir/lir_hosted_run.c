/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_hosted_run.c - Foreign process entry for a generated hosted program
 */
#include "lir_host_loop_fixture.h"

extern int64_t xray_lir_entry_hosted(const XrtHostLoop *, XrtSynchronousRoot, void *);

int main(void) {
    LirHostLoopFixture host = {0};
    const XrtHostLoop loop = host_loop_fixture(&host);
    return xray_lir_entry_hosted(&loop, host_loop_run, &host) == 0 ? 0 : 2;
}
