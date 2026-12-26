/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_place.h - Short ownership transactions over stable real owner fields
 *
 * KEY CONCEPT:
 *   A place borrows storage, not a reference or mutation capability. Every
 *   possible rejection precedes publication; retirement runs while every
 *   guarded external domain still rejects reentrant ownership changes. Frame
 *   slots need no guard: retirement callbacks never reenter their Root.
 */
#ifndef XRAY_NATIVE_PLACE_H
#define XRAY_NATIVE_PLACE_H
#include "xray_native_managed_root.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum XrtPlaceAction {
    XRT_PLACE_BORROW, XRT_PLACE_COPY_FROM, XRT_PLACE_MOVE_FROM, XRT_PLACE_REPLACE
} XrtPlaceAction;
typedef enum XrtPlaceNull {
    XRT_PLACE_NONNULL, XRT_PLACE_NULLABLE
} XrtPlaceNull;
/* This descriptor, its owner field, busy domain and guard context remain stable
 * through the synchronous call. Exactly one busy domain protects each field;
 * related fields may share it. At most one of busy and cell_domain is present.
 * A Cell uses its actual Header guard across all instances; other control
 * objects use their one executor's bool. Neither grants mutation authority.
 * With neither, the field is frozen: it is never replaced while the descriptor
 * can exist, so any thread may borrow or copy it and nothing may move or
 * replace it.
 * Preflight is mandatory and consumes the receiver's readiness/mutability facts.
 * Its domain is already busy; that fact is not a reason to reject this call.
 * It must not allocate, exit nonlocally, mutate any place/descriptor/domain, or retire
 * these borrowed handles. It returns normally before any owner publication.
 * LEFT, unless NULL, runs with the same context when a busy domain is free
 * again, and may use every place then. */
typedef struct XrtExternalOwner {
    XrtManagedHeader **owner;
    bool *busy;
    XrtManagedStatus (*preflight)(void *, XrtPlaceAction);
    void *context;
    XrtManagedHeader *cell_domain;
    void (*left)(void *);
} XrtExternalOwner;
/* A lexical borrower can copy this immutable authority across turns of one
 * task. The caller retains its frame until the borrower returns or unwinds. */
typedef struct XrtScopedFrameSlot {
    XrtManagedHeader **owner;
    bool *busy;
    XrtManagedRoot *root;
    XrtManagedRoot *(*current)(void);
} XrtScopedFrameSlot;
typedef struct XrtPlace {
    XrtManagedFrame *frame;
    size_t slot;
    const XrtExternalOwner *external;
    XrtPlaceNull nulls;
} XrtPlace;

static inline XrtManagedStatus xrt_field_place_ready(void *context, XrtPlaceAction action) {
    (void)context; (void)action;
    return XRT_MANAGED_OK;
}
/* The owner in a field that the checker lets nothing else reach until the call
 * returns. The descriptor lives as long as the block that names it. */
#define XRT_FIELD_PLACE(field) ((XrtPlace){.external = &(XrtExternalOwner){ \
    .owner = (XrtManagedHeader **)(void *)(field), .busy = &(bool){false}, .preflight = xrt_field_place_ready}, \
    .nulls = XRT_PLACE_NONNULL})

/* Select exactly one of frame or external. NONNULL rejects an empty source;
 * NULLABLE explicitly admits NULL as a typed value. An empty destination can
 * receive its first owner, but a NULL value requires a NULLABLE destination.
 * External guards also distinguish an initialized NULL from an unreadable field.
 * No Root infrastructure object may itself be stored as a payload owner here. */
XRAY_API XrtManagedStatus xrt_place_borrow(XrtPlace, const XrtManagedHeader **);
/* A borrowed non-null formal remains live for this call. The destination
 * may already own the same value. Failure leaves that owner untouched. */
XRAY_API XrtManagedStatus xrt_place_copy_borrowed(XrtPlace destination, const XrtManagedHeader *borrowed);
/* The callback publishes only non-owning payload bytes after all incoming owner
 * fields are installed and before any replaced owner is retired. It must return
 * normally, allocate nothing, perform no Root/Place operation and never write
 * owner fields, descriptors or busy domains. Its borrowed context and prepared
 * byte snapshots stay live throughout this synchronous call. NULL omits it;
 * a supplied descriptor requires a callback. Rejection never invokes it. */
typedef struct XrtPlacePublication {
    void (*publish)(void *);
    void *context;
} XrtPlacePublication;
XRAY_API XrtManagedStatus xrt_place_copy_replace(XrtPlace destination, XrtPlace source,
    const XrtPlacePublication *);
XRAY_API XrtManagedStatus xrt_place_move_replace(XrtPlace destination, XrtPlace source,
    const XrtPlacePublication *);
typedef enum XrtPlaceTransfer {
    XRT_PLACE_TRANSFER_COPY = 1, XRT_PLACE_TRANSFER_MOVE
} XrtPlaceTransfer;
/* One selected edge, not a sequence of pairwise swaps. Destinations are unique;
 * a source may have any number of COPY rows and at most one MOVE row. Sources
 * and destinations may overlap. Zero is not an admitted transfer operation.
 * After every check, each incoming owner is read and every COPY retained
 * before any source or destination changes; a failed retain releases the
 * earlier copies and changes nothing. MOVE rows then empty their sources,
 * every destination takes its incoming owner, non-owning bytes publish, and
 * only then do the replaced owners retire. Lists and descriptors remain
 * unchanged throughout; more than sixteen rows allocate one location table. */
typedef struct XrtPlaceEdge {
    XrtPlace destination, source;
    XrtPlaceTransfer transfer;
} XrtPlaceEdge;
XRAY_API XrtManagedStatus xrt_place_edge_transfer(const XrtPlaceEdge *, size_t count,
    const XrtPlacePublication *);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_PLACE_H
