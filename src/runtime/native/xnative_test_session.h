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

/* Private output from the C emitter; callbacks use exact Unit signatures. */
typedef struct XrtNativeTestFile {
    const XrtSourceMap *sources;
    const XrtModuleLayoutSpec *state;
    XrtSynchronousStateRoot initializer;
    const XrtSynchronousStateRoot *actions;
    uint32_t action_count;
    uint32_t flags;
} XrtNativeTestFile;

typedef struct XrtTestSession XrtTestSession;
/* The generated timed entry binds its budget to the exact action callback. */
XR_FUNC XrtManagedStatus xrt_test_session_create_native_with_deadline(const XrtNativeTestFile *,
    uint32_t action, XrtSynchronousStateRoot, uint32_t milliseconds, XrtTestSession **);
/* A verified safe point latches the current root's timeout or clock failure.
 * Its failure edge runs lexical cleanup before publishing the latched cause. */
XR_FUNC bool xrt_test_action_deadline_begin_unwind(uint32_t source_id);
XR_FUNC XR_NORET void xrt_test_action_deadline_raise(void);

#endif // XNATIVE_TEST_SESSION_H
