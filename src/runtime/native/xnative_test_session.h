/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_test_session.h - Private synchronous file test execution
 */
#ifndef XNATIVE_TEST_SESSION_H
#define XNATIVE_TEST_SESSION_H
#include "base/xdefs.h"
#include "xray_native_state.h"

typedef struct XrtNativeTestDeadline {
    XrtSynchronousStateRoot invoke;
    uint32_t milliseconds;
} XrtNativeTestDeadline;

/* Private output from the C emitter; callbacks use exact Unit signatures. */
typedef struct XrtNativeTestFile {
    const XrtSourceMap *sources;
    const XrtModuleLayoutSpec *state;
    XrtSynchronousStateRoot initializer;
    const XrtSynchronousStateRoot *actions;
    uint32_t action_count;
    uint32_t flags;
    /* Optional table of action_count entries, each bound to its own callback. */
    const XrtNativeTestDeadline *deadlines;
} XrtNativeTestFile;

typedef struct XrtTestSession XrtTestSession;
/* Bound only the active test root's timer. Its resume guard owns timeout
 * delivery, including any lexical cleanup and the guest call location. */
XR_FUNC int64_t xrt_test_action_deadline_delay(int64_t milliseconds, uint32_t source_id);
/* A verified safe point latches the current root's timeout or clock failure.
 * Its failure edge runs lexical cleanup before publishing the latched cause. */
XR_FUNC bool xrt_test_action_deadline_begin_unwind(uint32_t source_id);
/* Records the latched cause on exec. */
XR_FUNC XrtStatus xrt_test_action_deadline_fail(XrtExec *exec);

#endif // XNATIVE_TEST_SESSION_H
