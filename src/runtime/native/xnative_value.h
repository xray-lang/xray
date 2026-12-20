/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value.h - One execution owner for stable managed values
 *
 * KEY CONCEPT:
 *   The outer caller owns this control object throughout the execution. Guest owners live
 *   only in managed frames or actual State bindings, never a guest-count table.
 */
#ifndef XNATIVE_VALUE_H
#define XNATIVE_VALUE_H
#include "base/xdefs.h"
#include "base/xio_policy.h"
#include "shared/xr_value_status.h"

typedef struct XrtValueRoot {
    uint64_t byte_limit; /* Zero selects the ordinary unbounded policy. */
    struct XrtNativeValues *managed;
    /* The entry's root, for an activation inside its execution, which bills the
     * same owner and reads the same fixed descriptors. NULL for the entry. */
    struct XrtValueRoot *execution;
    bool draining;
    bool track_live_values; /* Policy fixed before an execution begins preparing its owner. */
    bool implicit; /* The local embedded convenience wrapper cannot own pending host handles. */
    int64_t worker_execution_id; /* Set by the scheduler when preparing a register worker. */
} XrtValueRoot;
struct XrtManagedRoot;
struct XrOsFileMetadataOwner;
/* frames: the chain values are made in, when not the root's own. metadata:
 * the slot this thread's host queries hold their handle in, when not the
 * root's own. Each runner of an execution other than its entry thread has
 * both, so that runners never share them. */
typedef struct XrtValueBinding {
    XrtValueRoot *root;
    size_t sources;
    struct XrtManagedRoot **frames;
    struct XrOsFileMetadataOwner *metadata;
} XrtValueBinding;
typedef XrOsIoStatus (*XrtMetadataCloser)(struct XrOsFileMetadataOwner *);
struct XrOsEnvironmentSnapshot;
typedef XrOsIoStatus (*XrtEnvironmentSnapshotCloser)(struct XrOsEnvironmentSnapshot *);

/* One synchronous thread binding is restored on every normal or failed exit. */
XR_FUNC XrtValueBinding xrt_value_root_bind(XrtValueBinding);
/* Use the active task's owned frame chain while borrowing the same caches. */
XR_FUNC struct XrtManagedRoot **xrt_value_frame_root_bind(struct XrtManagedRoot **frames);
/* The calling thread's frame-chain binding. A runner that rebinds it around
 * every task step keeps this address, which lasts as long as the thread. */
XR_FUNC struct XrtManagedRoot ***xrt_value_frame_root_slot(void);
XR_FUNC XrtValueRoot *xrt_value_root_active(void);
XR_FUNC XrtValueRoot *xrt_value_root_current(uint32_t source_id);
/* An OS close failure keeps this Root alive for close-only retirement. */
XR_FUNC XrOsIoStatus xrt_value_root_drain(XrtValueRoot *);
XR_FUNC bool xrt_native_values_prepared(const XrtValueRoot *);
static inline bool xrt_value_root_storage_empty(const XrtValueRoot *root) {
    return root && !root->draining;
}
static inline bool xrt_value_root_empty(const XrtValueRoot *root) {
    return xrt_value_root_storage_empty(root) && !root->managed;
}
#endif // XNATIVE_VALUE_H
