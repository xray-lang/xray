/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values.c - Stable fixed-value owners across synchronous recovery
 *
 * KEY CONCEPT:
 *   Publish each context owner before the next fallible operation. The enclosing
 *   execution drains the same storage on normal return and longjmp recovery.
 */
#include "base/xmax_align.h"
#include "xnative_task.h"
#include "xnative_values.h"
#include "xnative_tls_context_storage.h"
#include "xnative_json_host.h"
#include "xnative_value_image.h"
#include "xray_native_values.h"
#include "xray_native_channel.h"
#include "xray_native_runtime.h"
#include "xray_native_task.h"
#include "xnative_string_backing.h"
#include "shared/xr_text_kernel.h"
#include "xnative_string_backing_ops.h"
#include "xnative_array_ops.h"
#include "xnative_class_array.h"
#include "xnative_managed_root.h"
#include "xnative_place.h"
#include "xnative_host_environment.h"
#include "xnative_host_directory.h"
#include "xnative_host_pipe.h"
#include "xnative_host_process.h"
#include "xnative_host_file.h"
#include "xnative_host_nullable.h"
#include "xnative_host_stat.h"
#include "xnative_host_io.h"
#include "xnative_host_temp.h"
#include "xnative_execution.h"
#include "shared/xerror_codes.h"
#include "shared/xnative_host_leaf.h"
#include "xnative_map_backing.h"
#include "xnative_set_backing.h"
#include "xnative_status.h"
#include "xnative_capture_backing.h"
#include "xnative_module_state.h"
#include "base/xmalloc.h"
#include "base/xchecks.h"
#include "base/xplatform.h"
#include "shared/xr_atomic_order.h"
#include <string.h>
#include "os/os_lock.h"
#include "os/os_proc.h"
#include "os/os_system.h"
#include "os/xcwd_owned.h"

typedef struct NativeEnvironmentImage {
    struct NativeEnvironmentImage *next;
    const XrtValueImage *source;
    XrtManagedLease code;
    XrtValueImagePlans *plans;
} NativeEnvironmentImage;
typedef struct NativeEnvironmentType {
    struct NativeEnvironmentType *next;
    const XrtValuePlan *plan;
    XrtCaptureType *capture;
} NativeEnvironmentType;
/* The Strings one execution made for one literal set, by one-based ordinal. */
struct NativeLiteralTable {
    struct NativeLiteralTable *next;
    const void *key;
    uint32_t count;
    _Atomic(XrtManagedHeader *) *strings;
};
typedef struct SystemQuerySpill {
    struct SystemQuerySpill *next;
    XrOsSystemOwner owner;
} SystemQuerySpill;

struct XrtNativeValues {
    XrtBillingOwner *billing;
    XrtManagedRoot *root;
    XrtLiteralRegistry literals;
    XrtLiteralRegistry *borrowed_literals;
    bool literals_pinned;
    XrtBackingTypes backings;
    XrtChannelTypes channels;
    XrtManagedOps *atomic_cell_ops;
    XrtManagedOps *iterator_ops;
    XrtValuePlan *channel_i64, *channel_string;
    /* Runners share these caches: entries are published whole, never removed
     * before retirement. */
    _Atomic(NativeEnvironmentImage *) images;
    _Atomic(NativeEnvironmentType *) environments;
    XrtModuleState *state;
    const XrtValueImage *state_image;
    XrOsFileMetadataOwner metadata;
    XrtHostDirectories directories;
    XrtHostPipes pipes;
    XrtHostProcesses processes;
    /* Handles that runners other than the entry thread left retained. */
    struct MetadataSpill *spilled;
    struct MetadataSpill *pending_path_mutations;
    SystemQuerySpill *pending_system_queries;
    XrtHostEnvironmentRetry *environment_snapshots;
    xr_lock_t spill_lock;
    bool retired;
};
typedef struct MetadataSpill {
    struct MetadataSpill *next;
    XrOsFileMetadataOwner owner;
} MetadataSpill;
static XR_THREAD_LOCAL XrtValueBinding value_binding;
static atomic_uint_fast64_t host_token_sequence;

XR_FUNC int64_t xrt_host_token_reserve(unsigned consecutive) {
    XR_CHECK(consecutive == 1 || consecutive == 2, "host owners reserve one token or a pair of pipe endpoints");
    uint_fast64_t sequence = atomic_load_explicit(&host_token_sequence, memory_order_relaxed);
    while (sequence <= (uint_fast64_t)INT64_MAX - consecutive) {
        if (atomic_compare_exchange_weak_explicit(&host_token_sequence, &sequence, sequence + consecutive,
                memory_order_relaxed, memory_order_relaxed)) return (int64_t)sequence + 1;
    }
    return 0;
}
XR_FUNC XrtValueBinding xrt_value_root_bind(XrtValueBinding binding) {
    XrtValueBinding previous = value_binding;
    value_binding = binding;
    return previous;
}
XR_FUNC XrtManagedRoot **xrt_value_frame_root_bind(XrtManagedRoot **frames) {
    XrtManagedRoot **previous = value_binding.frames;
    value_binding.frames = frames;
    return previous;
}
XR_FUNC XrtManagedRoot ***xrt_value_frame_root_slot(void) { return &value_binding.frames; }
XR_FUNC XrtValueRoot *xrt_value_root_active(void) { return value_binding.root; }
XR_FUNC XrtValueRoot *xrt_value_root_current(uint32_t source_id) {
    XR_CHECK(value_binding.root && source_id <= value_binding.sources,
        "value operations require an active execution and its source id");
    return value_binding.root;
}
XRAY_API XrtStatus xrt_fail_managed(XrtExec *exec, XrtManagedStatus status, uint32_t source_id) {
    XR_CHECK(status != XRT_MANAGED_OK, "managed failure preserves a real failing kernel result");
    if (status == XRT_MANAGED_DEADLOCK) return xrt_sched_fail_deadlock(exec, xrt_execution_tasks(), source_id);
    if (status == XRT_MANAGED_UNINITIALIZED) return xrt_fail_typed(exec, XR_ERR_MOD_UNINITIALIZED, source_id);
    return xrt_fail_value(exec, (XrtValueFailure){.status=xrt_managed_value_status(status),.source_id=source_id});
}
XRAY_API_NORET void xrt_native_managed_failure(XrtManagedStatus status, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    (void)xrt_fail_managed(exec, status, source_id);
    xrt_exec_raise(exec);
}

XRAY_API XrtStatus xrt_fail_managed_call(XrtExec *exec, uint64_t fault, uint32_t call_site) {
    uint32_t status = (uint32_t)fault, site = (uint32_t)(fault >> 32);
    XR_CHECK(status > XRT_MANAGED_OK && status <= XRT_MANAGED_DEADLOCK && site <= value_binding.sources,
        "the checked call reports a valid managed status and source id");
    return xrt_fail_managed(exec, (XrtManagedStatus)status, site ? site : call_site);
}

static bool native_values_accepts_work(const XrtValueRoot *owner) {
    return xrt_value_root_storage_empty(owner) &&
        (!owner->managed || (!owner->managed->retired && !owner->managed->metadata.handle &&
            !owner->managed->spilled));
}
/* A retired root keeps host handles only after closing one failed; it then
 * refuses new work until it drains. Any other refusal is a runtime bug. */
static XrtManagedStatus native_values_admit(const XrtValueRoot *owner) {
    if (native_values_accepts_work(owner)) return XRT_MANAGED_OK;
    XRT_PROVEN(owner->managed && (owner->managed->metadata.handle || owner->managed->spilled ||
        owner->managed->pending_path_mutations || owner->managed->pending_system_queries ||
        owner->managed->environment_snapshots || owner->managed->directories.first ||
        owner->managed->pipes.first || owner->managed->pipes.retained_transfers),
        "a root refuses work only while it holds a host handle");
    return XRT_MANAGED_CLOSED;
}

static XrtManagedStatus native_values_initialize(XrtValueRoot *owner, XrtBillingOwner *billing) {
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing,sizeof(struct XrtNativeValues),&memory);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(billing);
        return status;
    }
    struct XrtNativeValues *values = memory;
    *values = (struct XrtNativeValues){.billing=billing};
    xrt_literal_registry_init(&values->literals, billing);
    atomic_init(&values->images, NULL);
    atomic_init(&values->environments, NULL);
    owner->managed = values;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_native_values_prepare_shared_billing(XrtValueRoot *owner,XrtBillingOwner *billing) {
    XRT_PROVEN(xrt_value_root_empty(owner) && billing, "a fresh root shares a live billing owner");
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    return native_values_initialize(owner,billing);
}

static XrtManagedStatus native_values_prepare(XrtValueRoot *owner, XrtBillingOwner **output,
    const XrtBillingOwner *monitoring_parent) {
    XRT_PROVEN(output && !*output, "billing is delivered into an empty output");
    XrtManagedStatus admitted = native_values_admit(owner);
    if (admitted != XRT_MANAGED_OK) return admitted;
    if (!owner->managed) {
        XrtBillingOwner *billing = NULL;
        size_t limit = SIZE_MAX;
        if (owner->byte_limit) {
#if SIZE_MAX < UINT64_MAX
            if (owner->byte_limit > SIZE_MAX) return XRT_MANAGED_LIMIT;
#endif
            limit = (size_t)owner->byte_limit;
        }
        XrtManagedStatus status = xrt_billing_owner_new(NULL, limit, &billing);
        if (status != XRT_MANAGED_OK) return status;
        if (owner->track_live_values || monitoring_parent) {
            status = xrt_billing_track_live_values(billing, monitoring_parent);
            if (status != XRT_MANAGED_OK) {
                xrt_billing_owner_drop(billing);
                return status;
            }
        }
        status = native_values_initialize(owner,billing);
        if (status != XRT_MANAGED_OK) return status;
    }
    *output = owner->managed->billing;
    return XRT_MANAGED_OK;
}

XR_FUNC bool xrt_native_values_has_billing(const XrtValueRoot *root, const XrtBillingOwner *billing) {
    return billing && root && root->managed && root->managed->billing == billing;
}

XR_FUNC XrtManagedStatus xrt_native_values_prepare(XrtValueRoot *owner, XrtBillingOwner **output) {
    return native_values_prepare(owner, output, NULL);
}

XR_FUNCDEF XrtManagedStatus xrt_native_values_prepare_in_domain(XrtValueRoot *owner,
    const XrtBillingOwner *domain_owner) {
    XRT_PROVEN(xrt_value_root_empty(owner) && xrt_billing_tracks_live_values(domain_owner),
        "a fresh root joins a live-tracking billing domain");
    XrtBillingOwner *billing = NULL;
    return native_values_prepare(owner, &billing, domain_owner);
}

XR_FUNC XrtManagedStatus xrt_native_values_prepare_child(XrtValueRoot *child, const XrtValueRoot *parent) {
    XRT_PROVEN(xrt_value_root_empty(child) && parent && child != parent,
        "a fresh child root is monitored by a distinct parent");
    XrtManagedStatus admitted = native_values_admit(parent);
    if (admitted != XRT_MANAGED_OK) return admitted;
    const XrtBillingOwner *monitoring_parent = parent->managed ? parent->managed->billing : NULL;
    if (!xrt_billing_tracks_live_values(monitoring_parent)) return XRT_MANAGED_OK;
    return xrt_native_values_prepare_in_domain(child, monitoring_parent);
}

XRAY_API int64_t xrt_runtime_finalizer_count(uint32_t source_id) {
    const XrtValueRoot *root = xrt_value_root_current(source_id);
    /* Before the first owned resource there is no billing owner to query. */
    size_t count = root->managed ? xrt_billing_finalizer_count(root->managed->billing) : 0;
    XR_CHECK((uint64_t)count <= INT64_MAX, "allocated host obligations fit the language counter");
    return (int64_t)count;
}

XR_FUNC bool xrt_native_values_live_counters(const XrtValueRoot *owner, XrtManagedLiveValues *output) {
    return native_values_accepts_work(owner) && owner->managed &&
        xrt_billing_live_values(owner->managed->billing, output);
}

static XrtManagedLiveValues runtime_live_values(uint32_t source_id) {
    const XrtValueRoot *root = xrt_value_root_current(source_id);
    XrtManagedStatus admitted = native_values_admit(root);
    if (admitted != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), admitted, source_id);
        return (XrtManagedLiveValues){0};
    }
    XrtManagedLiveValues counts = {0};
    /* The compiler turns on live tracking for every program that reads it. */
    bool tracked = xrt_native_values_live_counters(root, &counts);
    XRT_PROVEN(tracked, "a program that reads live values runs with live tracking");
    (void)tracked;
    return counts;
}
XRAY_API int64_t xrt_runtime_live_bytes(uint32_t source_id) {
    size_t bytes = runtime_live_values(source_id).bytes;
    XR_CHECK((uint64_t)bytes <= INT64_MAX, "live storage fits the language counter");
    return (int64_t)bytes;
}
XRAY_API int64_t xrt_runtime_live_objects(uint32_t source_id) {
    size_t objects = runtime_live_values(source_id).objects;
    XR_CHECK((uint64_t)objects <= INT64_MAX, "live objects fit the language counter");
    return (int64_t)objects;
}

XRAY_API int64_t xrt_runtime_shared_bytes(uint32_t source_id) {
    (void)xrt_value_root_current(source_id);
    uint64_t bytes = xrt_runtime_shared_sync_bytes();
    XR_CHECK(bytes <= INT64_MAX, "live synchronization storage fits the language counter");
    return (int64_t)bytes;
}

XR_FUNC XrtManagedStatus xrt_native_values_stat_prepare(XrtValueRoot *owner, XrtBillingOwner **billing,
    XrOsFileMetadataOwner **output) {
    XRT_PROVEN(owner && !owner->implicit && output && !*output,
        "host metadata is prepared only on an owned root into an empty output");
    XrtManagedStatus status = xrt_native_values_prepare(owner, billing);
    if (status == XRT_MANAGED_OK)
        *output = owner == value_binding.root && value_binding.metadata ? value_binding.metadata :
            &owner->managed->metadata;
    return status;
}
XR_FUNC XrtManagedStatus xrt_native_values_metadata_reserve(XrtValueRoot *owner, XrtBillingOwner *billing,
    XrOsFileMetadataOwner **output) {
    XRT_PROVEN(owner && !owner->implicit && output && !*output, "a metadata record is reserved into an empty output");
    XrtManagedStatus admitted = native_values_admit(owner);
    if (admitted != XRT_MANAGED_OK) return admitted;
    XRT_PROVEN(owner->managed && owner->managed->billing == billing, "a metadata record is billed to its root");
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(MetadataSpill), &memory);
    if (status == XRT_MANAGED_OK) {
        MetadataSpill *spill = memory;
        *spill = (MetadataSpill){0};
        *output = &spill->owner;
    }
    return status;
}

XR_FUNC void xrt_native_values_metadata_finish(XrtValueRoot *owner, XrOsFileMetadataOwner *slot) {
    struct XrtNativeValues *values = owner->managed;
    MetadataSpill *spill = (MetadataSpill *)((unsigned char *)slot - offsetof(MetadataSpill, owner));
    if (!slot->handle) {
        xrt_managed_metadata_free(values->billing, spill, sizeof(*spill));
        return;
    }
    xr_lock_acquire(&values->spill_lock);
    spill->next = values->pending_path_mutations;
    values->pending_path_mutations = spill;
    xr_lock_release(&values->spill_lock);
}

XR_FUNC void xrt_native_values_adopt_metadata(XrtValueRoot *owner, XrOsFileMetadataOwner *slot) {
    if (!slot || !slot->handle) return;
    XR_CHECK(owner && owner->managed, "a retained handle came from a prepared root");
    struct XrtNativeValues *values = owner->managed;
    void *memory = NULL;
    XR_CHECK(xrt_managed_metadata_allocate(values->billing, sizeof(MetadataSpill), &memory) == XRT_MANAGED_OK,
        "a retained metadata handle needs a record in its root");
    MetadataSpill *spill = memory;
    *spill = (MetadataSpill){.owner=*slot};
    *slot = (XrOsFileMetadataOwner){0};
    xr_lock_acquire(&values->spill_lock);
    spill->next = values->spilled;
    values->spilled = spill;
    xr_lock_release(&values->spill_lock);
}

XR_FUNC XrtManagedStatus xrt_native_environment_snapshot_prepare(XrtValueRoot *root, XrtBillingOwner *billing,
    XrtHostEnvironmentRetry **empty) {
    XRT_PROVEN(xrt_value_root_storage_empty(root) && !root->implicit && root->managed && !root->managed->retired &&
        billing && empty && !*empty, "an environment snapshot registers in a live prepared root");
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *storage = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtHostEnvironmentRetry), &storage);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(billing);
        return status;
    }
    XrtHostEnvironmentRetry *pending = storage;
    *pending = (XrtHostEnvironmentRetry){.billing=billing};
    struct XrtNativeValues *values = root->managed;
    xr_lock_acquire(&values->spill_lock);
    pending->next = values->environment_snapshots;
    values->environment_snapshots = pending;
    xr_lock_release(&values->spill_lock);
    *empty = pending;
    return XRT_MANAGED_OK;
}

static void native_environment_snapshot_free(XrtHostEnvironmentRetry *closed) {
    XR_CHECK(!closed->snapshot.block, "only a closed environment snapshot may leave its root");
    XrtBillingOwner *billing = closed->billing;
    if (closed->registered) xrt_billing_finalizer_unregister(billing);
    xrt_managed_metadata_free(billing, closed, sizeof(*closed));
    xrt_billing_owner_drop(billing);
}

XR_FUNC void xrt_native_environment_snapshot_release(XrtValueRoot *root, XrtHostEnvironmentRetry *closed) {
    struct XrtNativeValues *values = root->managed;
    xr_lock_acquire(&values->spill_lock);
    XrtHostEnvironmentRetry **owner = &values->environment_snapshots;
    while (*owner && *owner != closed) owner = &(*owner)->next;
    XR_CHECK(*owner == closed, "the registered environment snapshot still belongs to its root");
    *owner = closed->next;
    xr_lock_release(&values->spill_lock);
    native_environment_snapshot_free(closed);
}

XR_FUNC bool xrt_native_values_prepared(const XrtValueRoot *owner) {
    return native_values_accepts_work(owner) &&
        (!owner->managed || (!owner->managed->root && !owner->managed->backings.string &&
            !atomic_load_explicit(&owner->managed->images, memory_order_acquire) &&
            !atomic_load_explicit(&owner->managed->environments, memory_order_acquire) &&
            !owner->managed->directories.first && !owner->managed->environment_snapshots &&
            !owner->managed->pipes.first && !owner->managed->pipes.retained_transfers && !owner->managed->processes.first &&
            !atomic_load_explicit(&owner->managed->literals.tables, memory_order_acquire)));
}
XR_FUNC XrtHostDirectories *xrt_native_values_directories(XrtValueRoot *owner, XrtBillingOwner **billing) {
    if (!native_values_accepts_work(owner) || owner->implicit || !owner->managed) return NULL;
    if (billing) *billing = owner->managed->billing;
    return &owner->managed->directories;
}
XR_FUNC XrtHostPipes *xrt_native_values_pipes(XrtValueRoot *owner, XrtBillingOwner **billing) {
    if (!xrt_value_root_storage_empty(owner) || owner->implicit || !owner->managed || owner->managed->retired)
        return NULL;
    if (billing) *billing = owner->managed->billing;
    return &owner->managed->pipes;
}
XR_FUNC XrtHostProcesses *xrt_native_values_processes(XrtValueRoot *owner, XrtBillingOwner **billing) {
    if (!xrt_value_root_storage_empty(owner) || owner->implicit || !owner->managed || owner->managed->retired)
        return NULL;
    if (billing) *billing = owner->managed->billing;
    return &owner->managed->processes;
}
XR_FUNC XrtManagedStatus xrt_native_values_backings(XrtValueRoot *owner, const XrtBackingTypes **output) {
    XRT_PROVEN(output && !*output, "backings are delivered into an empty output");
    XrtManagedStatus admitted = native_values_admit(owner);
    if (admitted != XRT_MANAGED_OK) return admitted;
    /* The String descriptor is published with the entire backing family. */
    if (owner->managed && owner->managed->backings.string) {
        *output = &owner->managed->backings;
        return XRT_MANAGED_OK;
    }
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(owner,&billing);
    if (status == XRT_MANAGED_OK && !owner->managed->backings.string)
        status = xrt_backing_types_init(billing,&owner->managed->backings);
    if (status == XRT_MANAGED_OK) *output = &owner->managed->backings;
    return status;
}

static XrtManagedRoot **native_frame_root_slot(const XrtValueRoot *owner) {
    if (!owner || !owner->managed) return NULL;
    if (owner == value_binding.root && value_binding.frames) return value_binding.frames;
    return &owner->managed->root;
}

static XrtManagedStatus native_values_prepare_root(XrtValueRoot *owner, struct XrtNativeValues **output) {
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(owner, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedRoot **slot = native_frame_root_slot(owner);
    if (!*slot) {
        status = xrt_managed_root_new(billing, slot);
        if (status != XRT_MANAGED_OK) return status;
    }
    *output = owner->managed;
    return XRT_MANAGED_OK;
}

/* NULL with the failure recorded in exec when the root cannot be prepared. */
static struct XrtNativeValues *native_values(XrtExec *exec, uint32_t source_id) {
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus status = native_values_prepare_root(xrt_value_root_current(source_id), &values);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, source_id);
        return NULL;
    }
    return values;
}

XRAY_API XrtManagedRoot *xrt_native_managed_root(uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedRoot **slot = native_frame_root_slot(owner);
    if (native_values_accepts_work(owner) && slot && *slot) return *slot;
    XrtExec *exec = xrt_exec_current();
    /* Outside an execution a preparation failure has nowhere to wait. */
    if (!native_values(exec, source_id) && exec && exec->status != XRT_STATUS_OK) return NULL;
    return *native_frame_root_slot(owner);
}
XRAY_API XrtManagedStatus xrt_native_managed_root_checked(XrtManagedRoot **empty) {
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(empty && !*empty && owner && !owner->implicit,
        "a checked root request runs inside an owned execution into an empty output");
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus status = native_values_prepare_root(owner, &values);
    if (status == XRT_MANAGED_OK) *empty = *native_frame_root_slot(owner);
    return status;
}
XR_FUNC XrtManagedRoot *xrt_native_values_existing_root(const XrtValueRoot *owner) {
    XrtManagedRoot **slot = native_frame_root_slot(owner);
    return slot ? *slot : NULL;
}

XR_FUNCDEF XrtModuleState *xrt_native_values_worker_state(const XrtValueRoot *root) {
    return root && root->managed ? xrt_module_worker_view(root->managed->state) : NULL;
}
XR_FUNCDEF XrtModuleState *xrt_native_values_root_state(const XrtValueRoot *root) {
    return root && root->managed ? root->managed->state : NULL;
}
XR_FUNCDEF void xrt_native_values_borrow_literals(XrtValueRoot *root, XrtLiteralRegistry *registry) {
    if (root && root->managed && !atomic_load_explicit(&root->managed->literals.tables, memory_order_acquire))
        root->managed->borrowed_literals = registry;
}
XR_FUNCDEF void xrt_native_values_use_state(XrtValueRoot *root, XrtModuleState *state,
    const XrtValueImage *image) {
    XR_CHECK(root && root->managed && state && image && !root->managed->state,
        "a prepared native root borrows its one live State and image");
    root->managed->state = state;
    root->managed->state_image = image;
    xrt_native_values_borrow_literals(root, xrt_module_literal_registry(state));
}
static NativeEnvironmentImage *find_environment_image(NativeEnvironmentImage *image,
    const XrtValueImage *source, XrtManagedLease code) {
    while (image && (image->source != source || image->code.context != code.context ||
        image->code.retain != code.retain || image->code.drop != code.drop)) image = image->next;
    return image;
}
static void native_image_free(struct XrtNativeValues *values, NativeEnvironmentImage *image) {
    XrtManagedLease code = image->code;
    xrt_value_image_drop(&image->plans);
    xrt_managed_metadata_free(values->billing,image,sizeof(*image));
    if (code.context) code.drop(code.context);
}
static XrtManagedStatus native_image_create(struct XrtNativeValues *values, const XrtValueImage *source,
    XrtManagedLease code, uint32_t json_type, const XrtValuePlan *json_plan, NativeEnvironmentImage **output) {
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(values->billing, sizeof(NativeEnvironmentImage), &memory);
    if (status != XRT_MANAGED_OK) return status;
    NativeEnvironmentImage *image = memory;
    *image = (NativeEnvironmentImage){.source=source,.code=code};
    /* Keep the original raw image alive even when none of its plans leases it. */
    bool retained = code.context && code.retain(code.context);
    if (code.context && !retained) status = XRT_MANAGED_REFCOUNT;
    else if (json_plan)
        status = xrt_value_image_bind_owned_json(values->billing, source, code, json_type, json_plan, &image->plans);
    else status = xrt_value_image_bind(values->billing, source, code, &image->plans);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(values->billing, image, sizeof(*image));
        if (retained) code.drop(code.context);
    } else *output = image;
    return status;
}
static XrtManagedStatus native_image_plans(struct XrtNativeValues *values,
    const XrtValueImage *source, XrtManagedLease code, const XrtValueImagePlans **output) {
    XRT_PROVEN(source && (code.context ? code.retain && code.drop : !code.retain && !code.drop),
        "an image arrives with a complete or absent code lease");
    NativeEnvironmentImage *head = atomic_load_explicit(&values->images, memory_order_acquire);
    NativeEnvironmentImage *image = find_environment_image(head, source, code);
    if (!image) {
        XrtManagedStatus status = native_image_create(values, source, code, 0, NULL, &image);
        if (status != XRT_MANAGED_OK) return status;
        /* A checked caller can continue after preparation fails, and runners
         * can bind one image at once: publish only complete entries, and keep
         * the first one published. */
        NativeEnvironmentImage *existing = NULL;
        do {
            existing = find_environment_image(head, source, code);
            if (existing) break;
            image->next = head;
        } while (!atomic_compare_exchange_weak_explicit(&values->images, &head, image,
            memory_order_acq_rel, memory_order_acquire));
        if (existing) {
            native_image_free(values, image);
            image = existing;
        }
    }
    *output = image->plans;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus native_capture_plan(struct XrtNativeValues *values,
    const XrtValueImage *source, const XrtModuleState *state, XrtManagedLease code,
    uint32_t type_id, const XrtValuePlan **output) {
    if (state) return xrt_module_state_plan(state,type_id,output);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedStatus status = native_image_plans(values, source, code, &plans);
    return status == XRT_MANAGED_OK ? xrt_value_image_get(plans, type_id, output) : status;
}
static XrtManagedStatus native_inline_array_lookup(struct XrtNativeValues *values,
    const XrtValueImage *image, uint32_t type, XrtBoundInlineArray *binding) {
    if (values->state && values->state_image == image)
        return xrt_module_state_inline_array(values->state, type, binding);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedStatus status = native_image_plans(values, image, (XrtManagedLease){0}, &plans);
    return status == XRT_MANAGED_OK ? xrt_value_image_inline_array(plans, type, binding) : status;
}

/* The compiler emitted the image this call names, so its lookup cannot miss;
 * only preparing the values can fail, and that failure is recorded in exec. */
static XrtBoundInlineArray native_inline_array(XrtExec *exec, const XrtValueImage *image, uint32_t type,
    uint32_t source) {
    XrtBoundInlineArray binding = {0};
    struct XrtNativeValues *values = native_values(exec, source);
    if (!values) return binding;
    XrtManagedStatus status = native_inline_array_lookup(values, image, type, &binding);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return binding;
}

/* A frame-taking entry runs only inside the receiving activation. A root
 * that holds a failed host handle refuses the work; any other mismatch is a
 * runtime bug. */
static XrtValueRoot *native_frame_execution(XrtManagedFrame *frame, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner && !owner->implicit, "frame values run inside an owned execution");
    XrtManagedStatus admitted = native_values_admit(owner);
    if (admitted != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), admitted, source);
        return NULL;
    }
    XRT_PROVEN(xrt_native_values_existing_root(owner) &&
        xrt_managed_frame_root(frame) == xrt_native_values_existing_root(owner), "a frame belongs to the active root");
    (void)frame;
    return owner;
}
/* The same admission as a status for an entry that reports one: NULL when the
 * frame does not belong to the active, admitted root. */
static XrtValueRoot *native_frame_execution_status(XrtManagedFrame *frame) {
    XrtValueRoot *owner = xrt_value_root_active();
    if (!owner || owner->implicit || !native_values_accepts_work(owner)) return NULL;
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    return root && xrt_managed_frame_root(frame) == root ? owner : NULL;
}

/* The active execution that already owns its Root; checked constructors run
 * only inside the receiving activation. */
static XrtManagedStatus native_array_execution(XrtValueRoot **output) {
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner && !owner->implicit, "checked constructors run inside an owned execution");
    XrtManagedStatus status = native_values_admit(owner);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_native_values_existing_root(owner) != NULL,
        "checked constructors run only inside the receiving activation");
    *output = owner;
    return XRT_MANAGED_OK;
}

typedef struct XrtParallelMapRun {
    int64_t start;
    XrtParallelMapLane callback;
    void *context;
    unsigned char *output;
} XrtParallelMapRun;

static void parallel_map_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    const XrtParallelMapRun *map = context;
    map->callback(map->context, lane, map->start, begin, end, map->output);
}

static XrtManagedStatus parallel_map_run(const void *context, unsigned char *output,
    XrtExecutionFailure *failure) {
    const XrtParallelMapRequest *request = context;
    XrtParallelMapRun map = {request->start, request->callback, request->context, output};
    return xrt_sched_batch(xrt_execution_tasks(), (uint64_t)request->count, 128, request->workers,
        parallel_map_lane, &map, failure);
}

typedef XrtManagedStatus (*XrtParallelMapFill)(const void *, unsigned char *, XrtExecutionFailure *);

/* The batch fills an unpublished Array; only a complete result after the
 * join is returned. */
static XrtManagedStatus parallel_map_construct(XrtManagedHeader **empty,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, size_t count, XrtParallelMapFill fill, const void *context,
    XrtExecutionFailure *failure) {
    XrtManagedPending pending = {0};
    XrtManagedStatus status = kind == XRT_BACKING_ARRAY_STRING ?
        xrt_array_backing_string_map_prepare(types, count, &pending) :
        xrt_array_backing_scalar_prepare(types, kind, count, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    status = fill(context, array->elements, failure);
    if (status == XRT_MANAGED_OK && !failure->kind) {
        array->length = count;
        status = xrt_managed_commit(&pending, empty);
    }
    /* Unpublished batch results retire after the join. */
    xrt_managed_abort(&pending);
    return status;
}

static XrtManagedStatus parallel_map(XrtManagedHeader **empty, const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    XRT_PROVEN(empty && !*empty && callback && count >= 0 && workers >= 0 && failure && !failure->kind,
        "a parallel map has an empty output, its callback, a counted range and an empty failure record");
    if (count && start > INT64_MAX - (count - 1)) return XRT_MANAGED_OVERFLOW;
    if ((uint64_t)count > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    XrtParallelMapRequest request = {start, count, workers, callback, context};
    return parallel_map_construct(empty, types, kind, (size_t)count, parallel_map_run, &request, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_scalar(XrtManagedHeader **empty, const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    XRT_PROVEN(kind != XRT_BACKING_ARRAY_STRING, "a scalar parallel map names a scalar family");
    return parallel_map(empty, types, kind, start, count, workers, callback, context, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_string(XrtManagedHeader **empty, const XrtBackingTypes *types, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    return parallel_map(empty, types, XRT_BACKING_ARRAY_STRING, start, count, workers, callback, context, failure);
}

typedef struct XrtParallelPlanMap {
    const XrtPlanI64Dispatch *plan;
    int64_t start;
    XrtParallelPlanMapLane callback;
    void *context;
} XrtParallelPlanMap;

typedef struct XrtParallelPlanMapRun {
    const XrtParallelPlanMap *request;
    unsigned char *output;
} XrtParallelPlanMapRun;

static void parallel_plan_map_lane(void *context, uint32_t lane, int64_t state, uint64_t begin, uint64_t end) {
    const XrtParallelPlanMapRun *run = context;
    const XrtParallelPlanMap *request = run->request;
    request->callback(request->context, lane, state, request->start, begin, end, run->output);
}

static XrtManagedStatus parallel_plan_map_run(const void *context, unsigned char *output,
    XrtExecutionFailure *failure) {
    const XrtParallelPlanMap *request = context;
    XrtParallelPlanMapRun run = {request, output};
    XrtPlanI64Dispatch dispatch = *request->plan;
    dispatch.callback = parallel_plan_map_lane;
    dispatch.context = &run;
    int64_t disposition = 0;
    XrtManagedStatus status = xrt_sched_plan_i64(xrt_execution_tasks(), &dispatch, &disposition, failure);
    /* The library checks the Plan is ready before it maps through it. */
    XRT_PROVEN(status != XRT_MANAGED_OK || failure->kind || !disposition,
        "a mapped Plan dispatch finds its Plan ready");
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_plan_map_scalar(XrtManagedHeader **empty, const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtPlanI64Dispatch *plan, int64_t start,
    XrtParallelPlanMapLane callback, void *context, XrtExecutionFailure *failure) {
    XRT_PROVEN(empty && !*empty && kind != XRT_BACKING_ARRAY_STRING && plan && callback && plan->count >= 0 && plan->workers >= 0 &&
        failure && !failure->kind, "a scalar Plan map has its callback, a counted range and an empty failure record");
    if (plan->count && start > INT64_MAX - (plan->count - 1)) return XRT_MANAGED_OVERFLOW;
    XrtParallelPlanMap request = {plan, start, callback, context};
    if ((uint64_t)plan->count > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    return parallel_map_construct(empty, types, kind,
        (size_t)plan->count, parallel_plan_map_run, &request, failure);
}

static XrtManagedStatus map_into_prepare(XrtManagedOps *ops, size_t capacity, size_t stride,
    XrtManagedPending *pending, XrtArrayBacking **output) {
    XrtManagedStatus status = xrt_managed_prepare_scalar_tail(ops,
        sizeof(XrtArrayBacking) + capacity * stride, pending);
    if (status == XRT_MANAGED_OK) {
        *output = (XrtArrayBacking *)pending->value;
        XR_DCHECK((*output)->capacity == capacity && !(*output)->length,
            "the pending Array starts with an empty initialized prefix");
    }
    return status;
}

static XrtManagedStatus map_into_dispatch(XrtPlaceUpdate *update, XrtManagedOps *ops,
    XrtArrayBacking *array, size_t count, size_t stride, XrtParallelMapFill fill, const void *context,
    XrtExecutionFailure *failure) {
    const bool unique = xr_signed_rc_unique(&array->managed.references);
    if (!count && !array->length) return fill(context, array->elements, failure);
    const bool reuse = unique && count <= array->capacity;
    const bool use_tail = reuse && count <= array->capacity - array->length;
    size_t capacity = count;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!reuse) status = xrt_array_backing_growth_capacity(sizeof(*array), array->capacity,
        count, stride, &capacity);
    XrtManagedPending pending = {0};
    XrtArrayBacking *candidate = NULL;
    if (status == XRT_MANAGED_OK && !use_tail)
        status = map_into_prepare(ops, capacity, stride, &pending, &candidate);
    if (status != XRT_MANAGED_OK) return status;

    unsigned char *output = use_tail ? array->elements + array->length * stride : candidate->elements;
    /* Workers only borrow disjoint bytes. The scheduler catches their failures
     * inside private frame chains and joins before the caller ends its update. */
    status = fill(context, output, failure);
    if (status == XRT_MANAGED_OK && !failure->kind) {
        if (reuse && xr_signed_rc_unique(&array->managed.references)) {
            if (count) memmove(array->elements, output, count * stride);
            array->length = count;
        } else {
            /* An owner retained during dispatch still observes the original prefix. */
            if (use_tail) {
                status = map_into_prepare(ops, array->capacity, stride, &pending, &candidate);
                if (status == XRT_MANAGED_OK && count) memcpy(candidate->elements, output, count * stride);
            }
            XrtManagedHeader *made = NULL;
            if (status == XRT_MANAGED_OK) {
                candidate->length = count;
                status = xrt_managed_commit(&pending, &made);
            }
            if (status == XRT_MANAGED_OK) xrt_place_update_publish(update, made);
        }
    }
    xrt_managed_abort(&pending);
    return status;
}

static XrtManagedStatus parallel_map_into(const XrtPlace *binding, const XrtBackingTypes *types,
    XrtBackingArrayKind kind, uint64_t count, XrtParallelMapFill fill, const void *context,
    XrtExecutionFailure *failure) {
    const size_t stride = xrt_backing_array_stride(kind);
    XRT_PROVEN(xrt_execution_tasks() && binding && binding->nulls == XRT_PLACE_NONNULL && types &&
        stride && kind != XRT_BACKING_ARRAY_STRING && types->arrays[kind] && failure && !failure->kind,
        "a parallel map into an Array runs in an execution on a non-null scalar Array place");
    if (count > (SIZE_MAX - sizeof(XrtArrayBacking)) / stride)
        return XRT_MANAGED_OVERFLOW;
    XrtPlaceUpdate update = {0};
    XrtManagedStatus status = xrt_place_update_begin(*binding, &update);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owner = xrt_place_update_owner(&update);
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    XRT_PROVEN(xrt_backing_array_matches(owner, kind) && array->length <= array->capacity,
        "a mapped Array place holds an Array of the mapped family");
    status = map_into_dispatch(&update, types->arrays[kind], array, (size_t)count, stride, fill, context, failure);
    /* The update ends after the join, so every worker has released its bytes. */
    xrt_place_update_end(&update);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_into_scalar(const XrtPlace *binding,
    const XrtBackingTypes *types, XrtBackingArrayKind kind,
    const XrtParallelMapRequest *request, XrtExecutionFailure *failure) {
    XRT_PROVEN(request && request->callback && request->count >= 0 && request->workers >= 0,
        "a parallel map into an Array has its callback and a counted range");
    if (request->count && request->start > INT64_MAX - (request->count - 1)) return XRT_MANAGED_OVERFLOW;
    return parallel_map_into(binding, types, kind, (uint64_t)request->count,
        parallel_map_run, request, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_plan_map_into_scalar(const XrtPlace *binding,
    const XrtBackingTypes *types, XrtBackingArrayKind kind,
    const XrtPlanI64Dispatch *plan, int64_t start, XrtParallelPlanMapLane callback,
    void *context, XrtExecutionFailure *failure) {
    XRT_PROVEN(plan && callback && plan->count >= 0 && plan->workers >= 0,
        "a Plan map into an Array has its callback and a counted range");
    if (plan->count && start > INT64_MAX - (plan->count - 1)) return XRT_MANAGED_OVERFLOW;
    XrtParallelPlanMap request = {plan, start, callback, context};
    return parallel_map_into(binding, types, kind, (uint64_t)plan->count,
        parallel_plan_map_run, &request, failure);
}

typedef struct XrtNativeMapScalar {
    XrtBackingArrayKind kind;
    XrtNativeScalarMapper body;
    uintptr_t environment;
} XrtNativeMapScalar;

XR_UNUSED static bool native_map_scalar_body_valid(XrtBackingArrayKind kind, XrtNativeScalarMapper body) {
    switch (kind) {
    case XRT_BACKING_ARRAY_I64: return body.i64 != NULL;
    case XRT_BACKING_ARRAY_U8: return body.u8 != NULL;
    case XRT_BACKING_ARRAY_U64: return body.u64 != NULL;
    case XRT_BACKING_ARRAY_F64: return body.f64 != NULL;
    default: return false;
    }
}

static void native_map_scalar_lane(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    (void)lane;
    const XrtNativeMapScalar *map = context;
#define XRT_MAP_LANE(kind, member, type) \
    case kind: \
        for (uint64_t offset = begin; offset < end; ++offset) { \
            type item = map->body.member(map->environment, start + (int64_t)offset); \
            memcpy(output + (size_t)offset * sizeof(item), &item, sizeof(item)); \
        } \
        return;
    switch (map->kind) {
    XRT_MAP_LANE(XRT_BACKING_ARRAY_I64, i64, int64_t)
    XRT_MAP_LANE(XRT_BACKING_ARRAY_U8, u8, uint8_t)
    XRT_MAP_LANE(XRT_BACKING_ARRAY_U64, u64, uint64_t)
    XRT_MAP_LANE(XRT_BACKING_ARRAY_F64, f64, double)
    default: XR_CHECK(false, "a scalar map lane has an admitted mapper signature");
    }
#undef XRT_MAP_LANE
}

XRAY_API XrtManagedHeader *xrt_native_parallel_map_scalar(XrtBackingArrayKind kind,
    int64_t start, int64_t count, int64_t workers, XrtNativeScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtManagedHeader *made = NULL;
    XRT_PROVEN(native_map_scalar_body_valid(kind, body), "a scalar map body matches its result family");
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeMapScalar map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_scalar(&made, types, kind, start, count, workers, native_map_scalar_lane, &map, &failure);
    return xrt_execution_batch_end(status, &failure, source) ? made : NULL;
}

typedef struct XrtNativeStringMap {
    XrtFunction body;
    XrtNativeStringMapLane lane;
    uint32_t source;
} XrtNativeStringMap;

static void native_map_string_lane(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    (void)lane;
    const XrtNativeStringMap *map = context;
    static const size_t offsets[] = {0, sizeof(XrtManagedHeader *)};
    static const XrtManagedFrameSpec spec = {.slot_count=2, .payload_size=2 * sizeof(XrtManagedHeader *),
        .payload_alignment=_Alignof(XrtManagedHeader *), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(map->source);
    if (!root) return;
    XrtManagedFrame *landing = NULL;
    void *slots = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &landing, &slots);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, map->source);
        return;
    }
    map->lane(&map->body, landing, slots, start, begin, end, output, map->source);
    status = xrt_managed_frame_leave(root, landing);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, map->source);
}

XRAY_API XrtManagedHeader *xrt_native_parallel_map_string(int64_t start, int64_t count, int64_t workers,
    XrtFunction body, XrtNativeStringMapLane lane, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtManagedHeader *made = NULL;
    XRT_PROVEN(body.entry && lane, "a String map names its body and lane");
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeStringMap map = {body, lane, source};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_string(&made, types, start, count, workers,
            native_map_string_lane, &map, &failure);
    return xrt_execution_batch_end(status, &failure, source) ? made : NULL;
}

XRAY_API void xrt_native_parallel_map_into_scalar(const XrtPlace *binding,
    XrtBackingArrayKind kind, int64_t start, int64_t count,
    int64_t workers, XrtNativeScalarMapper body, uintptr_t environment, uint32_t source) {
    XRT_PROVEN(binding && native_map_scalar_body_valid(kind, body),
        "a scalar map into an Array names its place and body");
    XrtValueRoot *owner = xrt_value_root_current(source);
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeMapScalar map = {kind, body, environment};
    const XrtParallelMapRequest request = {start, count, workers, native_map_scalar_lane, &map};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_into_scalar(binding, types, kind, &request, &failure);
    (void)xrt_execution_batch_end(status, &failure, source);
}

XRAY_API XrtManagedStatus xrt_native_array_inline_empty_checked(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a checked constructor writes an empty output");
    XrtValueRoot *owner = NULL;
    XrtManagedStatus status = native_array_execution(&owner);
    if (status != XRT_MANAGED_OK) return status;
    XrtBoundInlineArray binding = {0};
    status = native_inline_array_lookup(owner->managed, image, type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_array_backing_inline_create(binding.ops, NULL, 0, 0, empty);
}

static const XrtValueImageType *native_image_element(const XrtValueImage *image,
    uint32_t type, XrtValueKind kind) {
    if (!image || !image->types || !type || type > image->type_count) return NULL;
    const XrtValueImageType *row = &image->types[type - 1];
    return row->kind == kind && row->element && row->element < type ? &image->types[row->element - 1] : NULL;
}

/* JSON inputs are pinned before the cold element lookup may run provider code. */
static XrtManagedHeader *native_dynamic_array_create(XrtExec *exec, const XrtValueImage *image, uint32_t type,
    bool json, const void *rows, size_t count, uint32_t source) {
    XrtJsonArrayInputs inputs = {0};
    XrtManagedStatus status = json ? xrt_array_json_inputs_pin(rows, count, &inputs) : XRT_MANAGED_OK;
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, source);
        return NULL;
    }
    XrtManagedHeader *made = NULL;
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status == XRT_STATUS_OK) {
        status = json ? xrt_array_backing_json_create_pinned(binding.ops, count, &inputs, &made) :
            xrt_array_backing_inline_create(binding.ops, rows, count, count, &made);
        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    }
    xrt_array_json_inputs_drop(&inputs);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_array_inline_create(const XrtValueImage *image, uint32_t type,
    const void *rows, size_t count, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    const XrtValueImageType *element = native_image_element(image, type, XRT_VALUE_ARRAY_INLINE);
    if (element && element->dynamic_owners) {
        bool json = xrt_value_image_json_scalar_shape(image, (uint32_t)(element - image->types));
        return native_dynamic_array_create(exec, image, type, json, rows, count, source);
    }
    XrtBoundInlineArray binding = native_inline_array(exec,image,type,source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_array_backing_inline_create(binding.ops,rows,count,count,&made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return made;
}
XRAY_API void xrt_native_array_inline_class_append(XrtPlace place,
    const XrtValueImage *image, uint32_t type, XrtManagedHeader *item, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    XRT_PROVEN(root && xrt_managed_frame_root(place.frame) == root, "a place belongs to the active root");
    (void)root;
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_array_backing_inline_class_append(place,
        binding.ops, binding.element, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_array_inline_aggregate_append(XrtPlace place,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    XRT_PROVEN(root && xrt_managed_frame_root(place.frame) == root, "a place belongs to the active root");
    (void)root;
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_array_backing_inline_aggregate_append(place,
        binding.ops, binding.element, row);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_array_inline_aggregate_set(XrtPlace place,
    const XrtValueImage *image, uint32_t type, int64_t index, const void *row, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    XRT_PROVEN(root && xrt_managed_frame_root(place.frame) == root, "a place belongs to the active root");
    (void)root;
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_array_backing_inline_aggregate_set(place, binding.ops, binding.element, index, row);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_array_inline_nested_set(XrtPlace place,
    const XrtValueImage *image, uint32_t type, int64_t index, XrtManagedHeader *item, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    XRT_PROVEN(root && xrt_managed_frame_root(place.frame) == root, "a place belongs to the active root");
    (void)root;
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_array_backing_inline_nested_set(place, binding.ops, index, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

static void native_array_json_edit(XrtPlace place, const XrtValueImage *image,
    uint32_t type, const void *row, bool setting, int64_t index, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(place.frame, source);
    if (!owner) return;
    const XrtValueImageType *element = native_image_element(image, type, XRT_VALUE_ARRAY_INLINE);
    XRT_PROVEN(row && element && xrt_value_image_json_scalar_shape(image, (uint32_t)(element - image->types)),
        "a JSON Array edit names a JSON scalar Array type and its row");
    (void)element;

    /* The pinned input survives a cold element lookup that runs provider code. */
    uint64_t snapshot[2];
    memcpy(snapshot, row, sizeof(snapshot));
    XrtJsonArrayInputs input = {0};
    XrtBoundInlineArray binding = {0};
    XrtManagedStatus status = xrt_array_json_inputs_pin(snapshot, 1, &input);
    if (status == XRT_MANAGED_OK) status = native_inline_array_lookup(owner->managed, image, type, &binding);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_json_edit_pinned(place, binding.ops, &input, setting, index);
    xrt_array_json_inputs_drop(&input);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_array_json_append(XrtPlace place,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    native_array_json_edit(place, image, type, row, false, 0, source);
}
XRAY_API void xrt_native_array_json_set(XrtPlace place,
    const XrtValueImage *image, uint32_t type, int64_t index, const void *row, uint32_t source) {
    native_array_json_edit(place, image, type, row, true, index, source);
}
XRAY_API const void *xrt_native_array_inline_at(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, int64_t index, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec,image,type,source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    const void *row = NULL;
    XrtManagedStatus status = xrt_array_backing_inline_at((const XrtArrayBacking *)owner,binding.element,index,&row);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return row;
}
static XrtManagedStatus native_class_lookup(struct XrtNativeValues *values, const XrtValueImage *image,
    uint32_t type, XrtBoundClass *binding) {
    if (values->state && values->state_image == image)
        return xrt_module_state_class(values->state, type, binding);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedStatus status = native_image_plans(values, image, (XrtManagedLease){0}, &plans);
    return status == XRT_MANAGED_OK ? xrt_value_image_class(plans, type, binding) : status;
}

/* A resumed callback uses the same task's frame root, even on another worker.
 * The parent may have unlinked its frame; its owning continuation still holds
 * both the original stable slot and the root's mutation domain. */
static XrtManagedRoot *native_current_frame_root(void) {
    XrtManagedRoot **current = native_frame_root_slot(xrt_value_root_active());
    return current ? *current : NULL;
}

XRAY_API XrtManagedStatus xrt_native_local_class_ref(const XrtValueImage *image, uint32_t type,
    XrtPlace place, XrtScopedFrameSlot *empty) {
    if (!empty || empty->owner || empty->root || empty->current || empty->busy ||
        !place.frame || place.external || place.nulls != XRT_PLACE_NONNULL || !image || !image->types ||
        !type || type > image->type_count || image->types[type - 1].kind != XRT_VALUE_CLASS ||
        image->types[type - 1].class_storage) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root = native_current_frame_root();
    if (!xrt_managed_root_has_active_frame(root, place.frame)) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation slot = {0};
    XrtManagedStatus status = xrt_managed_slot_location(place.frame, place.slot, &slot);
    if (status != XRT_MANAGED_OK) return status;
    if (!slot.owner || !*slot.owner) return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *execution = native_frame_execution_status(place.frame);
    if (!execution) return XRT_MANAGED_ARGUMENT;
    status = xrt_managed_domain_enter(slot);
    if (status != XRT_MANAGED_OK) return status;
    XrtBoundClass class = {0};
    status = native_class_lookup(execution->managed, image, type, &class);
    if (status == XRT_MANAGED_OK && !xrt_class_backing_assignable(*slot.owner, class.plan))
        status = XRT_MANAGED_ARGUMENT;
    xrt_managed_domain_leave(slot);
    if (status != XRT_MANAGED_OK) return status;
    *empty = (XrtScopedFrameSlot){.owner=slot.owner, .busy=slot.busy, .root=root, .current=native_current_frame_root};
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_local_class_ref_place(const XrtScopedFrameSlot *binding,
    XrtExternalOwner *turn, XrtPlace *output) {
    if (!output || !turn || !binding || binding->current != native_current_frame_root ||
        !binding->owner || !binding->root || binding->root != native_current_frame_root())
        return XRT_MANAGED_ARGUMENT;
    *turn = (XrtExternalOwner){.owner=binding->owner, .busy=binding->busy,
        .context=(void *)binding, .preflight=xrt_scoped_frame_slot_access};
    *output = (XrtPlace){.external=turn, .nulls=XRT_PLACE_NONNULL};
    return XRT_MANAGED_OK;
}

#include "xnative_connect.h"
#include "xnative_net_listener.h"
#include "xnative_buffer_storage.h"

/* Borrow the already bound plan without reopening the value root or image cache. */
static XrtManagedStatus native_class_bound_lookup(const XrtValueRoot *root, const XrtValueImage *image,
    uint32_t type, XrtBoundClass *binding) {
    XRT_PROVEN(root, "a bound class lookup runs inside an execution");
    XrtManagedStatus admitted = native_values_admit(root);
    if (admitted != XRT_MANAGED_OK) return admitted;
    XRT_PROVEN(root->managed, "a bound class lives in a prepared root");
    const struct XrtNativeValues *values = root->managed;
    if (values->state && values->state_image == image) return xrt_module_state_class(values->state, type, binding);
    NativeEnvironmentImage *head = atomic_load_explicit(&values->images, memory_order_acquire);
    const NativeEnvironmentImage *bound = find_environment_image(head, image, (XrtManagedLease){0});
    XRT_PROVEN(bound, "a bound class lookup finds its image already bound");
    return xrt_value_image_class(bound->plans, type, binding);
}

XR_FUNC XrtManagedStatus xrt_native_tls_context_plan(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, const XrtValuePlan **empty) {
    if (!image || !type || !owner || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (owner->ops != binding.ops || !xrt_tls_context_ops_match(owner->ops, binding.plan)) return XRT_MANAGED_ARGUMENT;
    *empty = binding.plan;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_native_net_conn_plan(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, const XrtValuePlan **empty) {
    XRT_PROVEN(image && type && owner && empty && !*empty, "a connection plan lookup fills an empty output");
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_connect_socket_binding_matches(binding) && xrt_class_backing_matches(owner, binding.plan),
        "a connection is an instance of its bound socket class");
    *empty = binding.plan;
    return XRT_MANAGED_OK;
}

static XrtBoundClass native_class(XrtExec *exec, const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    struct XrtNativeValues *values = native_values(exec, source);
    if (!values) return binding;
    XrtManagedStatus status = native_class_lookup(values, image, type, &binding);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return binding;
}

XR_FUNC XrtManagedStatus xrt_native_values_bound_class_plan(const XrtValueRoot *root,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan **empty) {
    XRT_PROVEN(empty && !*empty, "a bound class plan is delivered into an empty output");
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(root, image, type, &binding);
    if (status == XRT_MANAGED_OK) *empty = binding.plan;
    return status;
}
XRAY_API XrtManagedStatus xrt_native_net_connect_begin(XrtConnectWait *wait,
    const XrtNativeConnectCall *call, XrtManagedHeader **empty, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = {0};
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus ready = native_values_prepare_root(xrt_value_root_current(source), &values);
    if (ready == XRT_MANAGED_OK) ready = native_class_lookup(values, call->image, call->type, &binding);
    if (ready != XRT_MANAGED_OK) return ready;
    XrOsConnectStatus status;
    return xrt_native_connect_begin(call->address, call->port, call->deadline, binding, wait, empty, &status);
}

XRAY_API XrtManagedStatus xrt_native_net_connect_finish(XrtConnectWait *wait, XrtManagedHeader **empty) {
    XrOsConnectStatus status;
    return xrt_native_connect_finish(wait, empty, &status);
}

XRAY_API void xrt_native_net_conn_close(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_connect_socket_close(owner, binding.plan);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XRAY_API bool xrt_native_net_conn_shutdown(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t direction, uint32_t source) {
    XrtBoundClass binding = {0};
    bool shut_down = false;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_connect_socket_shutdown(owner, binding.plan, direction, &shut_down);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return shut_down;
}

XRAY_API bool xrt_native_net_conn_set_deadline(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t deadline, int64_t direction, uint32_t source) {
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(image, type, owner, &plan);
    bool changed = false;
    if (status == XRT_MANAGED_OK)
        status = xrt_connect_socket_set_deadline(owner, plan, deadline, direction, &changed);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return changed;
}

XRAY_API bool xrt_native_net_conn_is_tls(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    bool tls = 0;
    XrtManagedStatus status = xrt_connect_socket_is_tls(owner, binding.plan, &tls);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return tls;
}

XRAY_API int64_t xrt_native_net_conn_fd(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    int64_t descriptor = 0;
    XrtManagedStatus status = xrt_connect_socket_fd(owner, binding.plan, &descriptor);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return descriptor;
}

XRAY_API int64_t xrt_native_net_conn_last_code(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    int64_t code = 0;
    XrtManagedStatus status = xrt_connect_socket_last_code(owner, binding.plan, &code);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return code;
}

static XrtManagedHeader *native_host_file_opened(XrtHostFileOpen opened, XrtManagedHeader *made, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (opened.managed != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, opened.managed, source);
    else if (opened.host != XR_OS_IO_OK)
        (void)xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(opened.host), .source_id=source});
    return made;
}

static XrOsUdpPeer native_datagram_peer(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    XrOsUdpPeer peer = {0};
    if (exec->status == XRT_STATUS_OK) {
        XrtManagedStatus status = xrt_connect_socket_udp_peer(owner, binding.plan, &peer);
        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    }
    return peer;
}

XRAY_API int64_t xrt_native_net_udp_peer_port(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    return native_datagram_peer(image, type, owner, source).port;
}

XRAY_API void xrt_native_net_udp_peer_host(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    const XrOsUdpPeer peer = native_datagram_peer(image, type, owner, source);
    XrtExec *exec = xrt_exec_current();
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedHeader *host = xrt_native_string_create(peer.host, strlen(peer.host), source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_managed_slot_deliver(frame, slot, XRT_MANAGED_OK, host);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
}

XRAY_API int64_t xrt_native_net_conn_last_errno(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    int64_t error = 0;
    XrtManagedStatus status = xrt_connect_socket_last_errno(owner, binding.plan, &error);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return error;
}

XRAY_API XrtManagedHeader *xrt_native_host_file_open_write(uint32_t callable, const XrtNativeFileOpen *call,
    uint32_t source) {
    XRT_PROVEN(call && xr_native_host_shape(callable) == XR_NATIVE_HOST_FILE_OPEN_WRITE,
        "the compiler pairs a file open with its callable");
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, call->image, call->type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtHostFileOpen opened = xrt_host_file_open_current(binding, call->path, true, call->append, source, &made);
    return native_host_file_opened(opened, made, source);
}

static XrtBoundClass native_file_class(XrtExec *exec, const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = native_class(exec, image, type, source);
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtValuePlanSpec spec;
    XR_CHECK(exec->status || (xrt_value_plan_view(binding.plan, &spec) == XRT_MANAGED_OK &&
        spec.class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE), "the compiler names the File class");
#endif
    return binding;
}

static XrtManagedStatus native_host_optional_element_status(struct XrtNativeValues *values,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan **element) {
    const XrtModuleState *state = image == values->state_image ? values->state : NULL;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_capture_plan(values, image, state, (XrtManagedLease){0}, type, &plan);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec spec;
    const size_t owner = offsetof(XrtHostNullableOwner, owner);
    bool viewed = xrt_value_plan_view(plan, &spec) == XRT_MANAGED_OK;
    XRT_PROVEN(viewed && spec.kind == XRT_VALUE_NULLABLE &&
        spec.size == sizeof(XrtHostNullableOwner) && spec.alignment == _Alignof(XrtHostNullableOwner) &&
        spec.owned_count == 1 && spec.owned_offsets[0] == owner &&
        spec.nullable.tag_offset == offsetof(XrtHostNullableOwner, present) && spec.nullable.payload_offset == owner,
        "a host optional result type has the host nullable owner layout");
    (void)viewed; (void)owner;
    *element = spec.nullable.element;
    return XRT_MANAGED_OK;
}

static const XrtValuePlan *native_host_optional_element(XrtExec *exec, const XrtValueImage *image, uint32_t type,
    uint32_t source) {
    const XrtValuePlan *element = NULL;
    struct XrtNativeValues *values = native_values(exec, source);
    if (!values) return NULL;
    XrtManagedStatus status = native_host_optional_element_status(values, image, type, &element);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return element;
}

XR_FUNC XrtManagedStatus xrt_native_values_optional_element(const XrtValueRoot *root,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan **empty) {
    if (!root || !native_values_accepts_work(root) || !root->managed || !empty || *empty)
        return XRT_MANAGED_ARGUMENT;
    return native_host_optional_element_status(root->managed, image, type, empty);
}

XR_FUNC XrtManagedStatus xrt_native_tls_context_result_binding(const XrtValueImage *image, uint32_t type,
    XrtBoundClass *out) {
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus status = native_values_prepare_root(xrt_value_root_active(), &values);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlan *element = NULL;
    status = native_host_optional_element_status(values, image, type, &element);
    if (status != XRT_MANAGED_OK) return status;
    const uint32_t inner = image->types[type - 1].nullable_element;
    XrtBoundClass binding = {0};
    status = native_class_lookup(values, image, inner, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (binding.plan != element || !xrt_tls_context_ops_match(binding.ops, binding.plan))
        return XRT_MANAGED_ARGUMENT;
    *out = binding;
    return XRT_MANAGED_OK;
}

static void native_net_udp_open(const XrtNativeUdpBindCall *call, bool multicast, int64_t ttl,
    bool loopback, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (!call) { (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source); return; }
    const XrtValuePlan *element = native_host_optional_element(exec, call->image, call->result_type, source);
    if (exec->status != XRT_STATUS_OK) return;
    const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass binding = native_class(exec, call->image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    if (binding.plan != element) { (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source); return; }
    const XrtHostNullableSlots result = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtManagedStatus status = multicast ?
        xrt_net_udp_multicast_bind(&result, binding, call->address, call->port, ttl, loopback) :
        xrt_net_udp_bind(&result, binding, call->port, call->address);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
}

XRAY_API void xrt_native_net_udp_bind(const XrtNativeUdpBindCall *call, uint32_t source) {
    native_net_udp_open(call, false, 0, false, source);
}

XRAY_API void xrt_native_net_udp_multicast_bind(const XrtNativeUdpMulticastBindCall *call, uint32_t source) {
    if (!call) { (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source); return; }
    native_net_udp_open(&call->bind, true, call->ttl, call->loopback, source);
}

XRAY_API XrtManagedHeader *xrt_native_net_listen(const XrtNativeListenerCall *call, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (!call) { (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source); return NULL; }
    const XrtValuePlan *element = native_host_optional_element(exec, call->image, call->result_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass binding = native_class(exec, call->image, type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    if (binding.plan != element) { (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source); return NULL; }
    XrtListenerOptions options = {.port=call->port,.backlog=call->backlog,.force_ipv4=call->force_ipv4};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_listener_open(binding, options, source, &made);
    if (exec->status != XRT_STATUS_OK) return NULL;
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return made;
}

/* A borrowed value must use the execution's existing binding. Lookup
 * cannot allocate or create a replacement class identity on failure. */
static XrtBoundClass native_bound_class(XrtExec *exec, const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return binding;
}

static XrtManagedHeader *native_buffer_made(XrtManagedStatus status, XrtManagedHeader *made, uint32_t source) {
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_buffer_storage_allocate(const XrtValueImage *image, uint32_t type,
    uint32_t callable, int64_t length, int64_t alignment, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_buffer_storage_allocate(binding, callable, length, alignment, &made);
    return native_buffer_made(status, made, source);
}

XRAY_API XrtManagedHeader *xrt_native_buffer_storage_borrow_pointer(const XrtValueImage *image, uint32_t pointer_type,
    const XrtManagedHeader *owner, uint32_t storage_type, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass source_storage = native_bound_class(exec, image, storage_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtBoundClass pointer = native_class(exec, image, pointer_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_buffer_storage_borrow_pointer(pointer, owner, source_storage, &made);
    return native_buffer_made(status, made, source);
}

XRAY_API XrtManagedHeader *xrt_native_buffer_pointer_readonly(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source_type, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass input = native_bound_class(exec, image, source_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtBoundClass output = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_buffer_pointer_readonly(output, owner, input, &made);
    return native_buffer_made(status, made, source);
}

XRAY_API XrtManagedHeader *xrt_native_buffer_pointer_offset(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t offset, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_bound_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_buffer_pointer_offset(binding, owner, offset, &made);
    return native_buffer_made(status, made, source);
}

XRAY_API uint8_t xrt_native_buffer_pointer_load(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t offset, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_bound_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    uint8_t value = 0;
    XrtManagedStatus status = xrt_buffer_pointer_load(owner, binding, offset, &value);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return value;
}

XRAY_API void xrt_native_buffer_pointer_store(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t offset, uint8_t value, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_bound_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_buffer_pointer_store(owner, binding, offset, value);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
}

XRAY_API void xrt_native_buffer_pointer_copy(const XrtValueImage *image, uint32_t destination_type,
    const XrtManagedHeader *destination, uint32_t source_type, const XrtManagedHeader *source_pointer,
    int64_t length, bool overlapping, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass to = native_bound_class(exec, image, destination_type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtBoundClass from = native_bound_class(exec, image, source_type, source);
    if (exec->status != XRT_STATUS_OK) return;
    XrtManagedStatus status = xrt_buffer_pointer_copy(destination, to, source_pointer, from, length, overlapping);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
}

XRAY_API XrtManagedStatus xrt_native_buffer_readonly_window(const XrtValueImage *image, const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, uint32_t storage_type, uint32_t source) {
    (void)source;
    XrtBoundClass storage = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, storage_type, &storage);
    return status == XRT_MANAGED_OK ? xrt_buffer_storage_readonly_window(home, owner, storage) : status;
}

XRAY_API XrtManagedStatus xrt_native_buffer_mutable_window(const XrtValueImage *image, const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, uint32_t storage_type, const XrtManagedHeader *pointer, uint32_t pointer_type,
    int64_t length, uint32_t source) {
    (void)source;
    XrtBoundClass storage = {0}, ptr = {0};
    XrtValueRoot *root = xrt_value_root_active();
    XrtManagedStatus status = native_class_bound_lookup(root, image, storage_type, &storage);
    if (status == XRT_MANAGED_OK) status = native_class_bound_lookup(root, image, pointer_type, &ptr);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_buffer_storage_mutable_window(home, owner, storage, pointer, ptr, length);
}

XRAY_API int64_t xrt_native_buffer_storage_length(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_bound_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    int64_t length = 0;
    XrtManagedStatus status = xrt_buffer_storage_length(owner, binding, &length);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return length;
}

XRAY_API uint8_t xrt_native_buffer_storage_resize(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t length, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_bound_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    bool resized = false;
    XrtManagedStatus status = xrt_buffer_storage_resize(owner, binding, length, &resized);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return resized;
}

XRAY_API int64_t xrt_native_net_listener_fd(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    int64_t descriptor = 0;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_fd(owner, binding.plan, &descriptor);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return descriptor;
}

XRAY_API int64_t xrt_native_net_listener_port(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    int64_t port = 0;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_port(owner, binding.plan, &port);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return port;
}

XRAY_API int64_t xrt_native_net_listener_last_code(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    int64_t code = 0;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_last_code(owner, binding.plan, &code);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return code;
}

XRAY_API int64_t xrt_native_net_listener_last_errno(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    int64_t error = 0;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_last_errno(owner, binding.plan, &error);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return error;
}

XRAY_API void xrt_native_net_listener_close(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_close(owner, binding.plan);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XRAY_API bool xrt_native_net_accept_deadline(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t deadline, uint32_t source) {
    XrtBoundClass binding = {0};
    bool result = false;
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_listener_set_deadline(owner, binding.plan, deadline, &result);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return result;
}

XRAY_API XrtManagedStatus xrt_native_net_accept_begin(XrtAcceptWait *wait,
    const XrtNativeNetAcceptCall *call, XrtManagedHeader **empty, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *element = NULL;
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus status = native_values_prepare_root(xrt_value_root_current(source), &values);
    if (status == XRT_MANAGED_OK)
        status = native_host_optional_element_status(values, call->image, call->result_type, &element);
    if (status != XRT_MANAGED_OK) return status;
    uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass connection = {0}, listener = {0};
    status = native_class_lookup(values, call->image, type, &connection);
    if (status != XRT_MANAGED_OK) return status;
    if (connection.plan != element) return XRT_MANAGED_ARGUMENT;
    status = native_class_bound_lookup(xrt_value_root_active(), call->image, call->listener_type, &listener);
    if (status != XRT_MANAGED_OK) return status;
    XrtNativeAcceptCall request = {.listener=call->listener,.listener_plan=listener.plan,.connection=connection};
    status = xrt_listener_deadline(call->listener, listener.plan, &request.deadline_ms);
    XrOsAcceptResult result;
    if (status == XRT_MANAGED_OK) status = xrt_native_accept_begin(&request, wait, &result, empty);
    return status;
}

XRAY_API XrtManagedStatus xrt_native_net_accept_finish(XrtAcceptWait *wait, XrtManagedHeader **empty) {
    XrOsAcceptResult result;
    return xrt_native_accept_finish(wait, &result, empty);
}

XRAY_API XrtManagedHeader *xrt_native_host_file_open_read(uint32_t callable, const XrtNativeFileOpenRead *call,
    uint32_t source) {
    uint32_t native_class_id = xr_native_host_path_result_class(callable);
    XRT_PROVEN(call && native_class_id && xrt_backing_string_matches(call->path),
        "the compiler pairs a path query with its callable and a String path");
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class_id == XR_NATIVE_DECLARATION_FILE_STORAGE ?
        native_file_class(exec, call->image, call->type, source) : native_class(exec, call->image, call->type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    const XrtValuePlan *element = native_host_optional_element(exec, call->image, call->result_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XRT_PROVEN(element == binding.plan, "the optional result holds the queried class");
    (void)element;
    XrtManagedHeader *made = NULL;
    if (native_class_id == XR_NATIVE_DECLARATION_FILE_STAT) {
        XrtHostStatResult stat = xrt_host_stat_result(binding, call->path, source, &made);
        if (stat.host != XR_OS_IO_OK)
            (void)xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(stat.host), .source_id=source});
        else if (stat.managed != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, stat.managed, source);
        return made;
    }
    XrtHostFileOpen opened = xrt_host_file_open_current(binding, (const XrtStringBacking *)call->path,
        false, false, source, &made);
    return native_host_file_opened(opened, made, source);
}

XRAY_API XrtManagedHeader *xrt_native_host_file_read(uint32_t callable, const XrtNativeFileRead *call,
    uint32_t source) {
    XRT_PROVEN(call && xr_native_host_shape(callable) == XR_NATIVE_HOST_FILE_READ,
        "the compiler pairs a file read with its callable");
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_file_class(exec, call->image, call->type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    const XrtValuePlan *optional = native_host_optional_element(exec, call->image, call->result_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtValuePlanSpec element;
    XR_CHECK(xrt_class_backing_matches(call->file, binding.plan) &&
        xrt_value_plan_view(optional, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_ARRAY_U8,
        "a file read takes a File and yields optional bytes");
#endif
    (void)optional;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, source);
        return NULL;
    }
    XrtManagedHeader *made = NULL;
    XrtHostFileRead read = xrt_host_file_read(binding, call->file, types, call->max_bytes, source, &made);
    if (read.managed != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, read.managed, source);
    else if (read.host != XR_OS_IO_OK)
        (void)xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(read.host), .source_id=source});
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_host_optional_string_query(uint32_t callable,
    const XrtNativeHostStringLookup *call, uint32_t source) {
    XRT_PROVEN(call && xr_native_host_shape(callable) == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY,
        "the compiler pairs a host String query with its call record");
    XrtExec *exec = xrt_exec_current();
    const XrtValuePlan *optional = native_host_optional_element(exec, call->image, call->result_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtValuePlanSpec element;
    XR_CHECK(xrt_value_plan_view(optional, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_STRING,
        "a host String query yields an optional String");
#endif
    (void)optional;
    XrtManagedHeader *made = NULL;
    XrtHostStringLookup result = xrt_host_optional_string_lookup(callable, call->name, source, &made);
    if (result.managed != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, result.managed, source);
    else if (result.host != XR_OS_IO_OK)
        (void)xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(result.host),.source_id=source});
    else return made;
    XR_DCHECK(!made, "a failed host lookup publishes no owner");
    return NULL;
}

XRAY_API XrtManagedHeader *xrt_native_os_loadavg(const XrtValueImage *image, uint32_t result_type, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    const XrtValuePlan *optional = native_host_optional_element(exec, image, result_type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtValuePlanSpec element;
    XRT_PROVEN(xrt_value_plan_view(optional, &element) ==
        XRT_MANAGED_OK && element.kind == XRT_VALUE_ARRAY_F64, "load average yields an optional f64 Array");

    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) {
        (void)xrt_fail_status(exec, XR_XIR_VALUE_CANCELLED, source);
        return NULL;
    }
    XrOsLoadAverages reading;
    XrOsIoStatus host = xr_os_io_loadavg(&reading);
    if (host != XR_OS_IO_OK) {
        (void)xrt_fail_status(exec, xrt_host_io_failure(host), source);
        return NULL;
    }
    XrtManagedHeader *made = NULL;
    if (reading.available) {
        const XrtBackingTypes *types = NULL;
        XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        const size_t count = sizeof(reading.values) / sizeof(reading.values[0]);
        if (status == XRT_MANAGED_OK)
            status = xrt_array_backing_f64_create(types, reading.values, count, count, &made);
        if (status != XRT_MANAGED_OK) {
            (void)xrt_fail_managed(exec, status, source);
            return NULL;
        }
    }
    if (control && !control->current(control->context)) {
        xrt_managed_drop(made);
        (void)xrt_fail_status(exec, XR_XIR_VALUE_CANCELLED, source);
        return NULL;
    }
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_host_text_result(uint32_t callable, const XrtNativeHostTextResult *call,
    uint32_t source) {
    XRT_PROVEN(call && xrt_backing_string_matches(call->operand), "a host text query takes a String operand");
    XrtExec *exec = xrt_exec_current();
    const bool directory = callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR;
    const XrtValuePlan *optional = native_host_optional_element(exec, call->image, call->result_type, source);
    XrtBoundClass path = {0};
    if ((directory || callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE) && exec->status == XRT_STATUS_OK) {
        const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
        XRT_PROVEN(xrt_value_image_io_path_shape(call->image, type), "a temporary path query yields a Path");
        path = native_class(exec, call->image, type, source);
        XRT_PROVEN(exec->status != XRT_STATUS_OK || path.plan == optional,
            "the Path class is the optional element");
    }
    if (exec->status != XRT_STATUS_OK) return NULL;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtValuePlanSpec element;
    XR_CHECK(directory || callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE ||
        (xrt_value_plan_view(optional, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_STRING),
        "a host text query yields an optional String");
#endif
    (void)optional;
    XrtManagedHeader *made = NULL;
    if (callable == XR_NATIVE_CALLABLE_IO_READLINK || callable == XR_NATIVE_CALLABLE_IO_REALPATH) {
        bool follow = callable == XR_NATIVE_CALLABLE_IO_REALPATH;
        (void)xrt_execution_link_result(exec, call->operand, follow, source, &made);
        return made;
    }
    XRT_PROVEN(callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR || callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE,
        "the remaining host text queries create temporary paths");
    /* A platform without the creation primitive leaves the validated empty
     * optional; the receiving binding is still required, so nothing is
     * published before it exists. */
    if (xr_os_io_temp_mode(directory) == XR_OS_TEMP_UNAVAILABLE) return NULL;
    (void)xrt_execution_temp_path(exec, call->operand, directory, &path, false, source, &made);
    return made;
}

XRAY_API bool xrt_os_identity(uint32_t callable, uint32_t source, int64_t *payload) {
    XRT_PROVEN(payload && xr_native_host_shape(callable) == XR_NATIVE_HOST_IDENTITY_QUERY,
        "the compiler pairs an identity query with its callable");
    XrOsOptionalI64 identity = {0};
    XrOsIoStatus status = callable == XR_NATIVE_CALLABLE_OS_UID ?
        xr_os_io_uid(&identity) : xr_os_io_gid(&identity);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return false;
    }
    *payload = identity.present ? identity.value : 0;
    return identity.present;
}

XRAY_API int64_t xrt_os_total_memory(uint32_t source) {
    (void)xrt_value_root_current(source);
    int64_t bytes;
    XrOsIoStatus status = xr_os_io_total_memory(&bytes);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return 0;
    }
    return bytes;
}

typedef struct NativeSystemCall {
    XrtValueRoot *root;
    XrtBillingOwner *billing;
    SystemQuerySpill *pending;
    XrOsSystemOwner local;
} NativeSystemCall;

static XrOsSystemOwner *native_system_owner(NativeSystemCall *call, bool owns_handle, uint32_t source) {
    call->root = xrt_value_root_current(source);
    if (!owns_handle) return &call->local;
    /* Prepare independently owned storage before the provider acquires its
     * right or handle. Returning a failed close must not require allocation. */
    XRT_PROVEN(!call->root->implicit, "a handle-owning system query runs inside an owned execution");
    XrtManagedStatus status = xrt_native_values_prepare(call->root, &call->billing);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(call->billing, sizeof(*call->pending), &storage);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return NULL;
    }
    call->pending = storage;
    *call->pending = (SystemQuerySpill){0};
    return &call->pending->owner;
}

static void native_system_owner_finish(NativeSystemCall *call, XrOsIoStatus status) {
    SystemQuerySpill *pending = call->pending;
    XR_CHECK(!call->local.handle && (!pending || status != XR_OS_IO_OK || !pending->owner.handle),
        "a successful system operation owns no native handle");
    if (!pending) return;
    if (!pending->owner.handle) {
        xrt_managed_metadata_free(call->billing, pending, sizeof(*pending));
        return;
    }
    struct XrtNativeValues *values = call->root->managed;
    xrt_billing_finalizer_register(call->billing);
    xr_lock_acquire(&values->spill_lock);
    pending->next = values->pending_system_queries;
    values->pending_system_queries = pending;
    xr_lock_release(&values->spill_lock);
}

static int64_t native_system_query(uint32_t source, bool parent_process) {
#if defined(XR_OS_WINDOWS)
    const bool owns_handle = parent_process;
#elif defined(XR_OS_MACOS)
    const bool owns_handle = !parent_process;
#else
    const bool owns_handle = false;
#endif
    NativeSystemCall call = {0};
    XrOsSystemOwner *owner = native_system_owner(&call, owns_handle, source);
    if (!owner) return 0;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    int64_t result = 0;
    XrOsIoStatus status;
    if (parent_process) {
        status = xr_os_io_ppid(owner, control ? control->context : NULL,
            control ? control->current : NULL, &result);
    } else {
        status = !control || control->current(control->context) ?
            xr_os_io_free_memory(owner, &result) : XR_OS_IO_CANCELLED;
    }
    native_system_owner_finish(&call, status);
    if (status == XR_OS_IO_OK && control && !control->current(control->context)) status = XR_OS_IO_CANCELLED;
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return 0;
    }
    return result;
}

XRAY_API int64_t xrt_os_free_memory(uint32_t source) {
    return native_system_query(source, false);
}
XRAY_API int64_t xrt_os_getpid(uint32_t source) {
    (void)xrt_value_root_current(source);
    return xr_proc_self_pid();
}
XRAY_API int64_t xrt_os_ppid(uint32_t source) {
    return native_system_query(source, true);
}

XRAY_API bool xrt_os_kill(int64_t pid, int64_t signal, uint32_t source) {
#if defined(XR_OS_WINDOWS)
    const bool owns_handle = true;
#else
    const bool owns_handle = false;
#endif
    NativeSystemCall call = {0};
    XrOsSystemOwner *owner = native_system_owner(&call, owns_handle, source);
    if (!owner) return false;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    bool result;
    XrOsIoStatus status = xr_os_io_kill(owner, pid, signal, control ? control->context : NULL,
        control ? control->current : NULL, &result);
    native_system_owner_finish(&call, status);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return false;
    }
    return result;
}

XRAY_API double xrt_os_uptime(uint32_t source) {
    (void)xrt_value_root_current(source);
    double seconds;
    XrOsIoStatus status = xr_os_io_uptime(&seconds);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return 0.0;
    }
    return seconds;
}

XRAY_API int64_t xrt_native_host_directory_open(const XrtManagedHeader *path, uint32_t source) {
    XRT_PROVEN(xrt_backing_string_matches(path), "a directory opens at a String path");
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    int64_t token = 0;
    XrOsIoStatus status = xrt_host_directory_open((XrOsPathSpan){text->bytes, text->length}, &token);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return 0;
    }
    return token;
}

typedef enum NativeDirectoryFailureKind {
    NATIVE_DIRECTORY_PREPARE = 1, NATIVE_DIRECTORY_NEXT, NATIVE_DIRECTORY_CLOSE, NATIVE_DIRECTORY_POLL,
    NATIVE_DIRECTORY_ALLOCATION
} NativeDirectoryFailureKind;
_Static_assert(XR_OS_IO_CLOCK_FAILURE <= UINT8_MAX && XRT_MANAGED_DUPLICATE_KEY <= UINT8_MAX,
    "directory status preserves both complete status domains");

static XrtNativeDirectoryStatus directory_status(uint32_t source, NativeDirectoryFailureKind kind,
    XrOsIoStatus host, XrtManagedStatus managed) {
    return (uint64_t)kind << 48 | (uint64_t)managed << 40 | (uint64_t)host << 32 | source;
}

static NativeDirectoryFailureKind directory_status_kind(XrtNativeDirectoryStatus status) {
    return (NativeDirectoryFailureKind)(status >> 48);
}

static XrXirValueStatus directory_diagnostic(XrtNativeDirectoryStatus status) {
    NativeDirectoryFailureKind kind = directory_status_kind(status);
    XrOsIoStatus host = (XrOsIoStatus)((status >> 32) & 0xffu);
    XrtManagedStatus managed = (XrtManagedStatus)((status >> 40) & 0xffu);
    XR_CHECK(host <= XR_OS_IO_CLOCK_FAILURE && managed <= XRT_MANAGED_DUPLICATE_KEY &&
        (((kind == NATIVE_DIRECTORY_PREPARE || kind == NATIVE_DIRECTORY_ALLOCATION) &&
          host == XR_OS_IO_OK && managed != XRT_MANAGED_OK) ||
         (kind == NATIVE_DIRECTORY_NEXT && ((host == XR_OS_IO_OK || host == XR_OS_IO_END) == (managed != XRT_MANAGED_OK))) ||
         (kind == NATIVE_DIRECTORY_CLOSE && host == XR_OS_IO_BAD_ARGUMENT && managed == XRT_MANAGED_OK) ||
         (kind == NATIVE_DIRECTORY_POLL && host == XR_OS_IO_CANCELLED && managed == XRT_MANAGED_OK)),
        "directory diagnostics use a real operation failure");
    return managed == XRT_MANAGED_OK ? xrt_host_io_failure(host) : xrt_managed_value_status(managed);
}

static XrtManagedStatus directory_next_prepare(XrtValueRoot *execution, const XrtNativeDirectoryNext *call,
    XrtManagedHeader **empty, const XrtBackingTypes **types) {
    XRT_PROVEN(call && empty && !*empty && xrt_native_values_existing_root(execution),
        "a directory read runs inside its activation into an empty output");
    const XrtValuePlan *element = NULL;
    XrtManagedStatus status = native_host_optional_element_status(execution->managed, call->image,
        call->result_type, &element);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec spec;
    bool viewed = xrt_value_plan_view(element, &spec) == XRT_MANAGED_OK;
    XRT_PROVEN(viewed && spec.kind == XRT_VALUE_STRING, "a directory entry is an optional String");
    (void)viewed;
    return xrt_native_values_backings(execution, types);
}

XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_next_checked(const XrtNativeDirectoryNext *call,
    uint32_t source, XrtManagedHeader **empty) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = directory_next_prepare(xrt_value_root_current(source), call, empty, &types);
    if (status != XRT_MANAGED_OK) return directory_status(source, NATIVE_DIRECTORY_PREPARE, XR_OS_IO_OK, status);

    XrtHostDirectoryName name = {0};
    XrOsIoStatus host = xrt_host_directory_next(call->token, &name);
    if (host != XR_OS_IO_OK && host != XR_OS_IO_END)
        return directory_status(source, NATIVE_DIRECTORY_NEXT, host, XRT_MANAGED_OK);
    if (host == XR_OS_IO_END) return 0;
    status = xrt_string_backing_create(types, name.text.bytes, name.text.length, 0, empty);
    xrt_host_directory_name_drop(&name);
    return status == XRT_MANAGED_OK ? 0 : directory_status(source, NATIVE_DIRECTORY_NEXT, host, status);
}

XRAY_API XrtManagedHeader *xrt_native_host_directory_next(const XrtNativeDirectoryNext *call, uint32_t source) {
    XRT_PROVEN(call, "a directory read has its call record");
    XrtExec *exec = xrt_exec_current();
    (void)native_values(exec, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtNativeDirectoryStatus status = xrt_native_host_directory_next_checked(call, source, &made);
    if (status) (void)xrt_fail_status(exec, directory_diagnostic(status), source);
    return made;
}

XRAY_API bool xrt_native_host_directory_close(int64_t token, uint32_t source) {
    bool closed = false;
    XrOsIoStatus status = xrt_host_directory_close(token, &closed);
    if (status != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(status), source);
        return false;
    }
    return closed;
}

XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_cleanup_close_checked(int64_t token, uint32_t source) {
    bool closed = false;
    XrOsIoStatus status = xrt_host_directory_cleanup_close(token, &closed);
    return status == XR_OS_IO_OK ? 0 : directory_status(source, NATIVE_DIRECTORY_CLOSE, status, XRT_MANAGED_OK);
}

XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_cleanup_poll_checked(uint32_t source) {
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    return control && !control->current(control->context) ?
        directory_status(source, NATIVE_DIRECTORY_POLL, XR_OS_IO_CANCELLED, XRT_MANAGED_OK) : 0;
}

XRAY_API void xrt_native_host_directory_cleanup_close(int64_t token, uint32_t source) {
    XrtNativeDirectoryStatus status = xrt_native_host_directory_cleanup_close_checked(token, source);
    if (status) (void)xrt_fail_value(xrt_exec_current(), (XrtValueFailure){
        .status=directory_diagnostic(status),.source_id=source,.directory_primary=status});
}

XRAY_API void xrt_native_host_directory_cleanup_poll(uint32_t source) {
    XrtNativeDirectoryStatus status = xrt_native_host_directory_cleanup_poll_checked(source);
    if (status) (void)xrt_fail_value(xrt_exec_current(), (XrtValueFailure){
        .status=directory_diagnostic(status),.source_id=source,.directory_primary=status});
}

static XrtStatus directory_failure(XrtExec *exec, XrtNativeDirectoryStatus primary,
    XrtNativeDirectoryStatus secondary) {
    uint32_t source = (uint32_t)primary, close_source = (uint32_t)secondary;
    XR_CHECK(source && (!secondary || (close_source && directory_status_kind(secondary) == NATIVE_DIRECTORY_CLOSE &&
        (directory_status_kind(primary) == NATIVE_DIRECTORY_PREPARE || directory_status_kind(primary) == NATIVE_DIRECTORY_NEXT ||
         directory_status_kind(primary) == NATIVE_DIRECTORY_ALLOCATION))),
        "only an in-flight directory operation can carry a secondary close failure");
    if (secondary) (void)directory_diagnostic(secondary);
    return xrt_fail_value(exec, (XrtValueFailure){.status=directory_diagnostic(primary),.source_id=source,
        .directory_close_source_id=close_source,.directory_primary=primary,.directory_secondary=secondary});
}

XRAY_API void xrt_native_host_directory_cleanup_fail(XrtNativeDirectoryStatus primary,
    XrtNativeDirectoryStatus secondary) {
    (void)directory_failure(xrt_exec_current(), primary, secondary);
}

XRAY_API XrtStatus xrt_fail_managed_with_directory(XrtExec *exec, XrtManagedStatus status,
    uint32_t source, XrtNativeDirectoryStatus close) {
    if (!close) return xrt_fail_managed(exec, status, source);
    return directory_failure(exec,
        directory_status(source, NATIVE_DIRECTORY_ALLOCATION, XR_OS_IO_OK, status), close);
}

XRAY_API XrtManagedHeader *xrt_native_host_file_standard(uint32_t callable,
    const XrtValueImage *image, uint32_t type, int64_t stream, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_STANDARD) {
        (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source);
        return NULL;
    }
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_host_file_standard(binding, stream, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return made;
}

XRAY_API bool xrt_native_host_file_flush(uint32_t callable, const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_FLUSH) {
        (void)xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source);
        return false;
    }
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return false;
    bool flushed = false;
    XrOsIoStatus status = xrt_host_file_flush(binding, owner, &flushed, source);
    if (status != XR_OS_IO_OK) (void)xrt_fail_status(exec, xrt_host_io_failure(status), source);
    return flushed;
}

XRAY_API bool xrt_native_host_file_close(uint32_t callable, const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XRT_PROVEN(xr_native_host_shape(callable) == XR_NATIVE_HOST_FILE_CLOSE, "the compiler pairs a close with its callable");
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    bool closed = false;
    XrtManagedStatus status = xrt_host_file_close(binding, owner, &closed);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return closed;
}

XRAY_API int64_t xrt_native_host_file_write(uint32_t callable, const XrtNativeFileWrite *call, uint32_t source) {
    XRT_PROVEN(call, "a file write has its call record");
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec, call->image, call->type, source);
    if (exec->status != XRT_STATUS_OK) return 0;
    int64_t count = 0;
    XrtHostFileWriteInput input = {call->file, call->data, call->offset};
    XrOsIoStatus status = xrt_host_file_write(binding, xr_native_host_shape(callable), input, &count, source);
    if (status != XR_OS_IO_OK)
        (void)xrt_fail_value(exec, (XrtValueFailure){.status=xrt_host_io_failure(status), .source_id=source});
    return count;
}
static XrtBoundClass native_class_for_borrowed_frame(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtValueRoot *owner = native_frame_execution(frame, source);
    if (!owner) return binding;
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return binding;
    }
    /* Generated inputs borrow from this execution. Cold image
     * allocation must not retire the receiving execution's frame. */
    status = native_class_lookup(owner->managed, image, type, &binding);
    xrt_managed_domain_leave(guard);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return binding;
}
XRAY_API void xrt_native_protected_owner_create(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, XrtValueKind kind, XrtManagedHeader *initial, uint32_t source) {
    XrtBoundClass binding = native_class_for_borrowed_frame(frame, slot, image, type, source);
    if (!binding.ops) return;
    XrtManagedStatus status = xrt_protected_owner_create(frame, slot, binding.ops, kind, initial);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
static XrtManagedStatus protected_owner_read_into(XrtManagedFrame *frame, size_t slot,
    XrtManagedHeader *storage, XrtValueKind kind) {
    XrtManagedHeader *value = NULL;
    XrtManagedStatus status = xrt_protected_owner_snapshot(storage, kind, &value);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_replace(frame, slot, &value);
    xrt_managed_drop(value);
    return status;
}
XRAY_API void xrt_native_protected_owner_read(XrtManagedFrame *frame, size_t slot, XrtManagedHeader *storage,
    XrtValueKind kind, uint32_t source) {
    XrtManagedStatus status = protected_owner_read_into(frame, slot, storage, kind);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XRAY_API XrtManagedHeader *xrt_native_class_create(const XrtValueImage *image, uint32_t type, const void *row,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass binding = native_class(exec,image,type,source);
    XrtManagedHeader *instance = NULL;
    if (binding.ops) {
        XrtManagedStatus status = xrt_class_create(binding.ops,row,&instance);
        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec,status,source);
    }
    return instance;
}

XRAY_API void xrt_native_protected_i64_create(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, int64_t initial, uint32_t source) {
    XrtBoundClass binding = native_class(xrt_exec_current(), image, type, source);
    if (!binding.ops) return;
    XrtManagedStatus status = xrt_protected_i64_create(frame, slot, binding.ops, initial);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

static XrtManagedStatus protected_i64_snapshot(XrtManagedHeader *owner, int64_t *output) {
    XrtProtectedI64Read claim = {0};
    XrtManagedStatus status = xrt_protected_i64_begin_read(owner, &claim);
    if (status == XRT_MANAGED_OK) {
        *output = *claim.value;
        xrt_protected_i64_end_read(&claim);
    }
    return status;
}

XRAY_API int64_t xrt_native_protected_i64_read(XrtManagedHeader *owner, uint32_t source) {
    int64_t result = 0;
    XrtManagedStatus status = protected_i64_snapshot(owner, &result);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return result;
}

typedef struct XrtCheckedCapture {
    XrtManagedFrame *frame;
    size_t staged, destination;
    const XrtValueImage *image;
    uint32_t type;
    const void *row;
    uint32_t source;
} XrtCheckedCapture;

static void capture_class_turn(void *context) {
    const XrtCheckedCapture *capture = context;
    if (!xrt_value_image_capture_class(capture->image, capture->type) &&
        !xrt_value_image_exec_result_class(capture->image, capture->type)) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, capture->source);
        return;
    }
    XrtManagedHeader *made = xrt_native_class_create(capture->image, capture->type, capture->row, capture->source);
    if (!made) return;
    XrtManagedStatus status = xrt_managed_slot_deliver(capture->frame, capture->destination, XRT_MANAGED_OK, made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, capture->source);
}

XRAY_API bool xrt_native_capture_class_create_checked(XrtManagedFrame *frame, size_t staged, size_t result,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    XrtCheckedCapture capture = {frame, staged, result, image, type, row, source};
    return xrt_native_pipe_call_checked(capture_class_turn, &capture, source);
}

XRAY_API const void *xrt_native_class_field(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t field, uint32_t source) {
    XrtBoundClass binding = native_bound_class(xrt_exec_current(), image, type, source);
    if (!binding.plan) return NULL;
    const XrtValuePlan *field_type = NULL;
    const void *bytes = NULL;
    XrtManagedStatus status = xrt_class_field_borrow(owner,binding.plan,field,&field_type,&bytes);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status,source);
    return bytes;
}
static XrtManagedStatus class_atomic_cell(const XrtManagedHeader *owner, const XrtValuePlan *plan,
    uint32_t field, XrtValueKind kind, XrtManagedHeader **output) {
    const XrtValuePlan *selected = NULL;
    const void *location = NULL;
    XrtManagedStatus status = xrt_class_field_borrow(owner, plan, field, &selected, &location);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec shape;
    bool viewed = xrt_value_plan_view(selected, &shape) == XRT_MANAGED_OK;
    XRT_PROVEN(viewed && shape.kind == kind && shape.size == sizeof(XrtManagedHeader *),
        "an atomic class field holds one cell handle of its kind");
    (void)viewed;
    XrtManagedHeader *cell = NULL;
    memcpy(&cell, location, sizeof(cell));
    XRT_PROVEN(xrt_native_atomic_matches(cell, kind), "an atomic class field holds a cell of its kind");
    *output = cell;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_class_atomic_i64_rmw(const XrtManagedHeader *owner,
    const XrtValuePlan *plan, uint32_t field, int64_t operand, bool subtract, uint32_t order, uint32_t source, int64_t *previous) {
    XRT_PROVEN(previous && order <= XR_ORDER_SEQ_CST, "atomic operands are proven by the verifier");
    XrtManagedHeader *cell = NULL;
    XrtManagedStatus status = class_atomic_cell(owner, plan, field, XRT_VALUE_ATOMIC_I64, &cell);
    if (status == XRT_MANAGED_OK)
        *previous = xrt_native_atomic_i64_rmw(cell, operand, subtract ? XRT_ATOMIC_I64_SUB : XRT_ATOMIC_I64_ADD, order, source);
    return status;
}

XR_FUNC XrtManagedStatus xrt_class_atomic_release_borrow(const XrtManagedHeader *owner,
    const XrtValuePlan *plan, uint32_t nested, uint32_t field, bool counted, XrtManagedHeader **cell) {
    XRT_PROVEN(owner && plan && cell && !*cell, "a cleanup cell borrow fills an empty output");
    if (nested) {
        const void *location = NULL;
        const XrtValuePlan *selected = NULL;
        XrtManagedStatus status = xrt_class_field_borrow(owner, plan, nested - 1, &selected, &location);
        XrtValuePlanSpec shape;
        if (status != XRT_MANAGED_OK) return status;
        bool viewed = xrt_value_plan_view(selected, &shape) == XRT_MANAGED_OK;
        XRT_PROVEN(viewed && shape.kind == XRT_VALUE_CLASS && !shape.class_storage && shape.size == sizeof(owner),
            "a nested cleanup field holds a class reference");
        (void)viewed;
        memcpy(&owner, location, sizeof(owner));
        plan = selected;
    }
    return class_atomic_cell(owner, plan, field, counted ? XRT_VALUE_ATOMIC_I64 : XRT_VALUE_ATOMIC_BOOL, cell);
}

/* Both forms borrow a verified immutable atomic cell. Its managed layout
 * also travels through the VM and suspended Task guard until retirement. */
XR_FUNC void xrt_atomic_guard_release(XrtManagedHeader *cell, uint32_t source) {
    if (xrt_native_atomic_matches(cell, XRT_VALUE_ATOMIC_I64))
        (void)xrt_native_atomic_i64_rmw(cell, 1, XRT_ATOMIC_I64_SUB, XR_ORDER_ACQUIRE_RELEASE, source);
    else xrt_native_atomic_bool_store(cell, false, XR_ORDER_RELEASE, source);
}

XR_FUNC XrtManagedStatus xrt_class_atomic_release(const XrtManagedHeader *owner,
    const XrtValuePlan *plan, uint32_t nested, uint32_t field, bool counted, uint32_t source) {
    XrtManagedHeader *cell = NULL;
    XrtManagedStatus status = xrt_class_atomic_release_borrow(owner, plan, nested, field, counted, &cell);
    if (status == XRT_MANAGED_OK) xrt_atomic_guard_release(cell, source);
    return status;
}
XRAY_API void xrt_native_cleanup_class_bool_clear(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t nested, uint32_t field, uint32_t source) {
    XrtBoundClass binding = native_bound_class(xrt_exec_current(), image, type, source);
    if (!binding.plan) return;
    XrtManagedStatus status = xrt_class_atomic_release(owner, binding.plan, nested, field, false, source);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_cleanup_class_read_release(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t nested, uint32_t field, uint32_t source) {
    XrtBoundClass binding = native_bound_class(xrt_exec_current(), image, type, source);
    if (!binding.plan) return;
    XrtManagedStatus status = xrt_class_atomic_release(owner, binding.plan, nested, field, true, source);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

/* A managed receiver pins the verified immutable slot throughout the access. */
XR_FUNC XrtManagedStatus xrt_class_protected_slot_borrow(const XrtManagedHeader *receiver, const XrtValuePlan *plan,
    uint32_t field, XrtManagedHeader **slot) {
    if (!slot || *slot) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *selected = NULL;
    const void *location = NULL;
    XrtManagedStatus status = xrt_class_field_borrow(receiver, plan, field, &selected, &location);
    XrtValuePlanSpec shape;
    if (status != XRT_MANAGED_OK) return status;
    if (xrt_value_plan_view(selected, &shape) != XRT_MANAGED_OK || shape.kind != XRT_VALUE_CLASS ||
        shape.class_storage != XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE || shape.size != sizeof(*slot))
        return XRT_MANAGED_ARGUMENT;
    memcpy(slot, location, sizeof(*slot));
    return *slot ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}

/* Failure before publishing a snapshot exits the same logical lock scope. */
static XrtManagedStatus guarded_snapshot_finish(XrtManagedStatus status, const XrtManagedHeader *receiver,
    const XrtValuePlan *plan, uint32_t release_field, uint32_t nested, bool counted, uint32_t source) {
    if (status == XRT_MANAGED_OK) return status;
    bool mask = xrt_native_task_mask_cleanup();
    XR_CHECK(xrt_class_atomic_release(receiver, plan, nested, release_field, counted, source) == XRT_MANAGED_OK,
        "failed snapshot retires its verified logical claim");
    xrt_native_task_restore_cleanup_mask(mask);
    return status;
}
XR_FUNC XrtManagedStatus xrt_guarded_slot_read(const XrtManagedHeader *receiver, const XrtValuePlan *plan,
    uint32_t field, uint32_t release_field, uint32_t nested, bool counted, uint32_t source, int64_t *output) {
    XrtManagedHeader *slot = NULL;
    XrtManagedStatus status = output ? xrt_class_protected_slot_borrow(receiver, plan, field, &slot) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = protected_i64_snapshot(slot, output);
    return guarded_snapshot_finish(status, receiver, plan, release_field, nested, counted, source);
}
XR_FUNC XrtManagedStatus xrt_guarded_slot_owner_read(const XrtManagedHeader *receiver, const XrtValuePlan *plan, uint32_t field,
    uint32_t release_field, uint32_t nested, bool counted, uint32_t source, XrtManagedFrame *frame,
    size_t destination, XrtValueKind kind) {
    XrtManagedHeader *slot = NULL;
    XrtManagedStatus status = xrt_class_protected_slot_borrow(receiver, plan, field, &slot);
    if (status == XRT_MANAGED_OK) status = protected_owner_read_into(frame, destination, slot, kind);
    return guarded_snapshot_finish(status, receiver, plan, release_field, nested, counted, source);
}
XRAY_API void xrt_native_guarded_slot_owner_read(XrtManagedFrame *frame, size_t destination, XrtValueKind kind,
    const XrtNativeClassField *field, uint32_t release_field, uint32_t nested, bool counted, uint32_t source) {
    const XrtBoundClass binding = native_bound_class(xrt_exec_current(), field->image, field->type, source);
    if (!binding.plan) return;
    XrtManagedStatus status = xrt_guarded_slot_owner_read(field->instance, binding.plan, field->field,
        release_field, nested, counted, source, frame, destination, kind);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XRAY_API int64_t xrt_native_guarded_slot_read(const XrtNativeClassField *field, uint32_t release_field,
    uint32_t nested, bool counted, uint32_t source) {
    const XrtBoundClass binding = native_bound_class(xrt_exec_current(), field->image, field->type, source);
    if (!binding.plan) return 0;
    int64_t result = 0;
    XrtManagedStatus status = xrt_guarded_slot_read(field->instance, binding.plan, field->field,
        release_field, nested, counted, source, &result);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return result;
}

typedef struct NativeUnitCall {
    void (*entry)(uintptr_t);
    uintptr_t environment;
} NativeUnitCall;

typedef struct NativeI64FieldCall {
    int64_t (*entry)(XrtNativeI64Ref);
    XrtClassI64Borrow borrow;
    int64_t result;
} NativeI64FieldCall;

static void native_i64_field_call(void *context) {
    NativeI64FieldCall *call = context;
    call->result = call->entry((XrtNativeI64Ref){.address=call->borrow.field});
}

XRAY_API int64_t xrt_native_call_i64_field(const XrtNativeClassField *field,
    int64_t (*entry)(XrtNativeI64Ref), uint32_t source) {
    XrtBoundClass bound = {0};
    XrtManagedStatus status = field && entry ?
        native_class_bound_lookup(xrt_value_root_active(), field->image, field->type, &bound) : XRT_MANAGED_ARGUMENT;
    XrtExecutionFrameBoundary boundary = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeI64FieldCall call = {.entry=entry};
    if (status == XRT_MANAGED_OK) status = xrt_class_i64_borrow_begin(
        &(XrtClassFieldAccess){field->instance, bound.plan, field->field}, &call.borrow);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return 0;
    }
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_i64_field_call, &call, &failure);
    xrt_execution_finish_frames(boundary, completed);
    xrt_class_i64_borrow_end(&call.borrow);
    if (!completed) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return call.result;
}

typedef struct NativeProtectedI64Call {
    int64_t (*entry)(uintptr_t, XrtNativeI64Ref);
    uintptr_t environment;
    XrtProtectedI64Write write;
    int64_t result;
} NativeProtectedI64Call;

static void native_protected_i64_invoke(void *context) {
    NativeProtectedI64Call *call = context;
    call->result = call->entry(call->environment, (XrtNativeI64Ref){.address=call->write.value});
}

XRAY_API int64_t xrt_native_protected_i64_call(XrtManagedHeader *slot,
    int64_t (*entry)(uintptr_t, XrtNativeI64Ref), uintptr_t environment, uint32_t source) {
    XR_CHECK(entry, "a protected edit has a verified entry");
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeProtectedI64Call call = {.entry=entry, .environment=environment};
    XrtManagedStatus status = xrt_protected_i64_begin_write(slot, &call.write);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return 0;
    }
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_protected_i64_invoke, &call, &failure);
    xrt_execution_finish_frames(caller, completed);
    xrt_protected_i64_end_write(&call.write);
    if (!completed) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return call.result;
}

XRAY_API int64_t xrt_native_guarded_slot_write(const XrtNativeClassField *field,
    uint32_t release_field, uint32_t nested, int64_t (*entry)(uintptr_t, XrtNativeI64Ref),
    uintptr_t environment, uint32_t source) {
    const XrtBoundClass binding = native_bound_class(xrt_exec_current(), field->image, field->type, source);
    if (!binding.plan) return 0;
    XrtManagedHeader *slot = NULL;
    XrtManagedStatus status = xrt_class_protected_slot_borrow(field->instance, binding.plan, field->field, &slot);
    int64_t result = 0;
    if (status == XRT_MANAGED_OK)
        result = xrt_native_protected_i64_call(slot, entry, environment, source);
    else (void)xrt_fail_managed(xrt_exec_current(), status, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        bool mask = xrt_native_task_mask_cleanup();
        XR_CHECK(xrt_class_atomic_release(field->instance, binding.plan, nested, release_field, false, source) == XRT_MANAGED_OK,
            "a failed protected edit retires its verified writer lock");
        xrt_native_task_restore_cleanup_mask(mask);
    }
    return result;
}

static void native_unit_call(void *data) {
    const NativeUnitCall *call = data;
    call->entry(call->environment);
}

static bool native_guarded_call(void (*entry)(uintptr_t), uintptr_t environment,
    const XrtNativeClassField *release, uint32_t nested, bool counted, uint32_t source) {
    XR_CHECK(entry && release, "the verified callback and release descriptor are present");
    const XrtBoundClass binding = native_bound_class(xrt_exec_current(), release->image, release->type, source);
    if (!binding.plan) return true;
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeUnitCall call = {entry, environment};
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_unit_call, &call, &failure);
    xrt_execution_finish_frames(caller, completed);
    if (completed) return false;
    bool previous_mask = xrt_native_task_mask_cleanup();
    XR_CHECK(xrt_class_atomic_release(release->instance, binding.plan, nested, release->field, counted, source) ==
        XRT_MANAGED_OK, "verified cleanup borrows its live immutable Atomic field");
    xrt_native_task_restore_cleanup_mask(previous_mask);
    (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return true;
}

XRAY_API bool xrt_native_guarded_unit_call(void (*entry)(uintptr_t), uintptr_t environment,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    return native_guarded_call(entry, environment, release, nested, false, source);
}

typedef struct NativeGuardedI64Call {
    int64_t (*entry)(uintptr_t, int64_t);
    uintptr_t environment;
    int64_t argument, result;
} NativeGuardedI64Call;

static void native_guarded_i64_invoke(uintptr_t context) {
    NativeGuardedI64Call *call = (NativeGuardedI64Call *)context;
    call->result = call->entry(call->environment, call->argument);
}

XRAY_API int64_t xrt_native_guarded_i64_call(int64_t (*entry)(uintptr_t, int64_t), uintptr_t environment,
    int64_t argument, const XrtNativeClassField *release, uint32_t nested, uint32_t source, bool counted) {
    XR_CHECK(entry, "the verified integer callback is present");
    NativeGuardedI64Call call = {.entry=entry,.environment=environment,.argument=argument};
    /* A failure is recorded on the execution; the caller reads its status. */
    (void)native_guarded_call(native_guarded_i64_invoke, (uintptr_t)&call, release, nested, counted, source);
    return call.result;
}

static XrtManagedHeader *native_guarded_release_cell(const XrtNativeClassField *release,
    uint32_t nested, bool counted, uint32_t source) {
    XrtBoundClass binding = native_bound_class(xrt_exec_current(), release->image, release->type, source);
    if (!binding.plan) return NULL;
    XrtManagedHeader *cell = NULL;
    XrtManagedStatus status = xrt_class_atomic_release_borrow(release->instance, binding.plan, nested, release->field, counted, &cell);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return cell;
}

XRAY_API XrtTaskStep xrt_native_guarded_unit_step(XrtTaskStep (*start)(void *), void *context,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    XrtManagedHeader *cell = native_guarded_release_cell(release, nested, false, source);
    if (!cell) return (XrtTaskStep){.failed=true};
    return xrt_task_guarded_unit_step(start, context, cell, source);
}

XRAY_API XrtTaskStep xrt_native_guarded_unit_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    XrtManagedHeader *cell = native_guarded_release_cell(release, nested, false, source);
    if (!cell) return (XrtTaskStep){.failed=true};
    return xrt_task_guarded_unit_start_caller(start, context, size, resume, drop, empty, cell, source, false);
}

XRAY_API XrtTaskStep xrt_native_guarded_i64_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source, bool counted) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    XrtManagedHeader *cell = native_guarded_release_cell(release, nested, counted, source);
    if (!cell) return (XrtTaskStep){.failed=true};
    return xrt_task_guarded_unit_start_caller(start, context, size, resume, drop, empty, cell, source, true);
}

/* A Class-identity union has no stored tag. The live instance header keeps its
 * immutable per-class Ops, which is the nominal identity of its dynamic class.
 * The test walks UP from that dynamic class: it succeeds when the target class
 * is the value's exact class or one of its Class ancestors. Walking the target's
 * own ancestors instead would answer "is an ancestor of the target", which is
 * the reverse question. Compiler type ids only name rows of this image. */
XRAY_API bool xrt_native_class_is(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t source) {
    if (!owner || !image || !image->types || !type || type > image->type_count ||
        image->types[type - 1].kind != XRT_VALUE_CLASS) return false;
    XrtExec *exec = xrt_exec_current();
    XrtBoundClass target = native_class(exec, image, type, source);
    if (!target.ops) return false;
    /* Locate the dynamic class row by its immutable Ops identity. */
    uint32_t current = 0;
    for (uint32_t id = 1; id <= image->type_count; ++id) {
        if (image->types[id - 1].kind != XRT_VALUE_CLASS) continue;
        XrtBoundClass row = native_class(exec, image, id, source);
        if (!row.ops) return false;
        if (row.ops == owner->ops) { current = id; break; }
    }
    for (; current; ) {
        XrtBoundClass row = native_class(exec, image, current, source);
        if (!row.ops) return false;
        if (row.ops == target.ops) return true;
        current = current <= image->type_count ? image->types[current - 1].class_parent : 0;
    }
    return false;
}
/* A value home's type resolves through the active root's own plans: the
 * module State's plans for its own image, otherwise the per-image cache. */
static XrtManagedStatus native_value_plan(const XrtValueImage *image, uint32_t type, const XrtValuePlan **plan) {
    struct XrtNativeValues *values = NULL;
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner, "value homes resolve inside an execution");
    XrtManagedStatus status = native_values_prepare_root(owner, &values);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(image && type && type <= image->type_count && image->types[type - 1].dynamic_owners,
        "a value home names a dynamic-owner type of its image");
    if (values->state && values->state_image == image) return xrt_module_state_plan(values->state, type, plan);
    const XrtValueImagePlans *plans = NULL;
    status = native_image_plans(values, image, (XrtManagedLease){0}, &plans);
    return status == XRT_MANAGED_OK ? xrt_value_image_get(plans, type, plan) : status;
}
struct XrtNativeJsonHostValue {
    _Alignas(uint64_t) const XrtValueImage *image;
    XrtValuePlan *plan;
    uint32_t type;
};

XR_FUNCDEF void xrt_native_json_host_drop(XrtNativeJsonHostValue **owned) {
    if (!owned || !*owned) return;
    XrtNativeJsonHostValue *value = *owned;
    *owned = NULL;
    if (value->plan) {
        xrt_value_drop(value->plan, value + 1);
        xrt_value_plan_drop(value->plan);
    }
    xr_free(value);
}

static bool native_json_host_matches(const XrtNativeJsonHostValue *value,
    const XrtValueImage *image, uint32_t type) {
    return value && value->plan && value->image == image && value->type == type &&
        xrt_value_json_input_valid(value->plan, value + 1);
}

typedef struct NativeJsonHostRoot {
    XrtNativeJsonHostValue *result;
    XrtNativeJsonHostProduce produce;
} NativeJsonHostRoot;

static void native_json_host_root(void *context) {
    NativeJsonHostRoot *call = context;
    XrtNativeJsonHostValue *result = call->result;
    const XrtValueImageType *row = &result->image->types[result->type - 1];
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_value_plan(result->image, result->type, &plan);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, 0);
        return;
    }
    xrt_execution_guard_json_result(&result->plan, result + 1);
    if (!xrt_value_plan_retain((XrtValuePlan *)plan)) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, 0);
        return;
    }
    result->plan = (XrtValuePlan *)plan;
    const XrtManagedValueHome homes[] = {{0, row->size, plan}};
    const XrtManagedFrameSpec spec = {.payload_size=row->size, .payload_alignment=row->alignment,
        .value_homes=homes, .value_home_count=1, .value_drop=xrt_value_home_drop};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    status = xrt_managed_frame_enter_payload(root, &spec, &frame, &payload);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, 0);
        return;
    }
    const XrtNativeJsonHostLanding landing = {frame, payload};
    call->produce(&landing);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return;
    status = xrt_value_move_empty(plan, payload, result + 1);
    if (status == XRT_MANAGED_OK) status = xrt_managed_frame_leave(root, frame);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, 0);
        return;
    }
}

static XrtExecutionStatus native_json_host_run(const XrtSourceMap *sources, XrtValueRoot *root,
    XrtExecutionFailure *failure, XrtSynchronousRoot entry, void *context, uint32_t flags) {
    if (flags & ~(uint32_t)XRT_EXECUTION_TRACK_LIVE_VALUES) return XRT_EXECUTION_INVALID;
    bool track = (flags & XRT_EXECUTION_TRACK_LIVE_VALUES) != 0;
    if (track && root->managed && !xrt_billing_tracks_live_values(root->managed->billing))
        return XRT_EXECUTION_INVALID;
    XrtLocationOwner *locations = NULL;
    XrtLocationStatus located = xrt_locations_create(sources->locations, sources->count, &locations);
    if (located == XRT_LOCATION_INVALID) return XRT_EXECUTION_INVALID;
    if (located != XRT_LOCATION_OK) {
        *failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=located == XRT_LOCATION_LIMIT ? XR_XIR_VALUE_LIMIT : XR_XIR_VALUE_OOM}};
        return XRT_EXECUTION_FAILURE;
    }
    bool previous = root->track_live_values;
    if (track) root->track_live_values = true;
    XrtExecutionStatus status = xrt_run_embedded_owned(locations, failure, entry, context, root);
    root->track_live_values = previous;
    xrt_locations_release(locations);
    return status;
}

XR_FUNCDEF XrtExecutionStatus xrt_native_json_host_take(const XrtSourceMap *sources, const XrtValueImage *image,
    uint32_t type, XrtNativeJsonHostProduce produce, XrtValueRoot *root, XrtExecutionFailure *failure,
    XrtNativeJsonHostValue **empty, uint32_t flags) {
    if (!sources || !image || !image->types || !type || type > image->type_count || !produce ||
        !root || !failure || failure->kind || !empty || *empty ||
        image->types[type - 1].variant_count != XR_XIR_JSON_ARM_COUNT ||
        !xrt_value_image_json_scalar_shape(image, type - 1))
        return XRT_EXECUTION_INVALID;
    const XrtValueImageType *row = &image->types[type - 1];
    if (row->size > SIZE_MAX / 2 || row->size > SIZE_MAX - sizeof(XrtNativeJsonHostValue) ||
        row->alignment > _Alignof(XrtNativeJsonHostValue))
        return XRT_EXECUTION_INVALID;
    XrtNativeJsonHostValue *value = xr_calloc(1, sizeof(*value) + row->size);
    if (!value) {
        *failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE, .detail.value={.status=XR_XIR_VALUE_OOM}};
        return XRT_EXECUTION_FAILURE;
    }
    value->image = image;
    value->type = type;
    NativeJsonHostRoot call = {value, produce};
    XrtExecutionStatus status = native_json_host_run(sources, root, failure, native_json_host_root, &call, flags);
    if (status == XRT_EXECUTION_COMPLETED) *empty = value;
    else xrt_native_json_host_drop(&value);
    return status;
}

typedef struct NativeJsonHostRead {
    const XrtNativeJsonHostValue *value;
    XrtNativeJsonHostRead read;
    int64_t result;
} NativeJsonHostRead;

static void native_json_host_read(void *context) {
    NativeJsonHostRead *call = context;
    XrtExec *exec = xrt_exec_current();
    struct XrtNativeValues *values = native_values(exec, 0);
    if (!values) return;
    /* This is the first use of the image in a fresh root. All ordinary JSON
     * operations then find this entry without a second plan identity. */
    XRT_PROVEN(!values->state && !atomic_load_explicit(&values->images, memory_order_acquire),
        "an embedded JSON read starts in a fresh root");
    const XrtNativeJsonHostValue *value = call->value;
    NativeEnvironmentImage *image = NULL;
    XrtManagedStatus status = native_image_create(values, value->image, (XrtManagedLease){0},
        value->type, value->plan, &image);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, 0);
        return;
    }
    NativeEnvironmentImage *empty = NULL;
    bool published = atomic_compare_exchange_strong_explicit(&values->images, &empty, image,
        memory_order_release, memory_order_relaxed);
    XRT_PROVEN(published, "only this read publishes the first image of its fresh root");
    (void)published;
    call->result = call->read(value + 1);
}

XR_FUNCDEF XrtExecutionStatus xrt_native_json_host_receive(const XrtSourceMap *sources,
    const XrtValueImage *image, uint32_t type, XrtNativeJsonHostRead read,
    XrtValueRoot *root, XrtExecutionFailure *failure, const XrtNativeJsonHostValue *value,
    int64_t *output, uint32_t flags) {
    if (!sources || !read || !root || !failure || failure->kind || !output ||
        !native_json_host_matches(value, image, type))
        return XRT_EXECUTION_INVALID;
    NativeJsonHostRead call = {value, read, 0};
    XrtExecutionStatus status = native_json_host_run(sources, root, failure, native_json_host_read, &call, flags);
    if (status == XRT_EXECUTION_COMPLETED) *output = call.result;
    return status;
}
/* The diagnostic code a recoverable value failure reports as a panic. */
static int64_t native_value_panic_code(const XrtExecutionFailure *failure) {
    switch (failure->detail.value.status) {
    case XR_XIR_VALUE_BOUNDS: return XR_ERR_INDEX_OUT_OF_BOUNDS;
    case XR_XIR_VALUE_DUPLICATE_KEY: return XR_ERR_MAP_LITERAL_DUPLICATE_KEY_RUNTIME;
    default: return XR_ERR_INVALID_ARG_VALUE;
    }
}
/* NULL with the failure recorded in exec when the observed result is a host
 * execution failure, which has no language-level PanicInfo fields. */
static const XrtTaskResult *native_observed_panic(XrtExec *exec, const XrtManagedHeader *owner, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    XRT_PROVEN(result && result->kind == XRT_TASK_PANIC, "PanicInfo observes a panicked task result");
    if (result->failure) {
        switch (result->failure->kind) {
        case XRT_FAILURE_TYPED_PANIC: case XRT_FAILURE_NULL_UNWRAP:
        case XRT_FAILURE_MESSAGE_PANIC: case XRT_FAILURE_TRY_ASSERT:
            break;
        default:
            /* A recoverable value failure is a panic of its own code. */
            if (result->failure->kind == XRT_FAILURE_VALUE &&
                xrt_failure_status(result->failure) == XRT_STATUS_PANIC) break;
            (void)xrt_task_result_fail(exec, *result, source);
            return NULL;
        }
    }
    return result;
}
XRAY_API uint32_t xrt_native_task_error_ordinal(const XrtManagedHeader *owner, uint32_t variants, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    XRT_PROVEN(result && result->kind == XRT_TASK_ERROR && !result->failure && result->value >= 0 &&
        (uint64_t)result->value < variants, "an error ordinal reads an error result of its declared enum");
    (void)variants; (void)source;
    return (uint32_t)result->value;
}
XRAY_API int64_t xrt_native_panic_info_code(const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    const XrtTaskResult *result = native_observed_panic(exec, owner, source);
    if (!result) return 0;
    if (result->failure && result->failure->kind == XRT_FAILURE_VALUE) return native_value_panic_code(result->failure);
    return result->failure && result->failure->kind == XRT_FAILURE_TRY_ASSERT ? XR_ERR_TRY_ASSERT_FAILED : result->value;
}
XRAY_API XrtManagedHeader *xrt_native_panic_info_message(const XrtManagedHeader *owner, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    const XrtTaskResult *result = native_observed_panic(exec, owner, source);
    if (!result) return NULL;
    XrtManagedStatus status = XRT_MANAGED_OK;
    XrtManagedHeader *made = NULL;
    if (result->failure && result->failure->kind == XRT_FAILURE_MESSAGE_PANIC) {
        made = result->failure->detail.message.message;
        if (!xrt_managed_retain(made)) { made = NULL; status = XRT_MANAGED_REFCOUNT; }
    } else if (result->failure && result->failure->kind == XRT_FAILURE_TRY_ASSERT) {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        if (status == XRT_MANAGED_OK) status = xrt_try_assert_message_create(types, result->failure->detail.assertion, &made);
    } else {
        const char *message = result->failure && result->failure->kind == XRT_FAILURE_TYPED_PANIC ?
            result->failure->detail.panic.static_message : NULL;
        int64_t code = result->failure && result->failure->kind == XRT_FAILURE_VALUE ?
            native_value_panic_code(result->failure) : result->value;
        if (!message) message = code == XR_ERR_NULL_UNWRAP ? "cannot unwrap a null value" :
            code == XR_ERR_KEY_NOT_FOUND ? "map key not found" : xr_value_format_panic_message((uint32_t)code);
        return xrt_native_string_create(message, strlen(message), source);
    }
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return made;
}
static XR_AINLINE XrtManagedStatus native_task_poll_into(XrtTaskHandle task, const XrtValueImage *image,
    uint32_t optional, void *destination) {
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_value_plan(image, optional, &plan);
    if (status == XRT_MANAGED_OK)
        status = xrt_sched_poll_into(xrt_execution_tasks(), task, image, optional, plan, destination);
    return status;
}
XRAY_API void xrt_native_task_poll_into_status(XrtTaskHandle task, const XrtValueImage *image,
    uint32_t optional, void *destination, uint32_t source_id) {
    XrtManagedStatus status = native_task_poll_into(task, image, optional, destination);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source_id);
}
/* Public field entries leave through the landing pad when the class cannot
 * be bound; every other access is then a kernel call. */
static XrtManagedStatus native_class_field_access(const XrtNativeClassField *field, XrtClassFieldAccess *access) {
    if (!field) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), field->image, field->type, &binding);
    if (status == XRT_MANAGED_OK)
        *access = (XrtClassFieldAccess){field->instance, binding.plan, field->field};
    return status;
}

XRAY_API int64_t xrt_native_class_atomic_i64_rmw(const XrtNativeClassField *field,
    int64_t operand, bool subtract, uint32_t order, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    int64_t previous = 0;
    if (status == XRT_MANAGED_OK) status = xrt_class_atomic_i64_rmw(access.instance, access.plan,
        field->field, operand, subtract, order, source, &previous);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return previous;
}
typedef struct XrtNativePlanI64 {
    int64_t start;
    void (*body)(uintptr_t, int64_t, int64_t);
    uintptr_t environment;
} XrtNativePlanI64;

static void native_plan_i64_lane(void *context, uint32_t lane, int64_t state, uint64_t begin, uint64_t end) {
    (void)lane;
    const XrtNativePlanI64 *plan = context;
    for (uint64_t i = begin; i < end; ++i)
        plan->body(plan->environment, state, plan->start + (int64_t)i);
}

static bool native_plan_field(const XrtNativeClassField *lifecycle, XrtClassFieldAccess *field, uint32_t source) {
    XrtManagedStatus status = native_class_field_access(lifecycle, field);
    if (status == XRT_MANAGED_OK) return true;
    (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return false;
}

static bool native_parallel_range_check(bool callbacks_valid, int64_t start, int64_t count, uint32_t source) {
    if (!callbacks_valid || count < 0) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return false;
    }
    if (!count || start <= INT64_MAX - (count - 1)) return true;
    (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_OVERFLOW, source);
    return false;
}

XRAY_API int64_t xrt_native_parallel_plan_i64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t, int64_t), uintptr_t environment, uint32_t source) {
    if (!native_parallel_range_check(body != NULL, start, count, source)) return 0;
    XrtClassFieldAccess field = {0};
    if (!native_plan_field(lifecycle, &field, source)) return 0;
    XrtNativePlanI64 native = {start, body, environment};
    const XrtPlanI64Dispatch request = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers, .callback=native_plan_i64_lane, .context=&native};
    XrtExecutionFailure failure = {0};
    int64_t result = 0;
    XrtManagedStatus status = xrt_sched_plan_i64(xrt_execution_tasks(), &request, &result, &failure);
    return xrt_execution_batch_end(status, &failure, source) ? result : 0;
}

typedef struct XrtNativePlanMap {
    XrtBackingArrayKind kind;
    XrtNativePlanScalarMapper body;
    uintptr_t environment;
} XrtNativePlanMap;

XR_UNUSED static bool native_plan_map_body_valid(XrtBackingArrayKind kind, XrtNativePlanScalarMapper body) {
    switch (kind) {
    case XRT_BACKING_ARRAY_I64: return body.i64 != NULL;
    case XRT_BACKING_ARRAY_U8: return body.u8 != NULL;
    case XRT_BACKING_ARRAY_U64: return body.u64 != NULL;
    case XRT_BACKING_ARRAY_F64: return body.f64 != NULL;
    default: return false;
    }
}

static void native_plan_map_lane(void *context, uint32_t lane, int64_t state, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    (void)lane;
    const XrtNativePlanMap *map = context;
#define XRT_PLAN_MAP_LANE(kind, member, type) \
    case kind: \
        for (uint64_t offset = begin; offset < end; ++offset) { \
            type item = map->body.member(map->environment, state, start + (int64_t)offset); \
            memcpy(output + (size_t)offset * sizeof(item), &item, sizeof(item)); \
        } \
        return;
    switch (map->kind) {
    XRT_PLAN_MAP_LANE(XRT_BACKING_ARRAY_I64, i64, int64_t)
    XRT_PLAN_MAP_LANE(XRT_BACKING_ARRAY_U8, u8, uint8_t)
    XRT_PLAN_MAP_LANE(XRT_BACKING_ARRAY_U64, u64, uint64_t)
    XRT_PLAN_MAP_LANE(XRT_BACKING_ARRAY_F64, f64, double)
    default: XR_CHECK(false, "a scalar Plan map lane has an admitted mapper signature");
    }
#undef XRT_PLAN_MAP_LANE
}

XRAY_API XrtManagedHeader *xrt_native_parallel_plan_map_scalar(XrtBackingArrayKind kind,
    const XrtNativeClassField *lifecycle, uint32_t lanes_field, uint32_t empty_field,
    int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtManagedHeader *made = NULL;
    XRT_PROVEN(native_plan_map_body_valid(kind, body), "a scalar Plan map body matches its result family");
    XrtClassFieldAccess field = {0};
    if (!native_plan_field(lifecycle, &field, source)) return NULL;
    const XrtPlanI64Dispatch plan = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers};
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativePlanMap map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_plan_map_scalar(&made, types, kind, &plan, start,
            native_plan_map_lane, &map, &failure);
    return xrt_execution_batch_end(status, &failure, source) ? made : NULL;
}

#include "xnative_scalar_reduce.inc.c"

XRAY_API void xrt_native_parallel_plan_map_into_scalar(const XrtPlace *binding,
    XrtBackingArrayKind kind, const XrtNativeClassField *lifecycle, uint32_t lanes_field,
    uint32_t empty_field, int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XRT_PROVEN(binding && native_plan_map_body_valid(kind, body),
        "a scalar Plan map into an Array names its place and body");
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtClassFieldAccess field = {0};
    if (!native_plan_field(lifecycle, &field, source)) return;
    const XrtPlanI64Dispatch plan = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers};
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativePlanMap map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_plan_map_into_scalar(binding, types, kind, &plan, start,
            native_plan_map_lane, &map, &failure);
    (void)xrt_execution_batch_end(status, &failure, source);
}

XRAY_API void xrt_native_class_scalar_field_write(const XrtNativeClassField *field,
    const void *bytes, size_t size, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_scalar_field_write(access.instance,access.plan,access.index,bytes,size);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_optional_reference_copy(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t destination, size_t offset, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = root && xrt_managed_frame_root(frame) == root ?
        native_class_field_access(field, &access) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_class_optional_reference_copy(&access, frame, destination, offset);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_reference_field_clear(const XrtNativeClassField *field, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_reference_field_clear(&access);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
/* Generated C declares this private provider entry point. */
XRAY_API XrtManagedHeader *xrt_native_class_reference_field_copy(const XrtNativeClassField *field,
    uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_reference_field_copy(&access, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_class_string_field_copy(const XrtNativeClassField *field,
    uint8_t *present, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_string_field_copy(&access, present, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return made;
}
static const XrtValuePlan *native_host_path_plan(const XrtValueImage *image, uint32_t type, uint32_t source) {
    XRT_PROVEN(xrt_value_image_io_path_shape(image, type), "a host path mutation takes a Path");
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_values_bound_class_plan(xrt_value_root_active(), image, type, &plan);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return plan;
}
XRAY_API bool xrt_native_host_chdir(const XrtManagedHeader *path, const XrtValueImage *image,
    uint32_t type, uint32_t source) {
    const XrtValuePlan *plan = native_host_path_plan(image, type, source);
    return plan && xrt_host_chdir_bound(path, plan, source);
}
XRAY_API bool xrt_native_host_chmod(const XrtManagedHeader *path, const XrtValueImage *image,
    uint32_t type, int64_t mode, uint32_t source) {
    const XrtValuePlan *plan = native_host_path_plan(image, type, source);
    return plan && xrt_host_chmod_bound(path, plan, mode, source);
}

XRAY_API void xrt_native_class_string_field_replace(const XrtNativeClassField *field,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_string_field_replace(&access, incoming, present, nullable);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API XrtManagedHeader *xrt_native_class_array_field_copy(const XrtNativeClassField *field, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_array_field_copy(&access, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return made;
}
XRAY_API void xrt_native_class_array_field_replace(const XrtNativeClassField *field,
    const XrtManagedHeader *incoming, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status == XRT_MANAGED_OK) status = xrt_class_array_field_replace(&access,incoming);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
static XrtManagedStatus native_class_array_edit(XrtValueRoot *owner, const XrtNativeClassField *field,
    XrtClassFieldAccess *access, const XrtBackingTypes **types) {
    XRT_PROVEN(owner && field, "a class Array edit names its execution and field");
    struct XrtNativeValues *values = NULL;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_values_prepare_root(owner, &values);
    if (status == XRT_MANAGED_OK) status = native_class_lookup(values, field->image, field->type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, types);
    if (status == XRT_MANAGED_OK) *access = (XrtClassFieldAccess){field->instance, binding.plan, field->field};
    return status;
}
static XrtManagedStatus native_class_array_push(XrtValueRoot *owner, const XrtNativeClassField *field,
    int64_t item) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(owner, field, &access, &types);
    return status == XRT_MANAGED_OK ? xrt_class_array_field_push(&access, types, item) : status;
}
XRAY_API XrtManagedStatus xrt_native_class_array_field_shift_i64_checked(const XrtNativeClassField *field,
    XrtArrayI64Shift *output, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_active(), field, &access, &types);
    return status == XRT_MANAGED_OK ? xrt_class_array_field_shift_i64(&access, types, output, source) : status;
}
XRAY_API XrtManagedStatus xrt_native_class_array_field_push_checked(const XrtNativeClassField *field,
    int64_t item) {
    return native_class_array_push(xrt_value_root_active(), field, item);
}
XRAY_API void xrt_native_class_array_field_push(const XrtNativeClassField *field,
    int64_t item, uint32_t source) {
    XrtManagedStatus status = native_class_array_push(xrt_value_root_current(source), field, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_array_field_repeat_bytes(const XrtNativeClassField *field,
    int64_t distance, int64_t count, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_repeat_bytes(&access, types, distance, count);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_array_field_push_string(const XrtNativeClassField *field,
    const XrtStringBacking *item, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_push_string(&access, types, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
static void native_class_array_edit_row(const XrtNativeClassField *field, const int64_t *index,
    const void *item_row, uint32_t source) {
    XrtClassFieldAccess access = {0};
    XrtManagedStatus status = native_class_field_access(field, &access);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return;
    }
    const XrtValueImage *image = field->image;
    const XrtValueImageType *row = native_image_element(image, field->type, XRT_VALUE_CLASS);
    XRT_PROVEN(row && field->field < row->field_count && image->slots &&
        row->first_field <= image->slot_count && row->field_count <= image->slot_count - row->first_field,
        "a Class Array row push names an Array field of its Class");
    uint32_t type = image->slots[row->first_field + field->field].type;
    XrtExec *exec = xrt_exec_current();
    XrtBoundInlineArray binding = native_inline_array(exec, image, type, source);
    if (exec->status != XRT_STATUS_OK) return;
    if (status == XRT_MANAGED_OK) status = index ?
        xrt_class_array_field_set_record(&access, binding, *index, item_row) :
        xrt_class_array_field_push_row(&access, binding, item_row);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XRAY_API void xrt_native_class_array_field_push_row(const XrtNativeClassField *field,
    const void *item_row, uint32_t source) {
    native_class_array_edit_row(field, NULL, item_row, source);
}

XRAY_API void xrt_native_class_array_field_set_record(const XrtNativeClassField *field,
    int64_t index, const void *item_row, uint32_t source) {
    native_class_array_edit_row(field, &index, item_row, source);
}

XRAY_API void xrt_native_class_array_field_set_i64(const XrtNativeClassField *field,
    int64_t index, int64_t item, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_i64(&access, types, index, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_array_field_set_f64(const XrtNativeClassField *field,
    int64_t index, double item, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_f64(&access, types, index, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_array_field_push_f64(const XrtNativeClassField *field,
    double item, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_push_f64(&access, types, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_class_array_field_set_string(const XrtNativeClassField *field,
    int64_t index, const XrtStringBacking *item, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(xrt_value_root_current(source), field, &access, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_string(&access, types, index, item);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
static NativeEnvironmentType *find_environment_type(NativeEnvironmentType *type, const XrtValuePlan *plan) {
    while (type && type->plan != plan) type = type->next;
    return type;
}
static XrtManagedStatus native_environment_type(struct XrtNativeValues *values,
    const XrtValuePlan *plan, const XrtCaptureType **output) {
    NativeEnvironmentType *head = atomic_load_explicit(&values->environments, memory_order_acquire);
    NativeEnvironmentType *type = find_environment_type(head, plan);
    if (!type) {
        void *memory = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(values->billing,sizeof(*type),&memory);
        if (status != XRT_MANAGED_OK) return status;
        type = memory;
        *type = (NativeEnvironmentType){.plan=plan};
        status = xrt_capture_type_new(values->billing,plan,&type->capture);
        if (status != XRT_MANAGED_OK) {
            xrt_managed_metadata_free(values->billing,type,sizeof(*type));
            return status;
        }
        /* As with images: only a complete entry is published, the first wins. */
        NativeEnvironmentType *existing = NULL;
        do {
            existing = find_environment_type(head, plan);
            if (existing) break;
            type->next = head;
        } while (!atomic_compare_exchange_weak_explicit(&values->environments, &head, type,
            memory_order_acq_rel, memory_order_acquire));
        if (existing) {
            xrt_capture_type_drop(&type->capture);
            xrt_managed_metadata_free(values->billing,type,sizeof(*type));
            type = existing;
        }
    }
    *output = type->capture;
    return XRT_MANAGED_OK;
}
XRAY_API XrtFunction xrt_native_environment_create(const XrtNativeEnvironmentInput *input, uint32_t source_id) {
    XRT_PROVEN(input && input->entry && input->type, "an environment names its entry and type");
    XrtExec *exec = xrt_exec_current();
    struct XrtNativeValues *values = native_values(exec, source_id);
    if (!values) return (XrtFunction){0};
    const XrtValuePlan *plan = NULL;
    const XrtModuleState *state = input->state;
    /* The JSON backing and its capture Env must use the same plan instance.
     * A generated function can capture that backing without a State formal. */
    if (!state && values->state && values->state_image == input->image && input->image &&
        !input->code.context && !input->code.retain && !input->code.drop &&
        input->type <= input->image->type_count && input->image->types &&
        input->image->types[input->type - 1].kind == XRT_VALUE_ENVIRONMENT &&
        input->image->types[input->type - 1].dynamic_owners)
        state = values->state;
    XrtManagedStatus status = native_capture_plan(values,input->image,state,input->code,input->type,&plan);
    XrtValuePlanSpec shape = {0};
    if (status == XRT_MANAGED_OK) status = xrt_value_plan_view(plan,&shape);
    XRT_PROVEN(status != XRT_MANAGED_OK || shape.kind == XRT_VALUE_ENVIRONMENT, "the type is an environment");
    const XrtCaptureType *type = NULL;
    if (status == XRT_MANAGED_OK) status = native_environment_type(values,plan,&type);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_environment_create(type,input->captures,&made);
    XrtEnvironmentBorrow view = {0};
    if (status == XRT_MANAGED_OK) status = xrt_environment_borrow(type,made,&view);
    /* Only a successfully constructed Env establishes the entry identity.
     * Its receiving plan holds the code lease until the last owner drops. */
    if (status == XRT_MANAGED_OK && !xrt_value_plan_bind_native_entry((XrtValuePlan *)plan, input->entry))
        status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(made);
        (void)xrt_fail_managed(exec, status, source_id);
        return (XrtFunction){0};
    }
    return (XrtFunction){input->entry,(uintptr_t)view.payload,made};
}
/* A status entry records its failure on the execution and returns like a
 * success, for generated code that tests the status itself. */
static void native_status_failure(XrtManagedStatus status, uint32_t source_id) {
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_cell_create(const XrtNativeCellInput *input, uint32_t source_id) {
    XRT_PROVEN(input && input->type, "a Cell names its type");
    XrtExec *exec = xrt_exec_current();
    struct XrtNativeValues *values = native_values(exec, source_id);
    if (!values) return NULL;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_capture_plan(values,input->image,input->state,input->code,input->type,&plan);
    XrtValuePlanSpec shape = {0}, payload = {0};
    if (status == XRT_MANAGED_OK) status = xrt_value_plan_view(plan,&shape);
    XRT_PROVEN(status != XRT_MANAGED_OK || shape.kind == XRT_VALUE_CELL, "the type is a Cell");
    if (status == XRT_MANAGED_OK) status = xrt_value_plan_view(shape.element,&payload);
    XRT_PROVEN(status != XRT_MANAGED_OK || payload.kind == XRT_VALUE_I64 || payload.kind == XRT_VALUE_MAP_STRING_I64,
        "a Cell holds an i64 or a Map");
    const XrtCaptureType *type = NULL;
    if (status == XRT_MANAGED_OK) status = native_environment_type(values,plan,&type);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = payload.kind == XRT_VALUE_I64 ? xrt_i64_cell_create(type,input->initial.i64,&made) :
            xrt_map_cell_create(type,(const XrtMapBacking *)input->initial.map,&made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API int64_t xrt_native_cell_i64_read(const XrtManagedHeader *cell, uint32_t source_id) {
    int64_t value = 0;
    XrtManagedStatus status = xrt_i64_cell_read((const XrtI64Cell *)cell,&value);
    native_status_failure(status, source_id);
    return value;
}
XRAY_API void xrt_native_cell_i64_write(XrtManagedHeader *cell, int64_t value, uint32_t source_id) {
    XrtManagedStatus status = xrt_i64_cell_write_exclusive((XrtI64Cell *)cell,value);
    native_status_failure(status, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_cell_map_read_copy(const XrtManagedHeader *cell, uint32_t source_id) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_map_cell_read_copy((const XrtMapCell *)cell,&made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API void xrt_native_cell_map_write(XrtManagedHeader *cell, const XrtManagedHeader *map, uint32_t source_id) {
    XrtManagedStatus status = xrt_map_cell_write_exclusive((XrtMapCell *)cell,(const XrtMapBacking *)map);
    native_status_failure(status, source_id);
}
XRAY_API void xrt_native_cell_map_update(XrtManagedHeader *cell,
    const XrtMapUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK)
        status = xrt_map_cell_update_exclusive((XrtMapCell *)cell,types,update,removed);
    native_status_failure(status, source_id);
}
XRAY_API XrtExternalOwner xrt_native_cell_map_binding(XrtManagedHeader *cell, uint32_t source_id) {
    XrtExternalOwner binding = {0};
    XrtManagedStatus status = xrt_map_cell_external((XrtMapCell *)cell,&binding);
    native_status_failure(status, source_id);
    return binding;
}

XRAY_API XrtManagedHeader *xrt_native_string_create(const char *bytes, size_t length, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_create(types, bytes, length, 0, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source_id);
    return made;
}

/* A table has at most UINT32_MAX entries, and the runtime only targets hosts
 * whose size_t holds that many pointers' worth of bytes. */
_Static_assert(SIZE_MAX / sizeof(_Atomic(XrtManagedHeader *)) >= UINT32_MAX, "literal table sizes fit size_t");
static XrtLiteralRegistry *native_literal_registry(struct XrtNativeValues *values) {
    return values->borrowed_literals ? values->borrowed_literals : &values->literals;
}
XR_FUNCDEF void xrt_native_values_pin_literals(XrtValueRoot *owner) {
    if (owner && owner->managed) owner->managed->literals_pinned = true;
}
XR_FUNCDEF XrtLiteralRegistry *xrt_native_values_literals(const XrtValueRoot *owner) {
    return owner && owner->managed ? native_literal_registry(owner->managed) : NULL;
}
static NativeLiteralTable *find_literal_table(NativeLiteralTable *first, const void *key) {
    for (NativeLiteralTable *table = first; table; table = table->next)
        if (table->key == key) return table;
    return NULL;
}
static XrtManagedStatus native_literal_table(XrtLiteralRegistry *registry, const void *key,
    uint32_t count, NativeLiteralTable **output) {
    XrtBillingOwner *billing = registry->billing;
    NativeLiteralTable *head = atomic_load_explicit(&registry->tables, memory_order_acquire);
    NativeLiteralTable *existing = find_literal_table(head, key);
    if (existing) {
        XRT_PROVEN(existing->count == count, "one literal table key always has one count");
        *output = existing;
        return XRT_MANAGED_OK;
    }
    void *storage = NULL, *strings = NULL;
    size_t bytes = (size_t)count * sizeof(_Atomic(XrtManagedHeader *));
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(NativeLiteralTable), &storage);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(billing, bytes, &strings);
    if (status != XRT_MANAGED_OK) {
        if (storage) xrt_managed_metadata_free(billing, storage, sizeof(NativeLiteralTable));
        return status;
    }
    NativeLiteralTable *candidate = storage;
    *candidate = (NativeLiteralTable){.key=key, .count=count, .strings=strings};
    for (uint32_t n = 0; n < count; ++n) atomic_init(&candidate->strings[n], NULL);
    /* Allocation can reenter on this thread or overlap another publisher.
     * Tables are never removed while any caller can observe the registry. */
    do {
        existing = find_literal_table(head, key);
        if (existing) {
            xrt_managed_metadata_free(billing, strings, bytes);
            xrt_managed_metadata_free(billing, candidate, sizeof(*candidate));
            XRT_PROVEN(existing->count == count, "one literal table key always has one count");
            *output = existing;
            return XRT_MANAGED_OK;
        }
        candidate->next = head;
    } while (!atomic_compare_exchange_strong_explicit(&registry->tables, &head, candidate,
        memory_order_acq_rel, memory_order_acquire));
    *output = candidate;
    return XRT_MANAGED_OK;
}
XR_FUNC XrtBillingStats xrt_native_values_literal_stats(const XrtValueRoot *owner) {
    XrtBillingStats stats = {0};
    if (owner && owner->managed) {
        const XrtLiteralRegistry *registry = native_literal_registry(owner->managed);
        for (const NativeLiteralTable *table = atomic_load_explicit(&registry->tables, memory_order_acquire);
            table; table = table->next) {
            stats.bytes += sizeof(*table) + (size_t)table->count * sizeof(*table->strings);
            stats.blocks += 2;
            for (uint32_t n = 0; n < table->count; ++n) {
                const XrtStringBacking *backing = (const XrtStringBacking *)
                    atomic_load_explicit(&table->strings[n], memory_order_acquire);
                if (backing) {
                    stats.bytes += sizeof(*backing) + backing->capacity;
                    ++stats.blocks;
                }
            }
        }
    }
    return stats;
}
/* The first use makes the String in a temporary frame. The execution's
 * table keeps the resulting owner after the frame leaves. */
static XrtManagedStatus native_literal_make(XrtValueRoot *owner, const void *key, uint32_t count, uint32_t ordinal,
    const char *bytes, size_t length, XrtManagedHeader **output) {
    struct XrtNativeValues *values = NULL;
    const XrtBackingTypes *types = NULL;
    NativeLiteralTable *table = NULL;
    XrtManagedStatus status = native_values_prepare_root(owner, &values);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    if (status != XRT_MANAGED_OK) return status;
    XrtLiteralRegistry *registry = native_literal_registry(values);
    status = native_literal_table(registry, key, count, &table);
    if (status != XRT_MANAGED_OK) return status;
    _Atomic(XrtManagedHeader *) *slot = &table->strings[ordinal - 1];
    XrtManagedHeader *string = atomic_load_explicit(slot, memory_order_acquire);
    if (!string) {
        status = xrt_string_backing_create_literal(types, bytes, length, &string);
        if (status != XRT_MANAGED_OK) return status;
        /* Every thread of the execution reads the table, so the String is
         * immortal before it is stored: the table releases it at the end. */
        XrtManagedImmortal marking = {.marked={.billing=values->billing}, .shared={.billing=values->billing}};
        XrtManagedHeader *marked = NULL;
        status = xrt_managed_immortal_add(&marking, string);
        XRT_PROVEN(status != XRT_MANAGED_OK || marking.marked.count == 1, "a fresh literal String marks only itself");
        if (status != XRT_MANAGED_OK) {
            xrt_managed_immortal_discard(&marking);
            xrt_managed_drop(string);
            return status;
        }
        XR_CHECK(xrt_managed_immortal_commit(&marking, &marked) == XRT_MANAGED_OK && marked == string,
            "a prepared String literal marks itself alone");
        XrtManagedHeader *existing = NULL;
        if (!atomic_compare_exchange_strong_explicit(slot, &existing, string,
                memory_order_acq_rel, memory_order_acquire)) {
            /* No one else ever saw the losing copy. */
            xrt_managed_immortal_release(&string, 1);
            string = existing;
        }
    }
    *output = string;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_native_literal_find(XrtValueRoot *owner, const void *key, uint32_t count,
    uint32_t ordinal, const char *bytes, size_t length, XrtManagedHeader **borrowed) {
    XRT_PROVEN(key && ordinal && ordinal <= count && (!length || bytes) && borrowed,
        "a literal lookup names an ordinal of its table");
    XrtManagedHeader *string = NULL;
    if (native_values_accepts_work(owner) && owner->managed) {
        const XrtLiteralRegistry *registry = native_literal_registry(owner->managed);
        const NativeLiteralTable *table = find_literal_table(atomic_load_explicit(&registry->tables, memory_order_acquire), key);
        if (table && table->count == count)
            string = atomic_load_explicit(&table->strings[ordinal - 1], memory_order_acquire);
    }
    if (!string) {
        XrtManagedStatus status = native_literal_make(owner, key, count, ordinal, bytes, length, &string);
        if (status != XRT_MANAGED_OK) return status;
    }
    *borrowed = string;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_native_literal_acquire(XrtValueRoot *owner, const void *key, uint32_t count,
    uint32_t ordinal, const char *bytes, size_t length, XrtManagedHeader **empty) {
    XrtManagedHeader *string = NULL;
    XRT_PROVEN(empty && !*empty, "a literal is acquired into an empty output");
    XrtManagedStatus status = xrt_native_literal_find(owner, key, count, ordinal, bytes, length, &string);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(string)) return XRT_MANAGED_REFCOUNT;
    *empty = string;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedHeader *xrt_native_literal_borrow(const XrtLiteralSet *set, uint32_t ordinal,
    const char *bytes, size_t length, uint32_t source_id) {
    XrtManagedHeader *string = NULL;
    XRT_PROVEN(set, "generated literal reads name their literal set");
    XrtManagedStatus status = xrt_native_literal_find(xrt_value_root_current(source_id), set, set->count,
        ordinal, bytes, length, &string);
    native_status_failure(status, source_id);
    return string;
}
XRAY_API XrtManagedHeader *xrt_native_literal_keep(const XrtLiteralSet *set, uint32_t ordinal,
    const char *bytes, size_t length, uint32_t source_id) {
    XrtManagedHeader *kept = NULL;
    XRT_PROVEN(set, "generated literal reads name their literal set");
    XrtManagedStatus status = xrt_native_literal_acquire(xrt_value_root_current(source_id), set,
        set->count, ordinal, bytes, length, &kept);
    native_status_failure(status, source_id);
    return kept;
}

XRAY_API XrtManagedHeader *xrt_native_host_string_create(uint32_t callable, uint32_t source) {
    XRT_PROVEN(xr_native_host_shape(callable) == XR_NATIVE_HOST_OWNED_STRING_QUERY,
        "the compiler names an owned host String query");
    XrtExec *exec = xrt_exec_current();
    struct XrtNativeValues *values = native_values(exec, source);
    if (!values) return NULL;
    XrOsIoPolicy policy = xrt_host_io_policy(values->billing);
    char *text = NULL;
    XrOsIoStatus host = callable == XR_NATIVE_CALLABLE_OS_HOSTNAME ?
        xr_os_io_hostname(&policy, &text) : xr_os_io_getcwd_owned(&policy, &text);
    if (host != XR_OS_IO_OK) {
        (void)xrt_fail_status(exec, xrt_host_io_failure(host), source);
        return NULL;
    }
    XR_CHECK(text, "the successful host query owns a terminated String");
    /* The String descriptor is published with the backing family on first use. */
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_create(types, text, strlen(text), 0, &made);
    policy.free(policy.context, text);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_string_i64_create(XrtExec *exec, int64_t value, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made = NULL;
    if (status==XRT_MANAGED_OK) status=xrt_string_backing_i64_create(types,value,&made);
    if (status!=XRT_MANAGED_OK) (void)xrt_fail_managed(exec,status,source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_string_rune_create(XrtExec *exec, uint64_t value, uint32_t source_id) {
    XRT_PROVEN(value <= UINT32_MAX, "an admitted Rune fits its scalar lane");
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_rune_create(types, (uint32_t)value, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_string_f64_create(XrtExec *exec, uint64_t bits, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_f64_create(types, bits, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_string_concat_create(XrtExec *exec, const XrtManagedHeader *left, const XrtManagedHeader *right, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_concat_create(types,
            (const XrtStringBacking *)left, (const XrtStringBacking *)right, 0, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_string_slice_create(XrtExec *exec, const XrtManagedHeader *receiver,
    int64_t start, int64_t end, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_slice_create(types, (const XrtStringBacking *)receiver, start, end, &made);
    if (status == XRT_MANAGED_BOUNDS) (void)xrt_fail_typed(exec, XR_ERR_STRING_SLICE_RANGE, source_id);
    else if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_string_replace_create(XrtExec *exec, const XrtStringBacking *text,
    const XrtStringBacking *search, const XrtStringBacking *replacement, bool all, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_replace_create(types, text,
            (XrtStringReplacement){search, replacement, all}, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}
XRAY_API int64_t xrt_native_string_index_of(XrtExec *exec, const XrtStringBacking *text, const XrtStringBacking *search,
    int64_t start, uint32_t source_id) {
    int64_t ordinal = 0;
    XrtManagedStatus status = xrt_string_backing_index_of(text, search, start, &ordinal);
    if (status == XRT_MANAGED_BOUNDS) (void)xrt_fail_typed(exec, 422, source_id);
    else if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return status == XRT_MANAGED_OK ? ordinal : 0;
}
XRAY_API int32_t xrt_native_string_order(XrtExec *exec, const XrtStringBacking *left, const XrtStringBacking *right,
    uint32_t source_id) {
    int order = 0;
    XrtManagedStatus status = xrt_string_backing_compare(left, right, &order);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return order < 0 ? -1 : order > 0 ? 1 : 0;
}
XRAY_API int64_t xrt_native_string_last_index_of(XrtExec *exec, const XrtStringBacking *text, const XrtStringBacking *search,
    uint32_t source_id) {
    int64_t ordinal = 0;
    XrtManagedStatus status = xrt_string_backing_last_index_of(text, search, &ordinal);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return status == XRT_MANAGED_OK ? ordinal : 0;
}
XRAY_API bool xrt_native_string_test(XrtExec *exec, const XrtStringBacking *text, const XrtStringBacking *pattern,
    uint32_t test, uint32_t source_id) {
    bool output = false;
    XrtManagedStatus status = xrt_string_backing_test(text, pattern, (XrtStringTest)test, &output);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return output;
}
XRAY_API XrtManagedStatus xrt_native_string_append_owned(XrtManagedFrame *frame,
    const XrtStringAppendOwned *input, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_append_owned(frame, types, input);
    /* The kernel preserves its source on refusal. The LIR transfer, however,
     * consumed it on both edges and only forwards a result on success. */
    if (status != XRT_MANAGED_OK) {
        XrtManagedStatus dropped = xrt_managed_slot_drop(frame, input->source_slot);
        XR_CHECK(dropped == XRT_MANAGED_OK, "a failed append released its private source slot");
    }
    return status;
}
XRAY_API bool xrt_native_string_binding_prepare(uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (XR_LIKELY(status == XRT_MANAGED_OK)) return false;
    (void)xrt_fail_managed(xrt_exec_current(), status, source_id);
    return true;
}
XRAY_API XrtManagedStatus xrt_native_string_append_place(XrtPlace binding,
    const XrtStringBacking *suffix, uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XRT_PROVEN(owner->managed && owner->managed->backings.string,
        "a String binding exists only after its root published the String backings");
    return xrt_string_backing_append_place(binding, &owner->managed->backings, suffix);
}

/* The negative length a typed panic rejects is reported as its own code. */
static bool native_status_length(int64_t length, uint32_t source_id) {
    if (length >= 0) return true;
    (void)xrt_fail_typed(xrt_exec_current(), 422, source_id);
    return false;
}
static XR_AINLINE XrtManagedStatus native_array_create(const XrtArrayInput *input, uint32_t source_id,
    XrtManagedHeader **out) {
    const XrtBackingTypes *types = NULL;
    XRT_PROVEN(input, "generated Array literals pass their input");
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) {
        switch (input->kind) {
        case XRT_BACKING_ARRAY_I64: status=xrt_array_backing_i64_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_STRING: status=xrt_array_backing_string_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_U8: status=xrt_array_backing_u8_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_U64: status=xrt_array_backing_u64_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_U32: status=xrt_array_backing_u32_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_F64: status=xrt_array_backing_f64_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_BOOL: status=xrt_array_backing_bool_create(types,input->values,input->count,input->count,&made); break;
        case XRT_BACKING_ARRAY_RUNE: status=xrt_array_backing_rune_create(types,input->values,input->count,input->count,&made); break;
        default: XRT_PROVEN(false, "an Array literal names a scalar backing family"); XR_UNREACHABLE();
        }
    }
    *out = made;
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_array_create(const XrtArrayInput *input, uint32_t source_id) {
    XrtManagedHeader *made = NULL;
    native_status_failure(native_array_create(input, source_id, &made), source_id);
    return made;
}

XRAY_API XrtManagedStatus xrt_native_array_empty_checked(XrtBackingArrayKind kind, XrtManagedHeader **empty) {
    XRT_PROVEN((unsigned)kind < XRT_BACKING_ARRAY_COUNT && empty && !*empty,
        "a checked empty Array names a backing family and an empty output");
    XrtValueRoot *owner = NULL;
    XrtManagedStatus status = native_array_execution(&owner);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(owner, &types);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_array_backing_with_capacity_create(types, kind, 0, empty);
}

static XR_AINLINE XrtManagedStatus native_array_repeat(const XrtArrayItem *item, int64_t length, uint32_t source_id,
    XrtManagedHeader **made) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_array_backing_repeat_create(types,item,length,made);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_array_repeat(const XrtArrayItem *item, int64_t length,
    uint32_t source_id) {
    XrtManagedHeader *made = NULL;
    if (native_status_length(length, source_id))
        native_status_failure(native_array_repeat(item, length, source_id, &made), source_id);
    return made;
}
static XR_AINLINE XrtManagedStatus native_array_with_capacity(XrtBackingArrayKind kind, int64_t capacity,
    uint32_t source_id, XrtManagedHeader **made) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_with_capacity_create(types, kind, capacity, made);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_array_with_capacity(XrtBackingArrayKind kind, int64_t capacity,
    uint32_t source_id) {
    XrtManagedHeader *made = NULL;
    if (native_status_length(capacity, source_id))
        native_status_failure(native_array_with_capacity(kind, capacity, source_id, &made), source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_string_copy_bytes(const XrtStringBacking *string, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_copy_bytes_create(types,string,&made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API int64_t xrt_native_array_capacity(const XrtManagedHeader *array,
    XrtBackingArrayKind kind, uint32_t source_id) {
    int64_t capacity = 0;
    XrtManagedStatus status = xrt_array_backing_capacity(array,kind,&capacity);
    native_status_failure(status, source_id);
    return capacity;
}
XRAY_API XrtManagedHeader *xrt_native_array_reserve(const XrtManagedHeader *array, XrtBackingArrayKind kind,
    int64_t capacity, uint32_t source_id) {
    if (!native_status_length(capacity, source_id)) return NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_array_backing_reserve_create(types,kind,array,capacity,&made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_array_append_bytes(
    const XrtManagedHeader *prefix, const XrtManagedHeader *suffix, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_append_bytes_create(types, prefix, suffix, &made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API XrtManagedHeader *xrt_native_array_repeat_bytes(
    const XrtManagedHeader *source, int64_t distance, int64_t count, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_repeat_bytes_create(types, source, distance, count, &made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API void xrt_native_array_get(const XrtManagedHeader *array, XrtBackingArrayKind kind,
    int64_t index, XrtArrayItem *output, uint32_t source_id) {
    native_status_failure(xrt_array_backing_get((const XrtArrayBacking *)array, kind, index, output), source_id);
}
XRAY_API XrtManagedStatus xrt_native_capture_byte_get(const XrtManagedHeader *array, int64_t index, uint8_t *byte) {
    if (!byte) return XRT_MANAGED_ARGUMENT;
    XrtArrayItem item = {0};
    const XrtManagedStatus status = xrt_array_backing_get((const XrtArrayBacking *)array,
        XRT_BACKING_ARRAY_U8, index, &item);
    if (status == XRT_MANAGED_OK) *byte = item.value.u8;
    return status;
}
static XR_AINLINE XrtManagedStatus native_array_string_read_copy(const XrtManagedHeader *array, int64_t index,
    XrtManagedHeader **out) {
    XrtArrayItem item = {0};
    XrtManagedStatus status = xrt_array_backing_get((const XrtArrayBacking *)array, XRT_BACKING_ARRAY_STRING,
        index, &item);
    XrtManagedHeader *owner = status == XRT_MANAGED_OK ? &item.value.string->managed : NULL;
    if (owner && !xrt_managed_retain(owner)) { owner = NULL; status = XRT_MANAGED_REFCOUNT; }
    *out = owner;
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_array_string_read_copy(const XrtManagedHeader *array, int64_t index,
    uint32_t source_id) {
    XrtManagedHeader *owner = NULL;
    native_status_failure(native_array_string_read_copy(array, index, &owner), source_id);
    return owner;
}
XRAY_API XrtManagedHeader *xrt_native_array_display(const XrtManagedHeader *array, XrtBackingArrayKind kind,
    uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_array_backing_display_create(types,(const XrtArrayBacking *)array,kind,&made);
    native_status_failure(status, source_id);
    return made;
}
static XrtManagedStatus native_array_update_place(XrtValueRoot *owner, XrtPlace binding,
    XrtBackingArrayKind kind, const XrtArrayUpdate *update) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    return status == XRT_MANAGED_OK ? xrt_array_update_place(binding, kind, types, update) : status;
}

XRAY_API void xrt_native_array_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    const XrtArrayUpdate *update, uint32_t source_id) {
    native_status_failure(native_array_update_place(xrt_value_root_current(source_id), binding, kind, update),
        source_id);
}

XRAY_API XrtManagedStatus xrt_native_array_update_place_checked(XrtPlace binding, XrtBackingArrayKind kind,
    const XrtArrayUpdate *update) {
    XrtValueRoot *owner = NULL;
    XrtManagedStatus status = native_array_execution(&owner);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(binding.frame && !binding.external &&
        xrt_managed_frame_root(binding.frame) == xrt_native_values_existing_root(owner),
        "a checked update names a frame slot of the receiving activation");
    return native_array_update_place(owner, binding, kind, update);
}
XRAY_API XrtManagedStatus xrt_native_array_held_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    const XrtArrayUpdate *update, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    return status == XRT_MANAGED_OK ? xrt_array_held_update_place(binding, kind, types, update) : status;
}

#include "xnative_map_literal_value.inc.c"
XRAY_API XrtManagedHeader *xrt_native_map_create(const XrtMapInput *input, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XRT_PROVEN(input, "generated Map literals pass their input");
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_map_backing_create(types, input->keys, input->values, input->count, &made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API bool xrt_native_map_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    int64_t *value, uint32_t source_id) {
    bool found = false;
    XrtManagedStatus status = xrt_map_backing_get((const XrtMapBacking *)map, key, value, &found);
    native_status_failure(status, source_id);
    return found;
}
XRAY_API bool xrt_native_map_bool_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    bool *value, uint32_t source_id) {
    bool found = false;
    XrtManagedStatus status = xrt_map_bool_get((const XrtMapBacking *)map, key, value, &found);
    native_status_failure(status, source_id);
    return found;
}
XRAY_API bool xrt_native_map_f64_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    double *value, uint32_t source_id) {
    _Static_assert(sizeof(double) == sizeof(int64_t), "F64 Map storage preserves the entire scalar lane");
    bool found = false;
    int64_t bits = 0;
    XRT_PROVEN(value, "an f64 Map lookup has its output");
    XrtManagedStatus status = xrt_map_f64_get_bits((const XrtMapBacking *)map, key, &bits, &found);
    if (status == XRT_MANAGED_OK) memcpy(value, &bits, sizeof(bits));
    else native_status_failure(status, source_id);
    return found;
}
typedef enum CollectionProjection {
    COLLECTION_MAP_KEYS=XRT_MAP_KEYS,
    COLLECTION_MAP_VALUES=XRT_MAP_VALUES,
    COLLECTION_MAP_DISPLAY=XRT_MAP_DISPLAY,
    COLLECTION_SET_DISPLAY,
} CollectionProjection;
static XrtManagedStatus native_collection_project(const XrtManagedHeader *collection,
    CollectionProjection projection, const XrtMapValuesResolver *resolver, uint32_t source_id,
    XrtManagedHeader **made) {
    XRT_PROVEN(collection, "a projection reads a live collection");
    /* Even the lazy backing family may invoke an allocator callback. Pin the
     * source before either allocation so another root must detach it. */
    XrtManagedHeader *pin = (XrtManagedHeader *)collection;
    if (!xrt_managed_retain(pin)) return XRT_MANAGED_REFCOUNT;
    const XrtBackingTypes *types = NULL;
    XrtBoundInlineArray array = {0};
    XrtManagedStatus status = resolver ? resolver->resolve(resolver->context, &array) :
        xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK && resolver) {
        status = xrt_map_json_values_held((const XrtMapBacking *)collection, &array, made);
    } else if (status == XRT_MANAGED_OK) {
        switch (projection) {
        case COLLECTION_MAP_KEYS: case COLLECTION_MAP_VALUES:
            status = xrt_map_backing_snapshot_held(types, (const XrtMapBacking *)collection,
                projection == COLLECTION_MAP_KEYS, made);
            break;
        case COLLECTION_MAP_DISPLAY:
            status = xrt_map_backing_display_held(types, (const XrtMapBacking *)collection, made);
            break;
        case COLLECTION_SET_DISPLAY:
            status = xrt_set_backing_display_held(types, (const XrtSetBacking *)collection, made);
            break;
        }
    }
    xrt_managed_drop(pin);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_map_project(const XrtManagedHeader *map,
    XrtMapProjection projection, uint32_t source_id) {
    XRT_PROVEN(projection == XRT_MAP_KEYS || projection == XRT_MAP_VALUES || projection == XRT_MAP_DISPLAY,
        "lowering selects a Map projection");
    XrtManagedHeader *made = NULL;
    native_status_failure(native_collection_project(map, (CollectionProjection)projection, NULL, source_id, &made), source_id);
    return made;
}
XR_FUNCDEF XrtManagedHeader *xrt_map_json_values_publish(const XrtManagedHeader *map,
    const XrtMapValuesResolver *resolver, uint32_t source) {
    XRT_PROVEN(resolver && resolver->resolve, "a JSON values projection resolves its Array type");
    XrtManagedHeader *made = NULL;
    native_status_failure(native_collection_project(map, COLLECTION_MAP_VALUES, resolver, source, &made), source);
    return made;
}

typedef struct NativeMapValuesResolve {
    const XrtValueImage *image;
    uint32_t type;
} NativeMapValuesResolve;
static XrtManagedStatus native_map_values_resolve(void *context, XrtBoundInlineArray *out) {
    const NativeMapValuesResolve *call = context;
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner && owner->managed && call->image, "Map values resolve inside a prepared execution");
    return native_inline_array_lookup(owner->managed,call->image,call->type,out);
}
XRAY_API XrtManagedHeader *xrt_native_map_json_values(const XrtValueImage *image,
    uint32_t array_type, const XrtManagedHeader *map, uint32_t source) {
    NativeMapValuesResolve call = {image,array_type};
    const XrtMapValuesResolver resolver = {native_map_values_resolve,&call};
    return xrt_map_json_values_publish(map,&resolver,source);
}
XRAY_API XrtManagedHeader *xrt_native_set_display(const XrtManagedHeader *set, uint32_t source_id) {
    XrtManagedHeader *made = NULL;
    native_status_failure(native_collection_project(set, COLLECTION_SET_DISPLAY, NULL, source_id, &made), source_id);
    return made;
}
XRAY_API uint64_t xrt_string_hash(const XrtStringBacking *text) {
    return xrt_string_backing_hash(text);
}
XRAY_API int64_t xrt_native_map_index(const XrtManagedHeader *map, const XrtStringBacking *key, uint32_t source_id) {
    int64_t value = 0;
    if (!xrt_native_map_get(map, key, &value, source_id) && xrt_exec_current()->status == XRT_STATUS_OK)
        (void)xrt_fail_typed(xrt_exec_current(), 431, source_id);
    return value;
}
XRAY_API void xrt_native_map_update_place(XrtPlace binding,
    const XrtMapUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    bool applied = false;
    /* The binding's real Frame protects it during key retirement. */
    if (status == XRT_MANAGED_OK && binding.frame && !binding.external && binding.nulls == XRT_PLACE_NONNULL)
        status = xrt_map_try_update_local(binding.frame, binding.slot, update, &applied, removed);
    if (status == XRT_MANAGED_OK && !applied)
        status = xrt_map_update_place(binding, types, update, removed);
    native_status_failure(status, source_id);
}
XRAY_API void xrt_native_map_string_set_local(XrtPlace binding,
    const XrtStringBacking *key, const XrtStringBacking *value, uint32_t source_id) {
    XRT_PROVEN(binding.frame && !binding.external && binding.nulls == XRT_PLACE_NONNULL,
        "a local Map update names a non-null Frame binding");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
    if (status == XRT_MANAGED_OK) status = xrt_map_string_set_place(binding, billing, key, value);
    native_status_failure(status, source_id);
}

static void native_scalar_map_set_local(XrtPlace binding, const XrtStringBacking *key, int64_t value,
    bool floating, uint32_t source_id) {
    XRT_PROVEN(binding.frame && !binding.external && binding.nulls == XRT_PLACE_NONNULL,
        "a local Map update names a non-null Frame binding");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
    if (status == XRT_MANAGED_OK)
        status = floating ? xrt_map_f64_set_bits_local(binding.frame, binding.slot, billing, key, value) :
            xrt_map_bool_set_local(binding.frame, binding.slot, billing, key, value != 0);
    native_status_failure(status, source_id);
}
XRAY_API void xrt_native_map_bool_set_local(XrtPlace binding,
    const XrtStringBacking *key, bool value, uint32_t source_id) {
    native_scalar_map_set_local(binding, key, value, false, source_id);
}
XRAY_API void xrt_native_map_f64_set_local(XrtPlace binding,
    const XrtStringBacking *key, int64_t bits, uint32_t source_id) {
    native_scalar_map_set_local(binding, key, bits, true, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_set_create(const XrtSetInput *input, uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XRT_PROVEN(input, "generated Set literals pass their input");
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    XrtManagedHeader *made=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_set_backing_create(types,input->values,input->count,&made);
    native_status_failure(status, source_id);
    return made;
}
XRAY_API bool xrt_native_set_contains(const XrtManagedHeader *set, int64_t key, uint32_t source_id) {
    bool found=false;
    XrtManagedStatus status=xrt_set_backing_contains((const XrtSetBacking *)set,key,&found);
    native_status_failure(status, source_id);
    return found;
}
XRAY_API void xrt_native_set_update_place(XrtPlace binding,
    const XrtSetUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_set_update_place(binding,types,update,removed);
    native_status_failure(status, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_pod_display_create(const XrtPodDisplay *description, const void *bytes,
    uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_pod_display_create(types, description, bytes, &made);
    native_status_failure(status, source_id);
    return made;
}
static XrtManagedHeader *native_tuple_display_create(XrtExec *exec, const XrtValueImage *image, uint32_t type,
    const void *bytes, uint32_t source_id) {
    XRT_PROVEN(image && image->types && type && type <= image->type_count &&
        image->types[type - 1].kind == XRT_VALUE_TUPLE && (image->types[type - 1].flags & XRT_VALUE_INLINE_DISPLAY),
        "the compiler names a displayable Tuple type in its own image");
    struct XrtNativeValues *values = native_values(exec, source_id);
    if (!values) return NULL;
    const XrtModuleState *state = image == values->state_image ? values->state : NULL;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_capture_plan(values, image, state,
        (XrtManagedLease){0}, type, &plan);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_tuple_display_create(types, image, type, bytes, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_tuple_display_create(const XrtValueImage *image, uint32_t type,
    const void *bytes, uint32_t source_id) {
    return native_tuple_display_create(xrt_exec_current(), image, type, bytes, source_id);
}

XR_FUNCDEF XrtManagedStatus xrt_json_display_create(const XrtValueImage *image, uint32_t type,
    const XrtValuePlan *plan, const void *bytes, XrtManagedHeader **empty) {
    XRT_PROVEN(bytes && empty && !*empty && image && image->types && type && type <= image->type_count &&
        xrt_value_image_json_scalar_shape(image, type - 1), "a JSON display reads a JSON scalar into an empty output");

    uint64_t snapshot[2];
    memcpy(snapshot, bytes, sizeof(snapshot));
    XRT_PROVEN(xrt_value_json_input_valid(plan, snapshot), "a displayed JSON scalar is a valid value");
    XrtManagedHeader *pin = NULL;
    if (xrt_value_json_owns(((const unsigned char *)snapshot)[0])) {
        memcpy(&pin, snapshot + 1, sizeof(pin));
        if (!xrt_managed_retain(pin)) return XRT_MANAGED_REFCOUNT;
    }

    /* Binding metadata and the output may both invoke the provider; the
     * pinned input survives either. */
    XrtValueRoot *owner = xrt_value_root_active();
    XRT_PROVEN(owner && !owner->implicit && owner->managed && xrt_native_values_existing_root(owner),
        "a JSON display runs inside the receiving activation");
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!plan) {
        struct XrtNativeValues *values = owner->managed;
        const XrtModuleState *state = image == values->state_image ? values->state : NULL;
        status = native_capture_plan(values, image, state, (XrtManagedLease){0}, type, &plan);
        XRT_PROVEN(status != XRT_MANAGED_OK || xrt_value_json_input_valid(plan, snapshot),
            "a displayed JSON scalar is a valid value of its bound plan");
    }
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_json_display_held(types, image, type, snapshot, empty);
    xrt_managed_drop(pin);
    return status;
}

XR_FUNCDEF XrtManagedHeader *xrt_native_json_scalar_display_create(const XrtValueImage *image, uint32_t type,
    const void *bytes, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_json_display_create(image, type, NULL, bytes, &made);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source_id);
    return made;
}

#include "xnative_values_atomic.inc.c"
#include "xnative_values_channel.inc.c"
#include "xnative_values_iterator.inc.c"

/* Every MULTI runner reads the execution's value root. Its fixed descriptor
 * families are built here, before the first runner starts, and nothing
 * writes them again until retirement: the paths that build them on first use
 * then only find them built. */
XR_FUNC XrtManagedStatus xrt_native_values_share(XrtValueRoot *owner) {
    const XrtBackingTypes *backings = NULL;
    const XrtChannelTypes *channels = NULL, *string_channels = NULL;
    XrtValuePlan *element = NULL, *string_element = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &backings);
    if (status == XRT_MANAGED_OK) status = native_values_channel(owner, XRT_VALUE_I64, &channels, &element);
    if (status == XRT_MANAGED_OK) status = native_values_channel(owner, XRT_VALUE_STRING, &string_channels, &string_element);
    if (status == XRT_MANAGED_OK) status = native_atomic_cell_ops(owner->managed);
    if (status == XRT_MANAGED_OK) status = native_iterator_ops(owner->managed);
    return status;
}

XR_FUNCDEF void xrt_literal_registry_init(XrtLiteralRegistry *registry, XrtBillingOwner *billing) {
    atomic_init(&registry->tables, NULL);
    registry->billing = billing;
}
XR_FUNCDEF void xrt_literal_registry_dispose(XrtLiteralRegistry *registry) {
    XrtBillingOwner *billing = registry->billing;
    NativeLiteralTable *table = atomic_exchange_explicit(&registry->tables, NULL, memory_order_acquire);
    while (table) {
        NativeLiteralTable *next = table->next;
        for (uint32_t n = 0; n < table->count; ++n) {
            XrtManagedHeader *string = atomic_load_explicit(&table->strings[n], memory_order_relaxed);
            if (string) xrt_managed_immortal_release(&string, 1);
        }
        xrt_managed_metadata_free(billing, (void *)table->strings, (size_t)table->count * sizeof(*table->strings));
        xrt_managed_metadata_free(billing, table, sizeof(*table));
        table = next;
    }
}

static void native_values_retire_managed(struct XrtNativeValues *values) {
    XrtManagedStatus status = xrt_managed_root_destroy(&values->root);
    XR_CHECK(status == XRT_MANAGED_OK, "execution retirement runs outside every managed mutation");
    /* Frames may still hold literal Strings, which are immortal. Pinned
     * tables and Strings are left allocated on purpose. */
    if (!values->literals_pinned) xrt_literal_registry_dispose(&values->literals);
    for (NativeEnvironmentType *type = atomic_exchange_explicit(&values->environments, NULL, memory_order_acquire);
        type;) {
        NativeEnvironmentType *next = type->next;
        xrt_capture_type_drop(&type->capture);
        xrt_managed_metadata_free(values->billing,type,sizeof(*type));
        type = next;
    }
    for (NativeEnvironmentImage *image = atomic_exchange_explicit(&values->images, NULL, memory_order_acquire);
        image;) {
        NativeEnvironmentImage *next = image->next;
        native_image_free(values, image);
        image = next;
    }
    xrt_channel_types_drop(&values->channels);
    xrt_managed_ops_drop(values->atomic_cell_ops);
    values->atomic_cell_ops = NULL;
    xrt_managed_ops_drop(values->iterator_ops);
    values->iterator_ops = NULL;
    xrt_value_plan_drop(values->channel_i64);
    values->channel_i64 = NULL;
    xrt_value_plan_drop(values->channel_string);
    values->channel_string = NULL;
    xrt_backing_types_drop(&values->backings);
    values->state = NULL;
    values->state_image = NULL;
    values->borrowed_literals = NULL;
}

static XrOsIoStatus native_environment_snapshots_drain(XrtHostEnvironmentRetry **root,
    XrtEnvironmentSnapshotCloser close_snapshot) {
    XrOsIoStatus first = XR_OS_IO_OK;
    while (*root) {
        XrtHostEnvironmentRetry *pending = *root;
        const XrOsIoStatus status = xrt_host_environment_snapshot_close(pending, close_snapshot);
        if (status != XR_OS_IO_OK) {
            if (first == XR_OS_IO_OK) first = status;
            root = &pending->next;
        } else {
            *root = pending->next;
            native_environment_snapshot_free(pending);
        }
    }
    return first;
}

static XrOsIoStatus native_value_root_drain(XrtValueRoot *owner, XrtMetadataCloser close_metadata,
    XrtEnvironmentSnapshotCloser close_snapshot) {
    if (!owner || !owner->managed) return XR_OS_IO_OK;
    if (owner->draining || !close_metadata || !close_snapshot) return XR_OS_IO_BAD_ARGUMENT;
    owner->draining = true;
    struct XrtNativeValues *values = owner->managed;
    if (!values->retired) {
        native_values_retire_managed(values);
        values->retired = true;
    }
    if (values->metadata.handle) {
        intptr_t handle = values->metadata.handle;
        XrOsIoStatus status = close_metadata(&values->metadata);
        XR_CHECK(values->metadata.handle == (status == XR_OS_IO_OK ? 0 : handle),
            "metadata close consumes only on success and otherwise preserves the original handle");
        if (status != XR_OS_IO_OK) {
            owner->draining = false;
            return status;
        }
    }
    while (values->spilled || values->pending_path_mutations) {
        MetadataSpill **pending = values->spilled ? &values->spilled : &values->pending_path_mutations;
        MetadataSpill *spill = *pending;
        intptr_t handle = spill->owner.handle;
        XrOsIoStatus status = close_metadata(&spill->owner);
        XR_CHECK(spill->owner.handle == (status == XR_OS_IO_OK ? 0 : handle),
            "metadata close consumes only on success and otherwise preserves the original handle");
        if (status != XR_OS_IO_OK) {
            owner->draining = false;
            return status;
        }
        *pending = spill->next;
        xrt_managed_metadata_free(values->billing, spill, sizeof(*spill));
    }
    XrtBillingOwner *billing = values->billing;
    while (values->pending_system_queries) {
        SystemQuerySpill *pending = values->pending_system_queries;
        intptr_t handle = pending->owner.handle;
        XrOsIoStatus status = xr_os_io_system_close(&pending->owner);
        XR_CHECK(pending->owner.handle == (status == XR_OS_IO_OK ? 0 : handle),
            "system query close consumes only on success and otherwise preserves the handle");
        if (status != XR_OS_IO_OK) {
            owner->draining = false;
            return status;
        }
        values->pending_system_queries = pending->next;
        xrt_billing_finalizer_unregister(billing);
        xrt_managed_metadata_free(billing, pending, sizeof(*pending));
    }
    const XrOsIoStatus snapshot_status = native_environment_snapshots_drain(&values->environment_snapshots, close_snapshot);
    if (snapshot_status != XR_OS_IO_OK) {
        owner->draining = false;
        return snapshot_status;
    }
    XrOsIoStatus process_status = xrt_host_processes_drain(&values->processes, billing);
    XrOsIoStatus directory_status = xrt_host_directory_drain(&values->directories, billing);
    XrOsIoStatus pipe_status = xrt_host_pipes_drain(&values->pipes, billing);
    XrOsIoStatus status = process_status != XR_OS_IO_OK ? process_status : directory_status;
    if (status == XR_OS_IO_OK) status = pipe_status;
    if (values->processes.first || values->directories.first || values->pipes.first || values->pipes.retained_transfers) {
        owner->draining = false;
        return status;
    }
    owner->managed = NULL;
    xrt_managed_metadata_free(billing, values, sizeof(*values));
    xrt_billing_owner_drop(billing);
    owner->draining = false;
    return status;
}

XR_FUNC XrOsIoStatus xrt_value_root_drain_with(XrtValueRoot *owner, XrtMetadataCloser close_metadata) {
    return native_value_root_drain(owner, close_metadata, xr_os_io_environment_snapshot_close);
}

XR_FUNC XrOsIoStatus xrt_value_root_drain_environment_with(XrtValueRoot *owner, XrtEnvironmentSnapshotCloser close_snapshot) {
    return native_value_root_drain(owner, xr_os_io_file_metadata_close, close_snapshot);
}

XR_FUNC XrOsIoStatus xrt_value_root_drain(XrtValueRoot *owner) {
    return xrt_value_root_drain_with(owner, xr_os_io_file_metadata_close);
}
