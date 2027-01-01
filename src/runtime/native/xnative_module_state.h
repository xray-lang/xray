/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_module_state.h - Shared typed state runtime implementation boundary
 *
 * KEY CONCEPT:
 *   VM and native execution consume the same owned slot and type operations.
 */
#ifndef XNATIVE_MODULE_STATE_H
#define XNATIVE_MODULE_STATE_H
#include "xray_native_state.h"
#include "xnative_managed.h"
#include "xnative_value_image.h"
struct XrtLiteralRegistry;
/* The literals of every root that executes against this state. */
XR_FUNC struct XrtLiteralRegistry *xrt_module_literal_registry(const XrtModuleState *);
XR_FUNC XrtManagedStatus xrt_module_layout_plan(const XrtModuleLayout *, uint32_t type,
    const XrtValuePlan **empty);
XR_FUNC bool xrt_module_state_read_only(const XrtModuleState *);
/* A generator that is released while a member or a part of an object is being
 * edited could find that value incomplete in its cleanups. Then this answers
 * true and RUN is called once every edit has ended. Only the owner of a State
 * asks; NULL is no State. */
XR_FUNC bool xrt_module_state_defer(XrtModuleState *, void (*run)(void));
/* An edit takes a part out of its object or member until the end. A task may
 * wait in between only while that value is its own, since no borrow of a shared
 * one outlasts a wait. So a wait ends every open edit, and the end that follows
 * it finds none. */
XR_FUNC void xrt_module_state_edit_begin(XrtModuleState *);
XR_FUNC void xrt_module_state_edit_end(XrtModuleState *);
XR_FUNC void xrt_module_state_edits_wait(XrtModuleState *);
/* A panic never comes back to the end of its edits, and the State may serve
 * another execution. */
XR_FUNC void xrt_module_state_edits_abandon(XrtModuleState *);
/* Adds every object that a member reaches, in the order of the members. */
XR_FUNC XrtManagedStatus xrt_module_state_reach(XrtModuleState *, XrtManagedPublication *);
/* A synchronous metadata borrow under the caller's live State owner. The same
 * bound plan can supply cold Env setup without binding another image. This
 * grants neither a payload owner nor invocation or mutation authority.
 * Foreign C callers of the State value operations already provide a complete
 * admitted value of the declared type. They must authenticate the backend
 * entry, signature and executable lifetime before passing a Function binding;
 * a non-NULL entry, Env ordinal or plan pointer does not establish that fact.
 * Owned Function bindings use the paired Env payload address as environment.
 * Frame borrows cannot be published into State. */
XR_FUNC XrtManagedStatus xrt_module_state_plan(const XrtModuleState *, uint32_t type,
    const XrtValuePlan **empty);
XR_FUNC XrtManagedStatus xrt_module_layout_hash(const XrtModuleLayout *, uint32_t type, XrtManagedOps **);
/* Whether OWNER keeps members of some State. */
XR_FUNC bool xrt_module_keeper_matches(const XrtManagedHeader *owner);
XR_FUNC XrtManagedStatus xrt_module_state_hash(const XrtModuleState *, uint32_t type, XrtManagedOps **);
XR_FUNC XrtManagedStatus xrt_module_layout_inline_array(const XrtModuleLayout *, uint32_t type,
    XrtBoundInlineArray *empty);
XR_FUNC XrtManagedStatus xrt_module_state_inline_array(const XrtModuleState *, uint32_t type,
    XrtBoundInlineArray *empty);
XR_FUNC XrtManagedStatus xrt_module_layout_class(const XrtModuleLayout *, uint32_t type,
    XrtBoundClass *empty);
XR_FUNC XrtManagedStatus xrt_module_state_class(const XrtModuleState *, uint32_t type,
    XrtBoundClass *empty);
#endif // XNATIVE_MODULE_STATE_H
