/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_appkit_loop.h - AppKit alternative to the headless hosted fixture
 */
#ifndef LIR_APPKIT_LOOP_H
#define LIR_APPKIT_LOOP_H

#include "base/xdefs.h"
#include "xray_native_runtime.h"

typedef struct LirHostLoopFixture {
    void *observer;
} LirHostLoopFixture;

XR_FUNC XrtHostLoop host_loop_fixture(LirHostLoopFixture *);
XR_FUNC void host_loop_run(void *fixture_context);
XR_FUNC void host_loop_destroy(LirHostLoopFixture *);

#endif // LIR_APPKIT_LOOP_H
