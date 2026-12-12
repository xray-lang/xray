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
XRAY_API_NORET void xrt_native_managed_failure(XrtManagedStatus status, uint32_t source_id) {
    XR_CHECK(status != XRT_MANAGED_OK, "managed failure preserves a real failing kernel result");
    if (status == XRT_MANAGED_DEADLOCK) xrt_sched_raise_deadlock(xrt_execution_tasks(), source_id);
    xrt_value_failure(xrt_managed_value_status(status), source_id);
}

XRAY_API_NORET void xrt_native_managed_call_failure(uint64_t fault, uint32_t call_site) {
    uint32_t status = (uint32_t)fault, site = (uint32_t)(fault >> 32);
    XR_CHECK(status > XRT_MANAGED_OK && status <= XRT_MANAGED_DEADLOCK && site <= value_binding.sources,
        "the checked call reports a valid managed status and source id");
    xrt_native_managed_failure((XrtManagedStatus)status, site ? site : call_site);
}

static bool native_values_accepts_work(const XrtValueRoot *owner) {
    return xrt_value_root_storage_empty(owner) &&
        (!owner->managed || (!owner->managed->retired && !owner->managed->metadata.handle &&
            !owner->managed->spilled));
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
    if (!xrt_value_root_empty(owner) || !billing) return XRT_MANAGED_ARGUMENT;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    return native_values_initialize(owner,billing);
}

static XrtManagedStatus native_values_prepare(XrtValueRoot *owner, XrtBillingOwner **output,
    const XrtBillingOwner *monitoring_parent) {
    if (!native_values_accepts_work(owner) || !output || *output) return XRT_MANAGED_ARGUMENT;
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
    if (!xrt_value_root_empty(owner) || !xrt_billing_tracks_live_values(domain_owner))
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    return native_values_prepare(owner, &billing, domain_owner);
}

XR_FUNC XrtManagedStatus xrt_native_values_prepare_child(XrtValueRoot *child, const XrtValueRoot *parent) {
    if (!xrt_value_root_empty(child) || !native_values_accepts_work(parent) || child == parent)
        return XRT_MANAGED_ARGUMENT;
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
    XrtManagedLiveValues counts = {0};
    if (!xrt_native_values_live_counters(xrt_value_root_current(source_id), &counts))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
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
    if (!owner || owner->implicit || !output || *output) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = xrt_native_values_prepare(owner, billing);
    if (status == XRT_MANAGED_OK)
        *output = owner == value_binding.root && value_binding.metadata ? value_binding.metadata :
            &owner->managed->metadata;
    return status;
}
XR_FUNC XrtManagedStatus xrt_native_values_metadata_reserve(XrtValueRoot *owner, XrtBillingOwner *billing,
    XrOsFileMetadataOwner **output) {
    if (!native_values_accepts_work(owner) || owner->implicit || !owner->managed ||
        owner->managed->billing != billing || !output || *output)
        return XRT_MANAGED_ARGUMENT;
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
    if (!xrt_value_root_storage_empty(root) || root->implicit || !root->managed || root->managed->retired ||
        !billing || !empty || *empty) return XRT_MANAGED_ARGUMENT;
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
    if (!native_values_accepts_work(owner) || !output || *output) return XRT_MANAGED_ARGUMENT;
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

static struct XrtNativeValues *native_values(uint32_t source_id) {
    struct XrtNativeValues *values = NULL;
    XrtManagedStatus status = native_values_prepare_root(xrt_value_root_current(source_id), &values);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return values;
}

XRAY_API XrtManagedRoot *xrt_native_managed_root(uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedRoot **slot = native_frame_root_slot(owner);
    if (native_values_accepts_work(owner) && slot && *slot) return *slot;
    (void)native_values(source_id);
    return *native_frame_root_slot(owner);
}
XRAY_API XrtManagedStatus xrt_native_managed_root_checked(XrtManagedRoot **empty) {
    XrtValueRoot *owner = xrt_value_root_active();
    if (!empty || *empty || !owner || owner->implicit) return XRT_MANAGED_ARGUMENT;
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
    if (!source || (code.context ? !code.retain || !code.drop : code.retain || code.drop)) return XRT_MANAGED_ARGUMENT;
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

static XrtBoundInlineArray native_inline_array(const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundInlineArray binding = {0};
    XrtManagedStatus status = native_inline_array_lookup(native_values(source), image, type, &binding);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return binding;
}

static XrtValueRoot *native_frame_execution(XrtManagedFrame *frame) {
    XrtValueRoot *owner = xrt_value_root_active();
    if (!owner || owner->implicit || !native_values_accepts_work(owner)) return NULL;
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    return root && xrt_managed_frame_root(frame) == root ? owner : NULL;
}

/* Run after the cold plan setup. No call can observe or change the private
 * destination between this inspection and the backing worker's own guard. */
static XrtManagedStatus native_array_empty_slot(XrtManagedFrame *frame, size_t slot) {
    XrtManagedSlotLocation location = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &location);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_managed_domain_enter(location);
    if (status != XRT_MANAGED_OK) return status;
    if (*location.owner || location.pending->value || location.pending->allocation_bytes)
        status = XRT_MANAGED_ARGUMENT;
    xrt_managed_domain_leave(location);
    return status;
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

static XrtManagedStatus parallel_map_construct(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, size_t count, XrtParallelMapFill fill, const void *context,
    XrtExecutionFailure *failure) {
    XrtManagedStatus status = native_array_empty_slot(frame, slot);
    if (status != XRT_MANAGED_OK) return status;

    XrtManagedHeader *pending = NULL;
    status = kind == XRT_BACKING_ARRAY_STRING ?
        xrt_array_backing_string_map_prepare(frame, slot, types, count, &pending) :
        xrt_array_backing_scalar_prepare(frame, slot, types, kind, count, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtArrayBacking *array = (XrtArrayBacking *)pending;
    status = fill(context, array->elements, failure);
    if (status == XRT_MANAGED_OK && !failure->kind) {
        array->length = count;
        status = xrt_managed_slot_commit(frame, slot);
        if (status == XRT_MANAGED_OK) return status;
    }
    XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK, "unpublished batch results retire after the join");
    return status;
}

static XrtManagedStatus parallel_map(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    if (!callback || count < 0 || workers < 0 || !failure || failure->kind ||
        (count && start > INT64_MAX - (count - 1))) return XRT_MANAGED_ARGUMENT;
    if ((uint64_t)count > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    XrtParallelMapRequest request = {start, count, workers, callback, context};
    return parallel_map_construct(frame, slot, types, kind, (size_t)count, parallel_map_run, &request, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_scalar(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    if (kind == XRT_BACKING_ARRAY_STRING) return XRT_MANAGED_ARGUMENT;
    return parallel_map(frame, slot, types, kind, start, count, workers, callback, context, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_string(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, int64_t start, int64_t count, int64_t workers,
    XrtParallelMapLane callback, void *context, XrtExecutionFailure *failure) {
    return parallel_map(frame, slot, types, XRT_BACKING_ARRAY_STRING, start, count, workers, callback, context, failure);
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
    if (status == XRT_MANAGED_OK && !failure->kind && disposition) return XRT_MANAGED_ARGUMENT;
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_plan_map_scalar(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtPlanI64Dispatch *plan, int64_t start,
    XrtParallelPlanMapLane callback, void *context, XrtExecutionFailure *failure) {
    if (kind == XRT_BACKING_ARRAY_STRING || !plan || !callback || plan->count < 0 || plan->workers < 0 ||
        !failure || failure->kind || (plan->count && start > INT64_MAX - (plan->count - 1))) return XRT_MANAGED_ARGUMENT;
    XrtParallelPlanMap request = {plan, start, callback, context};
    if ((uint64_t)plan->count > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
    return parallel_map_construct(frame, slot, types, kind,
        (size_t)plan->count, parallel_plan_map_run, &request, failure);
}

typedef struct XrtMapIntoArray {
    XrtBackingArrayKind kind;
    XrtArrayBacking *array;
} XrtMapIntoArray;

static XrtManagedStatus map_into_array(XrtManagedHeader *value, void *context) {
    XrtMapIntoArray *output = context;
    if (!xrt_backing_array_matches(value, output->kind)) return XRT_MANAGED_ARGUMENT;
    XrtArrayBacking *array = (XrtArrayBacking *)value;
    if (array->length > array->capacity) return XRT_MANAGED_ARGUMENT;
    output->array = array;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus map_into_prepare(const XrtPlaceReplacement *reservation, XrtManagedOps *ops,
    size_t capacity, size_t stride, XrtArrayBacking **output) {
    XrtManagedHeader *pending = NULL;
    XrtManagedStatus status = xrt_managed_slot_reserved_prepare_scalar_tail(reservation,
        ops, sizeof(XrtArrayBacking) + capacity * stride, &pending);
    if (status == XRT_MANAGED_OK) {
        *output = (XrtArrayBacking *)pending;
        XR_DCHECK((*output)->capacity == capacity && !(*output)->length,
            "the pending Array starts with an empty initialized prefix");
    }
    return status;
}

static XrtManagedStatus map_into_dispatch(XrtPlaceReplacement *reservation, XrtManagedOps *ops,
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
    XrtArrayBacking *candidate = NULL;
    if (status == XRT_MANAGED_OK && !use_tail)
        status = map_into_prepare(reservation, ops, capacity, stride, &candidate);
    if (status != XRT_MANAGED_OK) return status;

    unsigned char *output = use_tail ? array->elements + array->length * stride : candidate->elements;
    /* Workers only borrow disjoint bytes. The scheduler catches their failures
     * inside private frame chains and joins before the caller closes its reservation. */
    status = fill(context, output, failure);
    if (status != XRT_MANAGED_OK || failure->kind) return status;

    if (reuse && xr_signed_rc_unique(&array->managed.references)) {
        if (count) memmove(array->elements, output, count * stride);
        array->length = count;
        return XRT_MANAGED_OK;
    }
    /* An owner retained during dispatch still observes the original prefix. */
    if (use_tail) {
        status = map_into_prepare(reservation, ops, array->capacity, stride, &candidate);
        if (status != XRT_MANAGED_OK) return status;
        if (count) memcpy(candidate->elements, output, count * stride);
    }
    candidate->length = count;
    status = xrt_managed_slot_reserved_commit(reservation);
    if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(reservation);
    return status;
}

static XrtManagedStatus parallel_map_into(const XrtPlace *binding,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types,
    XrtBackingArrayKind kind, uint64_t count, XrtParallelMapFill fill, const void *context,
    XrtExecutionFailure *failure) {
    const size_t stride = xrt_backing_array_stride(kind);
    if (!xrt_execution_tasks() || !binding || binding->nulls != XRT_PLACE_NONNULL || !types ||
        !stride || kind == XRT_BACKING_ARRAY_STRING || !types->arrays[kind] || !failure || failure->kind)
        return XRT_MANAGED_ARGUMENT;
    if (count > (SIZE_MAX - sizeof(XrtArrayBacking)) / stride)
        return XRT_MANAGED_OVERFLOW;
    XrtPlaceReplacement reservation = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(*binding, frame, temporary, &reservation);
    if (status != XRT_MANAGED_OK) return status;
    XrtMapIntoArray output = {.kind=kind};
    status = xrt_managed_slot_reserved_apply(&reservation, map_into_array, &output);
    if (status == XRT_MANAGED_OK)
        status = map_into_dispatch(&reservation, types->arrays[kind], output.array,
            (size_t)count, stride, fill, context, failure);
    XR_CHECK(xrt_place_replacement_end(&reservation) == XRT_MANAGED_OK,
        "the caller retires the scratch and releases both domains after the join");
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_map_into_scalar(const XrtPlace *binding,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types, XrtBackingArrayKind kind,
    const XrtParallelMapRequest *request, XrtExecutionFailure *failure) {
    if (!request || !request->callback || request->count < 0 || request->workers < 0 ||
        (request->count && request->start > INT64_MAX - (request->count - 1))) return XRT_MANAGED_ARGUMENT;
    return parallel_map_into(binding, frame, temporary, types, kind, (uint64_t)request->count,
        parallel_map_run, request, failure);
}

XR_FUNCDEF XrtManagedStatus xrt_parallel_plan_map_into_scalar(const XrtPlace *binding,
    XrtManagedFrame *frame, size_t temporary, const XrtBackingTypes *types, XrtBackingArrayKind kind,
    const XrtPlanI64Dispatch *plan, int64_t start, XrtParallelPlanMapLane callback,
    void *context, XrtExecutionFailure *failure) {
    if (!plan || !callback || plan->count < 0 || plan->workers < 0 ||
        (plan->count && start > INT64_MAX - (plan->count - 1))) return XRT_MANAGED_ARGUMENT;
    XrtParallelPlanMap request = {plan, start, callback, context};
    return parallel_map_into(binding, frame, temporary, types, kind, (uint64_t)plan->count,
        parallel_plan_map_run, &request, failure);
}

typedef struct XrtNativeMapScalar {
    XrtBackingArrayKind kind;
    XrtNativeScalarMapper body;
    uintptr_t environment;
} XrtNativeMapScalar;

static bool native_map_scalar_body_valid(XrtBackingArrayKind kind, XrtNativeScalarMapper body) {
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

XRAY_API void xrt_native_parallel_map_scalar(XrtManagedFrame *frame, size_t slot, XrtBackingArrayKind kind,
    int64_t start, int64_t count, int64_t workers, XrtNativeScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !native_map_scalar_body_valid(kind, body)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeMapScalar map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_scalar(frame, slot, types, kind, start, count, workers, native_map_scalar_lane, &map, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    XrtManagedFrame *landing = NULL;
    void *slots = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &landing, &slots);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, map->source);
    map->lane(&map->body, landing, slots, start, begin, end, output, map->source);
    status = xrt_managed_frame_leave(root, landing);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, map->source);
}

XRAY_API void xrt_native_parallel_map_string(XrtManagedFrame *frame, size_t slot, int64_t start,
    int64_t count, int64_t workers, XrtFunction body, XrtNativeStringMapLane lane, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !body.entry || !lane) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeStringMap map = {body, lane, source};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_string(frame, slot, types, start, count, workers,
            native_map_string_lane, &map, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_parallel_map_into_scalar(const XrtPlace *binding,
    XrtManagedFrame *frame, size_t temporary, XrtBackingArrayKind kind, int64_t start, int64_t count,
    int64_t workers, XrtNativeScalarMapper body, uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !native_map_scalar_body_valid(kind, body)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativeMapScalar map = {kind, body, environment};
    const XrtParallelMapRequest request = {start, count, workers, native_map_scalar_lane, &map};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_map_into_scalar(binding, frame, temporary, types, kind, &request, &failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
}

XRAY_API XrtManagedStatus xrt_native_array_inline_empty_checked(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner) return XRT_MANAGED_ARGUMENT;
    XrtBoundInlineArray binding = {0};
    XrtManagedStatus status = native_inline_array_lookup(owner->managed, image, type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    status = native_array_empty_slot(frame, slot);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_array_backing_inline_create(frame, slot, binding.ops, NULL, 0, 0);
}

static const XrtValueImageType *native_image_element(const XrtValueImage *image,
    uint32_t type, XrtValueKind kind) {
    if (!image || !image->types || !type || type > image->type_count) return NULL;
    const XrtValueImageType *row = &image->types[type - 1];
    return row->kind == kind && row->element && row->element < type ? &image->types[row->element - 1] : NULL;
}

static XrtManagedStatus native_dynamic_array_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, bool json, const void *rows, size_t count) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;

    XrtJsonArrayInputs inputs = {0};
    XrtBoundInlineArray binding = {0};
    if (json) status = xrt_array_json_inputs_pin(rows, count, &inputs);
    if (status == XRT_MANAGED_OK) status = native_inline_array_lookup(owner->managed, image, type, &binding);
    xrt_managed_domain_leave(guard);
    if (status == XRT_MANAGED_OK) {
        status = json ? xrt_array_backing_json_create_pinned(frame, slot, binding.ops, count, &inputs) :
            xrt_array_backing_inline_create(frame, slot, binding.ops, rows, count, count);
    }
    xrt_array_json_inputs_drop(&inputs);
    return status;
}

XRAY_API void xrt_native_array_inline_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const void *rows, size_t count, uint32_t source) {
    XrtManagedStatus status;
    const XrtValueImageType *element = native_image_element(image, type, XRT_VALUE_ARRAY_INLINE);
    if (element && element->dynamic_owners) {
        bool json = xrt_value_image_json_scalar_shape(image, (uint32_t)(element - image->types));
        status = native_dynamic_array_create(frame, slot, image, type, json, rows, count);
    } else {
        XrtBoundInlineArray binding = native_inline_array(image,type,source);
        status = xrt_array_backing_inline_create(frame,slot,binding.ops,rows,count,count);
    }
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
XRAY_API void xrt_native_array_inline_class_append(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, XrtManagedHeader *item, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(place.frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundInlineArray binding = native_inline_array(image, type, source);
    XrtManagedStatus status = xrt_array_backing_inline_class_append(place, place.frame, temporary,
        binding.ops, binding.element, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_array_inline_aggregate_append(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(place.frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundInlineArray binding = native_inline_array(image, type, source);
    XrtManagedStatus status = xrt_array_backing_inline_aggregate_append(place, place.frame, temporary,
        binding.ops, binding.element, row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_array_inline_aggregate_set(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, int64_t index, const void *row, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(place.frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundInlineArray binding = native_inline_array(image, type, source);
    XrtManagedStatus status = xrt_array_backing_inline_aggregate_set(place, place.frame, temporary,
        binding.ops, binding.element, index, row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_array_inline_nested_set(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, int64_t index, XrtManagedHeader *item, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(place.frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundInlineArray binding = native_inline_array(image, type, source);
    XrtManagedStatus status = xrt_array_backing_inline_nested_set(place, temporary, binding.ops, index, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

static void native_array_json_edit(XrtPlace place, size_t temporary, const XrtValueImage *image,
    uint32_t type, const void *row, bool setting, int64_t index, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(place.frame);
    const XrtValueImageType *element = native_image_element(image, type, XRT_VALUE_ARRAY_INLINE);
    if (!owner || !row || !element ||
        !xrt_value_image_json_scalar_shape(image, (uint32_t)(element - image->types)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);

    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(place.frame, temporary, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);

    uint64_t snapshot[2];
    memcpy(snapshot, row, sizeof(snapshot));
    XrtJsonArrayInputs input = {0};
    XrtBoundInlineArray binding = {0};
    status = xrt_array_json_inputs_pin(snapshot, 1, &input);
    if (status == XRT_MANAGED_OK) status = native_inline_array_lookup(owner->managed, image, type, &binding);
    xrt_managed_domain_leave(guard);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_json_edit_pinned(place, temporary, binding.ops, &input, setting, index);
    xrt_array_json_inputs_drop(&input);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_array_json_append(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    native_array_json_edit(place, temporary, image, type, row, false, 0, source);
}
XRAY_API void xrt_native_array_json_set(XrtPlace place, size_t temporary,
    const XrtValueImage *image, uint32_t type, int64_t index, const void *row, uint32_t source) {
    native_array_json_edit(place, temporary, image, type, row, true, index, source);
}
XRAY_API const void *xrt_native_array_inline_at(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, int64_t index, uint32_t source) {
    XrtBoundInlineArray binding = native_inline_array(image,type,source);
    const void *row = NULL;
    XrtManagedStatus status = xrt_array_backing_inline_at((const XrtArrayBacking *)owner,binding.element,index,&row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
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
    if (!slot.owner || !*slot.owner || !slot.busy || *slot.busy || !slot.pending ||
        slot.pending->value || slot.pending->allocation_bytes) return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *execution = native_frame_execution(place.frame);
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
        !binding->owner || !binding->busy || !binding->root || binding->root != native_current_frame_root())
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
    if (!root || !native_values_accepts_work(root) || !root->managed) return XRT_MANAGED_ARGUMENT;
    const struct XrtNativeValues *values = root->managed;
    if (values->state && values->state_image == image) return xrt_module_state_class(values->state, type, binding);
    NativeEnvironmentImage *head = atomic_load_explicit(&values->images, memory_order_acquire);
    const NativeEnvironmentImage *bound = find_environment_image(head, image, (XrtManagedLease){0});
    return bound ? xrt_value_image_class(bound->plans, type, binding) : XRT_MANAGED_ARGUMENT;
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
    if (!image || !type || !owner || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_socket_binding_matches(binding) || !xrt_class_backing_matches(owner, binding.plan))
        return XRT_MANAGED_ARGUMENT;
    *empty = binding.plan;
    return XRT_MANAGED_OK;
}

static XrtBoundClass native_class(const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_lookup(native_values(source), image, type, &binding);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return binding;
}

XR_FUNC XrtManagedStatus xrt_native_values_bound_class_plan(const XrtValueRoot *root,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan **empty) {
    if (!empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(root, image, type, &binding);
    if (status == XRT_MANAGED_OK) *empty = binding.plan;
    return status;
}
static XrtBoundClass native_class_bound(const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_class_bound_lookup(xrt_value_root_active(), image, type, &binding);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return binding;
}

XRAY_API XrtManagedStatus xrt_native_net_connect_begin(XrtConnectWait *wait,
    const XrtNativeConnectCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass binding = native_class(call->image, call->type, source);
    XrOsConnectStatus status;
    return xrt_native_connect_begin(call->address, call->port, call->deadline, binding, wait,
        call->frame, call->slot, &status);
}

XRAY_API XrtManagedStatus xrt_native_net_connect_finish(XrtConnectWait *wait) {
    XrOsConnectStatus status;
    return xrt_native_connect_finish(wait, &status);
}

XRAY_API void xrt_native_net_conn_close(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_connect_socket_close(owner, binding.plan);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API bool xrt_native_net_conn_shutdown(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t direction, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    bool shut_down = false;
    XrtManagedStatus status = xrt_connect_socket_shutdown(owner, binding.plan, direction, &shut_down);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return shut_down;
}

XRAY_API bool xrt_native_net_conn_set_deadline(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t deadline, int64_t direction, uint32_t source) {
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(image, type, owner, &plan);
    bool changed = false;
    if (status == XRT_MANAGED_OK)
        status = xrt_connect_socket_set_deadline(owner, plan, deadline, direction, &changed);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return changed;
}

XRAY_API bool xrt_native_net_conn_is_tls(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    bool tls;
    XrtManagedStatus status = xrt_connect_socket_is_tls(owner, binding.plan, &tls);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return tls;
}

XRAY_API int64_t xrt_native_net_conn_fd(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    int64_t descriptor;
    XrtManagedStatus status = xrt_connect_socket_fd(owner, binding.plan, &descriptor);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return descriptor;
}

XRAY_API int64_t xrt_native_net_conn_last_code(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    int64_t code;
    XrtManagedStatus status = xrt_connect_socket_last_code(owner, binding.plan, &code);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return code;
}

static XrOsUdpPeer native_datagram_peer(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    XrOsUdpPeer peer;
    XrtManagedStatus status = xrt_connect_socket_udp_peer(owner, binding.plan, &peer);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return peer;
}

XRAY_API int64_t xrt_native_net_udp_peer_port(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    return native_datagram_peer(image, type, owner, source).port;
}

XRAY_API void xrt_native_net_udp_peer_host(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    const XrOsUdpPeer peer = native_datagram_peer(image, type, owner, source);
    xrt_native_string_create(frame, slot, peer.host, strlen(peer.host), source);
}

XRAY_API int64_t xrt_native_net_conn_last_errno(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    int64_t error;
    XrtManagedStatus status = xrt_connect_socket_last_errno(owner, binding.plan, &error);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return error;
}

XRAY_API void xrt_native_host_file_open_write(uint32_t callable, const XrtNativeFileOpen *call, uint32_t source) {
    if (!call || xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_OPEN_WRITE)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass binding = native_class(call->image, call->type, source);
    xrt_host_file_open_publish(&call->output, binding, call->path, call->append, source);
}

static XrtBoundClass native_file_class(const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    XrtValuePlanSpec spec;
    if (xrt_value_plan_view(binding.plan, &spec) != XRT_MANAGED_OK ||
        spec.class_storage != XR_NATIVE_DECLARATION_FILE_STORAGE)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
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
    if (xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK || spec.kind != XRT_VALUE_NULLABLE ||
        spec.size != sizeof(XrtHostNullableOwner) || spec.alignment != _Alignof(XrtHostNullableOwner) ||
        spec.owned_count != 1 || spec.owned_offsets[0] != owner ||
        spec.nullable.tag_offset != offsetof(XrtHostNullableOwner, present) || spec.nullable.payload_offset != owner)
        return XRT_MANAGED_ARGUMENT;
    *element = spec.nullable.element;
    return XRT_MANAGED_OK;
}

static const XrtValuePlan *native_host_optional_element(const XrtValueImage *image, uint32_t type, uint32_t source) {
    const XrtValuePlan *element = NULL;
    XrtManagedStatus status = native_host_optional_element_status(native_values(source), image, type, &element);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return element;
}

XR_FUNC XrtManagedStatus xrt_native_values_optional_element(const XrtValueRoot *root,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan **empty) {
    if (!root || !native_values_accepts_work(root) || !root->managed || !empty || *empty)
        return XRT_MANAGED_ARGUMENT;
    return native_host_optional_element_status(root->managed, image, type, empty);
}

XR_FUNC XrtBoundClass xrt_native_tls_context_result_binding(const XrtValueImage *image, uint32_t type, uint32_t source) {
    const XrtValuePlan *element = native_host_optional_element(image, type, source);
    const uint32_t inner = image->types[type - 1].nullable_element;
    XrtBoundClass binding = native_class(image, inner, source);
    if (binding.plan != element || !xrt_tls_context_ops_match(binding.ops, binding.plan))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    return binding;
}

static void native_net_udp_open(const XrtNativeUdpBindCall *call, bool multicast, int64_t ttl,
    bool loopback, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *element = native_host_optional_element(call->image, call->result_type, source);
    const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass binding = native_class(call->image, type, source);
    if (binding.plan != element) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtHostNullableSlots result = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtManagedStatus status = multicast ?
        xrt_net_udp_multicast_bind(&result, binding, call->address, call->port, ttl, loopback) :
        xrt_net_udp_bind(&result, binding, call->port, call->address);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_net_udp_bind(const XrtNativeUdpBindCall *call, uint32_t source) {
    native_net_udp_open(call, false, 0, false, source);
}

XRAY_API void xrt_native_net_udp_multicast_bind(const XrtNativeUdpMulticastBindCall *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    native_net_udp_open(&call->bind, true, call->ttl, call->loopback, source);
}

XRAY_API void xrt_native_net_listen(const XrtNativeListenerCall *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *element = native_host_optional_element(call->image, call->result_type, source);
    const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass binding = native_class(call->image, type, source);
    if (binding.plan != element) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtHostNullableSlots result = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtListenerOptions options = {.port=call->port,.backlog=call->backlog,.force_ipv4=call->force_ipv4};
    XrtManagedStatus status = xrt_listener_open(&result, binding, options, source);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_buffer_storage_allocate(const XrtValueImage *image, uint32_t type,
    XrtManagedFrame *frame, size_t temporary, uint32_t callable, int64_t length, int64_t alignment, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    XrtManagedStatus status = xrt_buffer_storage_allocate(frame, temporary, binding, callable, length, alignment);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_buffer_storage_borrow_pointer(const XrtValueImage *image, uint32_t pointer_type,
    XrtManagedFrame *frame, size_t temporary, const XrtManagedHeader *owner, uint32_t storage_type, uint32_t source) {
    XrtBoundClass source_storage = native_class_bound(image, storage_type, source);
    XrtBoundClass pointer = native_class(image, pointer_type, source);
    XrtManagedStatus status = xrt_buffer_storage_borrow_pointer(frame, temporary, pointer, owner, source_storage);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_buffer_pointer_readonly(const XrtValueImage *image, uint32_t type,
    XrtManagedFrame *frame, size_t temporary, const XrtManagedHeader *owner, uint32_t source_type, uint32_t source) {
    XrtBoundClass input = native_class_bound(image, source_type, source);
    XrtBoundClass output = native_class(image, type, source);
    XrtManagedStatus status = xrt_buffer_pointer_readonly(frame, temporary, output, owner, input);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_buffer_pointer_offset(const XrtValueImage *image, uint32_t type,
    XrtManagedFrame *frame, size_t temporary, const XrtManagedHeader *owner, int64_t offset, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_buffer_pointer_offset(frame, temporary, binding, owner, offset);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API uint8_t xrt_native_buffer_pointer_load(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t offset, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    uint8_t value;
    XrtManagedStatus status = xrt_buffer_pointer_load(owner, binding, offset, &value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return value;
}

XRAY_API void xrt_native_buffer_pointer_store(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t offset, uint8_t value, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_buffer_pointer_store(owner, binding, offset, value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_buffer_pointer_copy(const XrtValueImage *image, uint32_t destination_type,
    const XrtManagedHeader *destination, uint32_t source_type, const XrtManagedHeader *source_pointer,
    int64_t length, bool overlapping, uint32_t source) {
    XrtBoundClass to = native_class_bound(image, destination_type, source);
    XrtBoundClass from = native_class_bound(image, source_type, source);
    XrtManagedStatus status = xrt_buffer_pointer_copy(destination, to, source_pointer, from, length, overlapping);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API XrtManagedStatus xrt_native_buffer_readonly_window(const XrtValueImage *image, const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, uint32_t storage_type, uint32_t source) {
    return xrt_buffer_storage_readonly_window(home, owner, native_class_bound(image, storage_type, source));
}

XRAY_API XrtManagedStatus xrt_native_buffer_mutable_window(const XrtValueImage *image, const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, uint32_t storage_type, const XrtManagedHeader *pointer, uint32_t pointer_type,
    int64_t length, uint32_t source) {
    XrtBoundClass storage = native_class_bound(image, storage_type, source);
    XrtBoundClass ptr = native_class_bound(image, pointer_type, source);
    return xrt_buffer_storage_mutable_window(home, owner, storage, pointer, ptr, length);
}

XRAY_API int64_t xrt_native_buffer_storage_length(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    int64_t length;
    XrtManagedStatus status = xrt_buffer_storage_length(owner, binding, &length);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return length;
}

XRAY_API uint8_t xrt_native_buffer_storage_resize(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, int64_t length, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    bool resized = false;
    XrtManagedStatus status = xrt_buffer_storage_resize(owner, binding, length, &resized);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return resized;
}

XRAY_API int64_t xrt_native_net_listener_fd(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    int64_t descriptor;
    XrtManagedStatus status = xrt_listener_fd(owner, binding.plan, &descriptor);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return descriptor;
}

XRAY_API int64_t xrt_native_net_listener_port(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    int64_t port;
    XrtManagedStatus status = xrt_listener_port(owner, binding.plan, &port);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return port;
}

XRAY_API int64_t xrt_native_net_listener_last_code(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    int64_t code;
    XrtManagedStatus status = xrt_listener_last_code(owner, binding.plan, &code);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return code;
}

XRAY_API int64_t xrt_native_net_listener_last_errno(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    int64_t error;
    XrtManagedStatus status = xrt_listener_last_errno(owner, binding.plan, &error);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return error;
}

XRAY_API void xrt_native_net_listener_close(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_listener_close(owner, binding.plan);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API bool xrt_native_net_accept_deadline(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *owner, int64_t deadline, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    bool result = false;
    XrtManagedStatus status = xrt_listener_set_deadline(owner, binding.plan, deadline, &result);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return result;
}

XRAY_API XrtManagedStatus xrt_native_net_accept_begin(XrtAcceptWait *wait,
    const XrtNativeNetAcceptCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *element = native_host_optional_element(call->image, call->result_type, source);
    uint32_t type = call->image->types[call->result_type - 1].nullable_element;
    XrtBoundClass connection = native_class(call->image, type, source);
    if (connection.plan != element) return XRT_MANAGED_ARGUMENT;
    XrtBoundClass listener = native_class_bound(call->image, call->listener_type, source);
    XrtNativeAcceptCall request = {.listener=call->listener,.listener_plan=listener.plan,.connection=connection,
        .output={call->frame,call->destination,call->temporary,call->offset,call->temporary_owner_offset}};
    XrtManagedStatus status = xrt_listener_deadline(call->listener, listener.plan, &request.deadline_ms);
    XrOsAcceptResult result;
    if (status == XRT_MANAGED_OK) status = xrt_native_accept_begin(&request, wait, &result);
    return status;
}

XRAY_API XrtManagedStatus xrt_native_net_accept_finish(XrtAcceptWait *wait) {
    XrOsAcceptResult result;
    return xrt_native_accept_finish(wait, &result);
}

XRAY_API void xrt_native_host_file_open_read(uint32_t callable, const XrtNativeFileOpenRead *call, uint32_t source) {
    uint32_t native_class_id = xr_native_host_path_result_class(callable);
    if (!call || !native_class_id || !xrt_backing_string_matches(call->path))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass binding = native_class_id == XR_NATIVE_DECLARATION_FILE_STORAGE ?
        native_file_class(call->image, call->type, source) : native_class(call->image, call->type, source);
    if (native_host_optional_element(call->image, call->result_type, source) != binding.plan)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (native_class_id == XR_NATIVE_DECLARATION_FILE_STAT) {
        const XrtHostNullableSlots output = {call->output.frame, call->output.destination, call->output.temporary,
            call->output.offset, call->temporary_owner_offset};
        XrtHostStatResult stat = xrt_host_stat_publish(&output, binding, call->path, source);
        if (stat.host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(stat.host), source);
        if (stat.managed != XRT_MANAGED_OK) xrt_native_managed_failure(stat.managed, source);
        return;
    }
    const XrtHostFileStagedResult output = {call->output, call->temporary_owner_offset};
    XrtHostFileOpen opened = xrt_host_file_open_read_publish(&output, binding, (const XrtStringBacking *)call->path, source);
    if (opened.managed != XRT_MANAGED_OK) xrt_native_managed_failure(opened.managed, source);
    if (opened.host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(opened.host), source);
}

XRAY_API void xrt_native_host_file_read(uint32_t callable, const XrtNativeFileRead *call, uint32_t source) {
    if (!call || xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_READ)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass binding = native_file_class(call->image, call->type, source);
    XrtValuePlanSpec element;
    if (!xrt_class_backing_matches(call->file, binding.plan) ||
        xrt_value_plan_view(native_host_optional_element(call->image, call->result_type, source), &element) != XRT_MANAGED_OK ||
        element.kind != XRT_VALUE_ARRAY_U8)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    const XrtHostFileStagedResult output = {call->output, call->temporary_owner_offset};
    XrtHostFileRead read = xrt_host_file_read_publish(&output, binding, call->file, types, call->max_bytes, source);
    if (read.managed != XRT_MANAGED_OK) xrt_native_managed_failure(read.managed, source);
    if (read.host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(read.host), source);
}

XRAY_API void xrt_native_host_optional_string_query(uint32_t callable, const XrtNativeHostStringLookup *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtValuePlanSpec element;
    if (xrt_value_plan_view(native_host_optional_element(call->image, call->result_type, source), &element) != XRT_MANAGED_OK ||
        element.kind != XRT_VALUE_STRING)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtHostNullableSlots output = {call->frame, call->destination, call->temporary, call->offset,
        call->temporary_owner_offset};
    XrtHostStringLookup result = xrt_host_optional_string_publish(&output, callable, call->name, source);
    if (result.managed != XRT_MANAGED_OK) xrt_native_managed_failure(result.managed, source);
    if (result.host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(result.host), source);
}

XRAY_API void xrt_native_os_loadavg(const XrtNativeLoadAverage *call, uint32_t source) {
    XrtValuePlanSpec element;
    if (!call ||
        xrt_value_plan_view(native_host_optional_element(call->image, call->result_type, source), &element) != XRT_MANAGED_OK ||
        element.kind != XRT_VALUE_ARRAY_F64)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtHostNullableSlots output = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtHostNullablePlaces places;
    XrtManagedStatus status = xrt_host_nullable_prepare(&output, xrt_native_managed_root(source), &places);
    if (status == XRT_MANAGED_OK && places.current && !xrt_backing_array_matches(places.current, XRT_BACKING_ARRAY_F64))
        status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);

    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context))
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    XrOsLoadAverages reading;
    XrOsIoStatus host = xr_os_io_loadavg(&reading);
    if (host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(host), source);
    if (reading.available) {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        const size_t count = sizeof(reading.values) / sizeof(reading.values[0]);
        if (status == XRT_MANAGED_OK)
            status = xrt_array_backing_f64_create(output.frame, output.temporary, types, reading.values, count, count);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    }
    if (control && !control->current(control->context)) {
        if (reading.available) {
            XrtManagedStatus retired = xrt_managed_slot_drop(output.frame, output.temporary);
            XR_CHECK(retired == XRT_MANAGED_OK, "a cancelled load average releases its staged owner");
        }
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    }
    status = xrt_host_nullable_publish(&places, reading.available);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_host_text_result(uint32_t callable, const XrtNativeHostTextResult *call,
    uint32_t source) {
    if (!call || !xrt_backing_string_matches(call->operand))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const bool directory = callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR;
    const XrtValuePlan *plan = native_host_optional_element(call->image, call->result_type, source);
    XrtBoundClass path = {0};
    XrtValuePlanSpec element;
    if (directory || callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE) {
        const uint32_t type = call->image->types[call->result_type - 1].nullable_element;
        if (!xrt_value_image_io_path_shape(call->image, type))
            xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
        path = native_class(call->image, type, source);
        if (path.plan != plan) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    } else if (xrt_value_plan_view(plan, &element) != XRT_MANAGED_OK || element.kind != XRT_VALUE_STRING)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtHostNullableSlots output = {call->frame, call->destination, call->temporary, call->offset,
        call->temporary_owner_offset};
    if (callable == XR_NATIVE_CALLABLE_IO_READLINK || callable == XR_NATIVE_CALLABLE_IO_REALPATH) {
        bool follow = callable == XR_NATIVE_CALLABLE_IO_REALPATH;
        XrtHostLinkResult link = xrt_execution_link_result(&output, call->operand, follow, source);
        if (link.managed != XRT_MANAGED_OK) xrt_native_managed_failure(link.managed, source);
        if (xrt_host_link_fault(link.host, follow))
            xrt_value_failure(xrt_host_io_failure(link.host), source);
        return;
    }
    if (callable != XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR && callable != XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    /* A platform without the creation primitive leaves the validated empty
     * optional; the receiving binding is still required, so nothing is
     * published before it exists. */
    if (xr_os_io_temp_mode(directory) == XR_OS_TEMP_UNAVAILABLE) return;
    XrtHostTempResult result = xrt_execution_temp_result(&output, call->operand, directory,
        &path, NULL, NULL, false, source);
    if (result.managed != XRT_MANAGED_OK) xrt_native_managed_failure(result.managed, source);
    /* Available but inadmissible means this execution installed no receiving
     * binding. A transport that could not allocate cannot promise null either,
     * so only an ordinary host refusal is the leaf's null result. */
    if (result.host == XR_OS_IO_UNSUPPORTED) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (result.host == XR_OS_IO_OUT_OF_MEMORY || result.host == XR_OS_IO_MEMORY_LIMIT)
        xrt_value_failure(xrt_host_io_failure(result.host), source);
}

XRAY_API bool xrt_os_identity(uint32_t callable, uint32_t source, int64_t *payload) {
    if (!payload || xr_native_host_shape(callable) != XR_NATIVE_HOST_IDENTITY_QUERY)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrOsOptionalI64 identity = {0};
    XrOsIoStatus status = callable == XR_NATIVE_CALLABLE_OS_UID ?
        xr_os_io_uid(&identity) : xr_os_io_gid(&identity);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
    *payload = identity.present ? identity.value : 0;
    return identity.present;
}

XRAY_API int64_t xrt_os_total_memory(uint32_t source) {
    (void)xrt_value_root_current(source);
    int64_t bytes;
    XrOsIoStatus status = xr_os_io_total_memory(&bytes);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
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
    if (call->root->implicit) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedStatus status = xrt_native_values_prepare(call->root, &call->billing);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(call->billing, sizeof(*call->pending), &storage);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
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
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    bool result;
    XrOsIoStatus status = xr_os_io_kill(owner, pid, signal, control ? control->context : NULL,
        control ? control->current : NULL, &result);
    native_system_owner_finish(&call, status);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
    return result;
}

XRAY_API double xrt_os_uptime(uint32_t source) {
    (void)xrt_value_root_current(source);
    double seconds;
    XrOsIoStatus status = xr_os_io_uptime(&seconds);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
    return seconds;
}

XRAY_API int64_t xrt_native_host_directory_open(const XrtManagedHeader *path, uint32_t source) {
    if (!xrt_backing_string_matches(path)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    int64_t token = 0;
    XrOsIoStatus status = xrt_host_directory_open((XrOsPathSpan){text->bytes, text->length}, &token);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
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
    XrtHostNullablePlaces *places, const XrtBackingTypes **types) {
    XrtManagedRoot *root = xrt_native_values_existing_root(execution);
    if (!call || !root) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *element = NULL;
    XrtManagedStatus status = native_host_optional_element_status(execution->managed, call->image,
        call->result_type, &element);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec spec;
    if (xrt_value_plan_view(element, &spec) != XRT_MANAGED_OK || spec.kind != XRT_VALUE_STRING)
        return XRT_MANAGED_ARGUMENT;
    const XrtHostNullableSlots output = {call->frame, call->destination, call->temporary, call->offset,
        call->temporary_owner_offset};
    status = xrt_host_nullable_prepare(&output, root, places);
    if (status != XRT_MANAGED_OK) return status;
    if (places->current && !xrt_backing_string_matches(places->current)) return XRT_MANAGED_ARGUMENT;
    return xrt_native_values_backings(execution, types);
}

XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_next_checked(const XrtNativeDirectoryNext *call,
    uint32_t source) {
    XrtHostNullablePlaces places;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = directory_next_prepare(xrt_value_root_current(source), call, &places, &types);
    if (status != XRT_MANAGED_OK) return directory_status(source, NATIVE_DIRECTORY_PREPARE, XR_OS_IO_OK, status);

    XrtHostDirectoryName name = {0};
    XrOsIoStatus host = xrt_host_directory_next(call->token, &name);
    if (host != XR_OS_IO_OK && host != XR_OS_IO_END)
        return directory_status(source, NATIVE_DIRECTORY_NEXT, host, XRT_MANAGED_OK);
    const bool present = host == XR_OS_IO_OK;
    if (present) {
        status = xrt_string_backing_create(places.temporary.frame, places.temporary.slot,
            types, name.text.bytes, name.text.length, 0);
        xrt_host_directory_name_drop(&name);
        if (status != XRT_MANAGED_OK) return directory_status(source, NATIVE_DIRECTORY_NEXT, host, status);
    }
    status = xrt_host_nullable_publish(&places, present);
    if (status == XRT_MANAGED_OK) return 0;
    /* A rejected move has not changed either owner. This unaliased slot has
     * held only the fully committed String from this invocation. */
    if (present) {
        XrtManagedStatus retired = xrt_managed_slot_drop(places.temporary.frame, places.temporary.slot);
        XR_CHECK(retired == XRT_MANAGED_OK, "a directory result retires its private committed staging owner");
    }
    return directory_status(source, NATIVE_DIRECTORY_NEXT, host, status);
}

XRAY_API void xrt_native_host_directory_next(const XrtNativeDirectoryNext *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    (void)native_values(source);
    XrtNativeDirectoryStatus status = xrt_native_host_directory_next_checked(call, source);
    if (status) xrt_value_failure(directory_diagnostic(status), source);
}

XRAY_API bool xrt_native_host_directory_close(int64_t token, uint32_t source) {
    bool closed = false;
    XrOsIoStatus status = xrt_host_directory_close(token, &closed);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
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
    if (status) xrt_value_failure(directory_diagnostic(status), source);
}

XRAY_API void xrt_native_host_directory_cleanup_poll(uint32_t source) {
    XrtNativeDirectoryStatus status = xrt_native_host_directory_cleanup_poll_checked(source);
    if (status) xrt_value_failure(directory_diagnostic(status), source);
}

XRAY_API_NORET void xrt_native_host_directory_cleanup_fail(XrtNativeDirectoryStatus primary,
    XrtNativeDirectoryStatus secondary) {
    uint32_t source = (uint32_t)primary, close_source = (uint32_t)secondary;
    XR_CHECK(source && (!secondary || (close_source && directory_status_kind(secondary) == NATIVE_DIRECTORY_CLOSE &&
        (directory_status_kind(primary) == NATIVE_DIRECTORY_PREPARE || directory_status_kind(primary) == NATIVE_DIRECTORY_NEXT ||
         directory_status_kind(primary) == NATIVE_DIRECTORY_ALLOCATION))),
        "only an in-flight directory operation can carry a secondary close failure");
    if (secondary) (void)directory_diagnostic(secondary);
    xrt_value_failure_publish((XrtValueFailure){.status=directory_diagnostic(primary),.source_id=source,
        .directory_close_source_id=close_source,.directory_primary=primary,.directory_secondary=secondary});
}

XRAY_API_NORET void xrt_native_managed_failure_with_directory(XrtManagedStatus status, uint32_t source,
    XrtNativeDirectoryStatus close) {
    if (!close) xrt_native_managed_failure(status, source);
    xrt_native_host_directory_cleanup_fail(
        directory_status(source, NATIVE_DIRECTORY_ALLOCATION, XR_OS_IO_OK, status), close);
}

XRAY_API void xrt_native_host_file_standard(uint32_t callable, XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, int64_t stream, uint32_t source) {
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_STANDARD)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedStatus status = xrt_host_file_standard((XrtHostFileTarget){frame, slot, source},
        native_class(image, type, source), stream);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API bool xrt_native_host_file_flush(uint32_t callable, const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_FLUSH)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    bool flushed;
    XrOsIoStatus status = xrt_host_file_flush(native_class(image, type, source), owner, &flushed, source);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
    return flushed;
}

XRAY_API bool xrt_native_host_file_close(uint32_t callable, const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_FILE_CLOSE)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    bool closed;
    XrtManagedStatus status = xrt_host_file_close(native_class(image, type, source), owner, &closed);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return closed;
}

XRAY_API int64_t xrt_native_host_file_write(uint32_t callable, const XrtNativeFileWrite *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass binding = native_class(call->image, call->type, source);
    int64_t count;
    XrtHostFileWriteInput input = {call->file, call->data, call->offset};
    XrOsIoStatus status = xrt_host_file_write(binding, xr_native_host_shape(callable), input, &count, source);
    if (status != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(status), source);
    return count;
}
static XrtBoundClass native_class_for_borrowed_frame(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, uint32_t source) {
    XrtBoundClass binding = {0};
    XrtValueRoot *owner = native_frame_execution(frame);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = owner ? xrt_managed_slot_location(frame, slot, &guard) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    /* Generated inputs borrow from this execution. Cold image
     * allocation must not retire the receiving execution's frame. */
    status = native_class_lookup(owner->managed, image, type, &binding);
    xrt_managed_domain_leave(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return binding;
}
XRAY_API void xrt_native_protected_owner_create(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, XrtValueKind kind, XrtManagedHeader *initial, uint32_t source) {
    XrtBoundClass binding = native_class_for_borrowed_frame(frame, slot, image, type, source);
    XrtManagedStatus status = xrt_protected_owner_create(frame, slot, binding.ops, kind, initial);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_class_create(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, const void *row, uint32_t source) {
    XrtBoundClass binding = {0};
    const XrtValueImageType *payload = native_image_element(image, type, XRT_VALUE_CLASS);
    if (payload && payload->dynamic_owners) {
        binding = native_class_for_borrowed_frame(frame, slot, image, type, source);
    } else {
        binding = native_class(image, type, source);
    }
    XrtManagedStatus status = xrt_class_create(frame,slot,binding.ops,row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}

XRAY_API void xrt_native_protected_i64_create(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, int64_t initial, uint32_t source) {
    XrtBoundClass binding = native_class(image, type, source);
    XrtManagedStatus status = xrt_protected_i64_create(frame, slot, binding.ops, initial);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
        !xrt_value_image_exec_result_class(capture->image, capture->type))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, capture->source);
    xrt_native_class_create(capture->frame, capture->staged, capture->image,
        capture->type, capture->row, capture->source);
    XrtManagedStatus status = xrt_place_frame_move_replace(capture->frame, capture->destination, capture->staged);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, capture->source);
}

XRAY_API bool xrt_native_capture_class_create_checked(XrtManagedFrame *frame, size_t staged, size_t result,
    const XrtValueImage *image, uint32_t type, const void *row, uint32_t source) {
    XrtCheckedCapture capture = {frame, staged, result, image, type, row, source};
    return xrt_native_pipe_call_checked(capture_class_turn, &capture, source);
}

XRAY_API const void *xrt_native_class_field(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t field, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    const XrtValuePlan *field_type = NULL;
    const void *bytes = NULL;
    XrtManagedStatus status = xrt_class_field_borrow(owner,binding.plan,field,&field_type,&bytes);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    return bytes;
}
static XrtManagedStatus class_atomic_cell(const XrtManagedHeader *owner, const XrtValuePlan *plan,
    uint32_t field, XrtValueKind kind, XrtManagedHeader **output) {
    const XrtValuePlan *selected = NULL;
    const void *location = NULL;
    XrtManagedStatus status = xrt_class_field_borrow(owner, plan, field, &selected, &location);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec shape;
    if (xrt_value_plan_view(selected, &shape) != XRT_MANAGED_OK || shape.kind != kind ||
        shape.size != sizeof(XrtManagedHeader *)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *cell = NULL;
    memcpy(&cell, location, sizeof(cell));
    if (!xrt_native_atomic_matches(cell, kind)) return XRT_MANAGED_ARGUMENT;
    *output = cell;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_class_atomic_i64_rmw(const XrtManagedHeader *owner,
    const XrtValuePlan *plan, uint32_t field, int64_t operand, bool subtract, uint32_t order, uint32_t source, int64_t *previous) {
    if (!previous || order > XR_ORDER_SEQ_CST) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *cell = NULL;
    XrtManagedStatus status = class_atomic_cell(owner, plan, field, XRT_VALUE_ATOMIC_I64, &cell);
    if (status == XRT_MANAGED_OK)
        *previous = xrt_native_atomic_i64_rmw(cell, operand, subtract ? XRT_ATOMIC_I64_SUB : XRT_ATOMIC_I64_ADD, order, source);
    return status;
}

XR_FUNC XrtManagedStatus xrt_class_atomic_release_borrow(const XrtManagedHeader *owner,
    const XrtValuePlan *plan, uint32_t nested, uint32_t field, bool counted, XrtManagedHeader **cell) {
    if (!owner || !plan || !cell || *cell) return XRT_MANAGED_ARGUMENT;
    if (nested) {
        const void *location = NULL;
        const XrtValuePlan *selected = NULL;
        XrtManagedStatus status = xrt_class_field_borrow(owner, plan, nested - 1, &selected, &location);
        XrtValuePlanSpec shape;
        if (status != XRT_MANAGED_OK) return status;
        if (xrt_value_plan_view(selected, &shape) != XRT_MANAGED_OK || shape.kind != XRT_VALUE_CLASS ||
            shape.class_storage || shape.size != sizeof(owner)) return XRT_MANAGED_ARGUMENT;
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
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_class_atomic_release(owner, binding.plan, nested, field, false, source);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_cleanup_class_read_release(const XrtManagedHeader *owner, const XrtValueImage *image,
    uint32_t type, uint32_t nested, uint32_t field, uint32_t source) {
    XrtBoundClass binding = native_class_bound(image, type, source);
    XrtManagedStatus status = xrt_class_atomic_release(owner, binding.plan, nested, field, true, source);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    const XrtBoundClass binding = native_class_bound(field->image, field->type, source);
    XrtManagedStatus status = xrt_guarded_slot_owner_read(field->instance, binding.plan, field->field,
        release_field, nested, counted, source, frame, destination, kind);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API int64_t xrt_native_guarded_slot_read(const XrtNativeClassField *field, uint32_t release_field,
    uint32_t nested, bool counted, uint32_t source) {
    const XrtBoundClass binding = native_class_bound(field->image, field->type, source);
    int64_t result = 0;
    XrtManagedStatus status = xrt_guarded_slot_read(field->instance, binding.plan, field->field,
        release_field, nested, counted, source, &result);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
    if (!field || !entry) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass bound = native_class_bound(field->image, field->type, source);
    XrtExecutionFrameBoundary boundary = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeI64FieldCall call = {.entry=entry};
    XrtManagedStatus status = xrt_class_i64_borrow_begin(
        &(XrtClassFieldAccess){field->instance, bound.plan, field->field}, &call.borrow);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_i64_field_call, &call, &failure);
    xrt_execution_finish_frames(boundary, completed);
    xrt_class_i64_borrow_end(&call.borrow);
    if (!completed) xrt_execution_rethrow_take(&failure);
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
    if (!entry) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeProtectedI64Call call = {.entry=entry, .environment=environment};
    XrtManagedStatus status = xrt_protected_i64_begin_write(slot, &call.write);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_protected_i64_invoke, &call, &failure);
    xrt_execution_finish_frames(caller, completed);
    xrt_protected_i64_end_write(&call.write);
    if (!completed) xrt_execution_rethrow_take(&failure);
    return call.result;
}

typedef struct NativeGuardedSlotWrite {
    const XrtNativeClassField *field;
    const XrtValuePlan *plan;
    int64_t (*entry)(uintptr_t, XrtNativeI64Ref);
    uintptr_t environment;
    uint32_t source;
    int64_t result;
} NativeGuardedSlotWrite;

static void native_guarded_slot_write(void *context) {
    NativeGuardedSlotWrite *call = context;
    XrtManagedHeader *slot = NULL;
    XrtManagedStatus status = xrt_class_protected_slot_borrow(call->field->instance, call->plan, call->field->field, &slot);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, call->source);
    call->result = xrt_native_protected_i64_call(slot, call->entry, call->environment, call->source);
}

XRAY_API int64_t xrt_native_guarded_slot_write(const XrtNativeClassField *field,
    uint32_t release_field, uint32_t nested, int64_t (*entry)(uintptr_t, XrtNativeI64Ref),
    uintptr_t environment, uint32_t source) {
    const XrtBoundClass binding = native_class_bound(field->image, field->type, source);
    const XrtExecutionFrameBoundary boundary = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeGuardedSlotWrite call = {field, binding.plan, entry, environment, source, 0};
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_guarded_slot_write, &call, &failure);
    xrt_execution_finish_frames(boundary, completed);
    if (!completed) {
        bool mask = xrt_native_task_mask_cleanup();
        XR_CHECK(xrt_class_atomic_release(field->instance, binding.plan, nested, release_field, false, source) == XRT_MANAGED_OK,
            "a failed protected edit retires its verified writer lock");
        xrt_native_task_restore_cleanup_mask(mask);
        xrt_execution_rethrow_take(&failure);
    }
    return call.result;
}

static void native_unit_call(void *data) {
    const NativeUnitCall *call = data;
    call->entry(call->environment);
}

static void native_guarded_call(void (*entry)(uintptr_t), uintptr_t environment,
    const XrtNativeClassField *release, uint32_t nested, bool counted, uint32_t source) {
    XR_CHECK(entry && release, "the verified callback and release descriptor are present");
    const XrtBoundClass binding = native_class_bound(release->image, release->type, source);
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(source));
    NativeUnitCall call = {entry, environment};
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_unit_call, &call, &failure);
    xrt_execution_finish_frames(caller, completed);
    if (completed) return;
    bool previous_mask = xrt_native_task_mask_cleanup();
    XR_CHECK(xrt_class_atomic_release(release->instance, binding.plan, nested, release->field, counted, source) ==
        XRT_MANAGED_OK, "verified cleanup borrows its live immutable Atomic field");
    xrt_native_task_restore_cleanup_mask(previous_mask);
    xrt_execution_rethrow_take(&failure);
}

XRAY_API void xrt_native_guarded_unit_call(void (*entry)(uintptr_t), uintptr_t environment,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    native_guarded_call(entry, environment, release, nested, false, source);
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
    native_guarded_call(native_guarded_i64_invoke, (uintptr_t)&call, release, nested, counted, source);
    return call.result;
}

static XrtManagedHeader *native_guarded_release_cell(const XrtNativeClassField *release,
    uint32_t nested, bool counted, uint32_t source) {
    XrtBoundClass binding = native_class_bound(release->image, release->type, source);
    XrtManagedHeader *cell = NULL;
    XrtManagedStatus status = xrt_class_atomic_release_borrow(release->instance, binding.plan, nested, release->field, counted, &cell);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return cell;
}

XRAY_API XrtTaskStep xrt_native_guarded_unit_step(XrtTaskStep (*start)(void *), void *context,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    return xrt_task_guarded_unit_step(start, context, native_guarded_release_cell(release, nested, false, source), source);
}

XRAY_API XrtTaskStep xrt_native_guarded_unit_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    return xrt_task_guarded_unit_start_caller(start, context, size, resume, drop, empty,
        native_guarded_release_cell(release, nested, false, source), source, false);
}

XRAY_API XrtTaskStep xrt_native_guarded_i64_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source, bool counted) {
    XR_CHECK(start && release, "the verified Step entry and release descriptor are present");
    return xrt_task_guarded_unit_start_caller(start, context, size, resume, drop, empty,
        native_guarded_release_cell(release, nested, counted, source), source, true);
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
    XrtBoundClass target = native_class(image, type, source);
    if (!target.ops) return false;
    /* Locate the dynamic class row by its immutable Ops identity. */
    uint32_t current = 0;
    for (uint32_t id = 1; id <= image->type_count; ++id) {
        if (image->types[id - 1].kind != XRT_VALUE_CLASS) continue;
        XrtBoundClass row = native_class(image, id, source);
        if (row.ops == owner->ops) { current = id; break; }
    }
    for (; current; ) {
        XrtBoundClass row = native_class(image, current, source);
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
    XrtManagedStatus status = owner ? native_values_prepare_root(owner, &values) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return status;
    if (!image || !type || type > image->type_count || !image->types[type - 1].dynamic_owners)
        return XRT_MANAGED_ARGUMENT;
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
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0);
    xrt_execution_guard_json_result(&result->plan, result + 1);
    if (!xrt_value_plan_retain((XrtValuePlan *)plan))
        xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, 0);
    result->plan = (XrtValuePlan *)plan;
    const XrtManagedValueHome homes[] = {{0, row->size, plan}, {row->size, row->size, plan}};
    const XrtManagedFrameSpec spec = {.payload_size=2 * row->size, .payload_alignment=row->alignment,
        .value_homes=homes, .value_home_count=2, .value_drop=xrt_value_home_drop};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    status = xrt_managed_frame_enter_payload(root, &spec, &frame, &payload);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0);
    const XrtNativeJsonHostLanding landing = {frame, payload, (uint8_t *)payload + row->size};
    call->produce(&landing);
    status = xrt_value_move_empty(plan, payload, result + 1);
    if (status == XRT_MANAGED_OK) status = xrt_managed_frame_leave(root, frame);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0);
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
    struct XrtNativeValues *values = native_values(0);
    /* This is the first use of the image in a fresh root. All ordinary JSON
     * operations then find this entry without a second plan identity. */
    if (values->state || atomic_load_explicit(&values->images, memory_order_acquire))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, 0);
    const XrtNativeJsonHostValue *value = call->value;
    NativeEnvironmentImage *image = NULL;
    XrtManagedStatus status = native_image_create(values, value->image, (XrtManagedLease){0},
        value->type, value->plan, &image);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0);
    NativeEnvironmentImage *empty = NULL;
    if (!atomic_compare_exchange_strong_explicit(&values->images, &empty, image,
        memory_order_release, memory_order_relaxed)) {
        native_image_free(values, image);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, 0);
    }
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
static const XrtTaskResult *native_observed_panic(const XrtManagedHeader *owner, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    if (!result || result->kind != XRT_TASK_PANIC) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (result->failure) {
        switch (result->failure->kind) {
        case XRT_FAILURE_TYPED_PANIC: case XRT_FAILURE_NULL_UNWRAP:
        case XRT_FAILURE_MESSAGE_PANIC: case XRT_FAILURE_TRY_ASSERT:
            break;
        default:
            /* A host execution failure has no language-level PanicInfo fields. */
            xrt_native_task_check_result(*result, source);
        }
    }
    return result;
}
XRAY_API uint32_t xrt_native_task_error_ordinal(const XrtManagedHeader *owner, uint32_t variants, uint32_t source) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(owner);
    if (!result || result->kind != XRT_TASK_ERROR || result->failure || result->value < 0 ||
        (uint64_t)result->value >= variants) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    return (uint32_t)result->value;
}
XRAY_API int64_t xrt_native_panic_info_code(const XrtManagedHeader *owner, uint32_t source) {
    const XrtTaskResult *result = native_observed_panic(owner, source);
    return result->failure && result->failure->kind == XRT_FAILURE_TRY_ASSERT ? XR_ERR_TRY_ASSERT_FAILED : result->value;
}
XRAY_API void xrt_native_panic_info_message(const XrtManagedHeader *owner, XrtManagedFrame *frame, size_t slot,
    uint32_t source) {
    const XrtTaskResult *result = native_observed_panic(owner, source);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (result->failure && result->failure->kind == XRT_FAILURE_MESSAGE_PANIC) {
        status = xrt_backing_slot_copy(frame, slot, result->failure->detail.message.message);
    } else if (result->failure && result->failure->kind == XRT_FAILURE_TRY_ASSERT) {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        if (status == XRT_MANAGED_OK) status = xrt_try_assert_message_create(frame, slot, types, result->failure->detail.assertion);
    } else {
        const char *message = result->failure && result->failure->kind == XRT_FAILURE_TYPED_PANIC ?
            result->failure->detail.panic.static_message : NULL;
        if (!message) message = result->value == XR_ERR_NULL_UNWRAP ? "cannot unwrap a null value" :
            result->value == XR_ERR_KEY_NOT_FOUND ? "map key not found" : xr_value_format_panic_message((uint32_t)result->value);
        xrt_native_string_create(frame, slot, message, strlen(message), source);
    }
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_task_poll_into(XrtTaskHandle task, const XrtValueImage *image,
    uint32_t optional, void *destination, uint32_t source_id) {
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_value_plan(image, optional, &plan);
    if (status == XRT_MANAGED_OK)
        status = xrt_sched_poll_into(xrt_execution_tasks(), task, image, optional, plan, destination);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
static XrtClassFieldAccess native_class_field(const XrtNativeClassField *field, uint32_t source) {
    if (!field) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    XrtBoundClass binding = native_class_bound(field->image, field->type, source);
    return (XrtClassFieldAccess){field->instance,binding.plan,field->field};
}
XRAY_API int64_t xrt_native_class_atomic_i64_rmw(const XrtNativeClassField *field,
    int64_t operand, bool subtract, uint32_t order, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    int64_t previous = 0;
    XrtManagedStatus status = xrt_class_atomic_i64_rmw(access.instance, access.plan,
        field->field, operand, subtract, order, source, &previous);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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

XRAY_API int64_t xrt_native_parallel_plan_i64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t, int64_t), uintptr_t environment, uint32_t source) {
    if (!body || count < 0 || (count && start > INT64_MAX - (count - 1)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtClassFieldAccess field = native_class_field(lifecycle, source);
    XrtNativePlanI64 native = {start, body, environment};
    const XrtPlanI64Dispatch request = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers, .callback=native_plan_i64_lane, .context=&native};
    XrtExecutionFailure failure = {0};
    int64_t result = 0;
    XrtManagedStatus status = xrt_sched_plan_i64(xrt_execution_tasks(), &request, &result, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return result;
}

typedef struct XrtNativePlanMap {
    XrtBackingArrayKind kind;
    XrtNativePlanScalarMapper body;
    uintptr_t environment;
} XrtNativePlanMap;

static bool native_plan_map_body_valid(XrtBackingArrayKind kind, XrtNativePlanScalarMapper body) {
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

XRAY_API void xrt_native_parallel_plan_map_scalar(XrtManagedFrame *frame, size_t destination, XrtBackingArrayKind kind,
    const XrtNativeClassField *lifecycle, uint32_t lanes_field, uint32_t empty_field,
    int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !native_plan_map_body_valid(kind, body)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtClassFieldAccess field = native_class_field(lifecycle, source);
    const XrtPlanI64Dispatch plan = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers};
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativePlanMap map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_plan_map_scalar(frame, destination, types, kind, &plan, start,
            native_plan_map_lane, &map, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

#include "xnative_scalar_reduce.inc.c"

XRAY_API void xrt_native_parallel_plan_map_into_scalar(const XrtPlace *binding, XrtManagedFrame *frame,
    size_t temporary, XrtBackingArrayKind kind, const XrtNativeClassField *lifecycle, uint32_t lanes_field,
    uint32_t empty_field, int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper body,
    uintptr_t environment, uint32_t source) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !native_plan_map_body_valid(kind, body)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtClassFieldAccess field = native_class_field(lifecycle, source);
    const XrtPlanI64Dispatch plan = {.instance=field.instance, .plan=field.plan,
        .lifecycle_field=lifecycle->field, .lanes_field=lanes_field, .empty_field=empty_field,
        .count=count, .workers=workers};
    const XrtBackingTypes *types = NULL;
    XrtExecutionFailure failure = {0};
    XrtNativePlanMap map = {kind, body, environment};
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_parallel_plan_map_into_scalar(binding, frame, temporary, types, kind, &plan, start,
            native_plan_map_lane, &map, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_class_scalar_field_write(const XrtNativeClassField *field,
    const void *bytes, size_t size, uint32_t source) {
    XrtClassFieldAccess access=native_class_field(field,source);
    XrtManagedStatus status=xrt_class_scalar_field_write(access.instance,access.plan,access.index,bytes,size);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
XRAY_API void xrt_native_class_optional_reference_copy(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t destination, size_t offset, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(frame) != root) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtClassFieldAccess access = native_class_field(field, source);
    XrtManagedStatus status = xrt_class_optional_reference_copy(&access, frame, destination, offset);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_reference_field_clear(const XrtNativeClassField *field, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    XrtManagedStatus status = xrt_class_reference_field_clear(&access);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
/* Generated C declares this private provider entry point. */
XRAY_API void xrt_native_class_reference_field_copy(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t destination, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(frame) != root) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtClassFieldAccess access = native_class_field(field, source);
    XrtManagedStatus status = xrt_class_reference_field_copy(&access, frame, destination);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_string_field_copy(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t destination, size_t nullable_offset, uint32_t source) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source));
    if (!root || xrt_managed_frame_root(frame) != root) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtClassFieldAccess access = native_class_field(field, source);
    XrtManagedStatus status = xrt_class_string_field_copy(&access, frame, destination, nullable_offset);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API bool xrt_native_host_chdir(const XrtManagedHeader *path, const XrtValueImage *image,
    uint32_t type, uint32_t source) {
    if (!xrt_value_image_io_path_shape(image, type)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBoundClass binding = native_class_bound(image, type, source);
    return xrt_host_chdir_bound(path, binding.plan, source);
}
XRAY_API bool xrt_native_host_chmod(const XrtManagedHeader *path, const XrtValueImage *image,
    uint32_t type, int64_t mode, uint32_t source) {
    if (!xrt_value_image_io_path_shape(image, type)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtBoundClass binding = native_class_bound(image, type, source);
    return xrt_host_chmod_bound(path, binding.plan, mode, source);
}

XRAY_API void xrt_native_class_string_field_replace(const XrtNativeClassField *field,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    XrtManagedStatus status = xrt_class_string_field_replace(&access, incoming, present, nullable);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_copy(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t destination, uint32_t source) {
    XrtClassFieldAccess access=native_class_field(field,source);
    XrtManagedStatus status=xrt_class_array_field_copy(&access,frame,destination);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
XRAY_API void xrt_native_class_array_field_replace(const XrtNativeClassField *field,
    const XrtManagedHeader *incoming, uint32_t source) {
    XrtClassFieldAccess access=native_class_field(field,source);
    XrtManagedStatus status=xrt_class_array_field_replace(&access,incoming);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
static XrtManagedStatus native_class_array_edit(XrtValueRoot *owner, const XrtNativeClassField *field,
    XrtClassFieldAccess *access, const XrtBackingTypes **types) {
    if (!owner || !field) return XRT_MANAGED_ARGUMENT;
    struct XrtNativeValues *values = NULL;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = native_values_prepare_root(owner, &values);
    if (status == XRT_MANAGED_OK) status = native_class_lookup(values, field->image, field->type, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, types);
    if (status == XRT_MANAGED_OK) *access = (XrtClassFieldAccess){field->instance, binding.plan, field->field};
    return status;
}
static XrtManagedStatus native_class_array_push(XrtValueRoot *owner, const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t item) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(owner, field, &access, &types);
    return status == XRT_MANAGED_OK ? xrt_class_array_field_push(&access, frame, workspace, types, item) : status;
}
XRAY_API XrtManagedStatus xrt_native_class_array_field_shift_i64_checked(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, XrtArrayI64Shift *output, uint32_t source) {
    XrtClassFieldAccess access = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = native_class_array_edit(native_frame_execution(frame), field, &access, &types);
    return status == XRT_MANAGED_OK ? xrt_class_array_field_shift_i64(&access, frame, workspace, types, output, source)
        : status;
}
XRAY_API XrtManagedStatus xrt_native_class_array_field_push_checked(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t item) {
    return native_class_array_push(native_frame_execution(frame), field, frame, workspace, item);
}
XRAY_API void xrt_native_class_array_field_push(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t item, uint32_t source) {
    XrtManagedStatus status = native_class_array_push(xrt_value_root_current(source), field, frame, workspace, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_repeat_bytes(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t distance, int64_t count, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_repeat_bytes(&access, frame, workspace, types, distance, count);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_push_string(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, const XrtStringBacking *item, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_push_string(&access, frame, workspace, types, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
static void native_class_array_edit_row(const XrtNativeClassField *field, XrtManagedFrame *frame,
    size_t workspace, const int64_t *index, const void *item_row, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtValueImage *image = field->image;
    const XrtValueImageType *row = native_image_element(image, field->type, XRT_VALUE_CLASS);
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || !row || field->field >= row->field_count || !image->slots ||
        row->first_field > image->slot_count || row->field_count > image->slot_count - row->first_field)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundInlineArray binding = {0};
    uint32_t type = image->slots[row->first_field + field->field].type;
    XrtManagedStatus status = native_inline_array_lookup(owner->managed, image, type, &binding);
    if (status == XRT_MANAGED_OK)
        status = index ? xrt_class_array_field_set_record(&access, frame, workspace, binding, *index, item_row) :
            xrt_class_array_field_push_row(&access, frame, workspace, binding, item_row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_class_array_field_push_row(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, const void *item_row, uint32_t source) {
    native_class_array_edit_row(field, frame, workspace, NULL, item_row, source);
}

XRAY_API void xrt_native_class_array_field_set_record(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t index, const void *item_row, uint32_t source) {
    native_class_array_edit_row(field, frame, workspace, &index, item_row, source);
}

XRAY_API void xrt_native_class_array_field_set_i64(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t index, int64_t item, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_i64(&access, frame, workspace, types, index, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_set_f64(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t index, double item, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_f64(&access, frame, workspace, types, index, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_push_f64(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, double item, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_push_f64(&access, frame, workspace, types, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
XRAY_API void xrt_native_class_array_field_set_string(const XrtNativeClassField *field,
    XrtManagedFrame *frame, size_t workspace, int64_t index, const XrtStringBacking *item, uint32_t source) {
    XrtClassFieldAccess access = native_class_field(field, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_class_array_field_set_string(&access, frame, workspace, types, index, item);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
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
XRAY_API XrtFunction xrt_native_environment_create(XrtManagedFrame *frame, size_t slot,
    const XrtNativeEnvironmentInput *input, uint32_t source_id) {
    if (!input || !input->entry || !input->type)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source_id);
    struct XrtNativeValues *values = native_values(source_id);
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
    if (status == XRT_MANAGED_OK && shape.kind != XRT_VALUE_ENVIRONMENT) status = XRT_MANAGED_ARGUMENT;
    const XrtCaptureType *type = NULL;
    if (status == XRT_MANAGED_OK) status = native_environment_type(values,plan,&type);
    if (status == XRT_MANAGED_OK) status = xrt_environment_create(frame,slot,type,input->captures);
    XrtManagedHeader *owner = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_borrow(frame,slot,&owner);
    XrtEnvironmentBorrow view = {0};
    if (status == XRT_MANAGED_OK) status = xrt_environment_borrow(type,owner,&view);
    /* Only a successfully constructed Env establishes the entry identity.
     * Its receiving plan holds the code lease until the last owner drops. */
    if (status == XRT_MANAGED_OK && !xrt_value_plan_bind_native_entry((XrtValuePlan *)plan, input->entry))
        status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    return (XrtFunction){input->entry,(uintptr_t)view.payload,owner};
}
XRAY_API void xrt_native_cell_create(XrtManagedFrame *frame, size_t slot,
    const XrtNativeCellInput *input, uint32_t source_id) {
    if (!input || !input->type) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source_id);
    const XrtManagedHeader *previous = NULL;
    XrtManagedStatus status = xrt_place_borrow(
        (XrtPlace){.frame=frame,.slot=slot,.nulls=XRT_PLACE_NULLABLE},&previous);
    if (status != XRT_MANAGED_OK || previous)
        xrt_native_managed_failure(status != XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT,source_id);
    struct XrtNativeValues *values = native_values(source_id);
    const XrtValuePlan *plan = NULL;
    status = native_capture_plan(values,input->image,input->state,input->code,input->type,&plan);
    XrtValuePlanSpec shape = {0}, payload = {0};
    if (status == XRT_MANAGED_OK) status = xrt_value_plan_view(plan,&shape);
    if (status == XRT_MANAGED_OK && shape.kind != XRT_VALUE_CELL) status = XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_value_plan_view(shape.element,&payload);
    if (status == XRT_MANAGED_OK && payload.kind != XRT_VALUE_I64 && payload.kind != XRT_VALUE_MAP_STRING_I64)
        status = XRT_MANAGED_ARGUMENT;
    const XrtCaptureType *type = NULL;
    if (status == XRT_MANAGED_OK) status = native_environment_type(values,plan,&type);
    if (status == XRT_MANAGED_OK) status = payload.kind == XRT_VALUE_I64 ?
        xrt_i64_cell_create(frame,slot,type,input->initial.i64) :
        xrt_map_cell_create(frame,slot,type,(const XrtMapBacking *)input->initial.map);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API int64_t xrt_native_cell_i64_read(const XrtManagedHeader *cell, uint32_t source_id) {
    int64_t value = 0;
    XrtManagedStatus status = xrt_i64_cell_read((const XrtI64Cell *)cell,&value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    return value;
}
XRAY_API void xrt_native_cell_i64_write(XrtManagedHeader *cell, int64_t value, uint32_t source_id) {
    XrtManagedStatus status = xrt_i64_cell_write_exclusive((XrtI64Cell *)cell,value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_cell_map_read_copy(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *cell, uint32_t source_id) {
    XrtManagedStatus status = xrt_map_cell_read_copy(frame,slot,(const XrtMapCell *)cell);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_cell_map_write(XrtManagedHeader *cell, const XrtManagedHeader *map, uint32_t source_id) {
    XrtManagedStatus status = xrt_map_cell_write_exclusive((XrtMapCell *)cell,(const XrtMapBacking *)map);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_cell_map_update(XrtManagedHeader *cell, XrtManagedFrame *frame, size_t workspace,
    const XrtMapUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK)
        status = xrt_map_cell_update_exclusive((XrtMapCell *)cell,frame,workspace,types,update,removed);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API XrtExternalOwner xrt_native_cell_map_binding(XrtManagedHeader *cell, uint32_t source_id) {
    XrtExternalOwner binding = {0};
    XrtManagedStatus status = xrt_map_cell_external((XrtMapCell *)cell,&binding);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    return binding;
}

XRAY_API void xrt_native_string_create(XrtManagedFrame *frame, size_t slot,
    const char *bytes, size_t length, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_create(frame, slot, types, bytes, length, 0);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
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
        if (existing->count != count) return XRT_MANAGED_ARGUMENT;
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
            if (existing->count != count) return XRT_MANAGED_ARGUMENT;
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
        XrtManagedRoot *root = *native_frame_root_slot(owner);
        XrtManagedFrame *factory = NULL;
        status = xrt_managed_frame_enter(root, 1, &factory);
        if (status == XRT_MANAGED_OK) status = xrt_string_backing_create_literal(factory, 0, types, bytes, length);
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_take(factory, 0, &string);
        if (factory) {
            XrtManagedStatus left = xrt_managed_frame_leave(root, factory);
            if (status == XRT_MANAGED_OK && left != XRT_MANAGED_OK) {
                xrt_managed_drop(string); string = NULL; status = left;
            }
        }
        if (status != XRT_MANAGED_OK) return status;
        /* Every thread of the execution reads the table, so the String is
         * immortal before it is stored: the table releases it at the end. */
        XrtManagedImmortal marking = {.marked={.billing=values->billing}, .shared={.billing=values->billing}};
        XrtManagedHeader *marked = NULL;
        status = xrt_managed_immortal_add(&marking, string);
        if (status == XRT_MANAGED_OK && marking.marked.count != 1) status = XRT_MANAGED_ARGUMENT;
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
    if (!key || !ordinal || ordinal > count || (length && !bytes) || !borrowed) return XRT_MANAGED_ARGUMENT;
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
XR_FUNCDEF XrtManagedStatus xrt_native_literal_place(XrtValueRoot *owner, XrtManagedFrame *frame, size_t slot,
    const void *key, uint32_t count, uint32_t ordinal, const char *bytes, size_t length) {
    XrtManagedHeader *string = NULL;
    XrtManagedStatus status = frame ? xrt_native_literal_find(owner, key, count, ordinal, bytes, length, &string) :
        XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(string)) return XRT_MANAGED_REFCOUNT;
    XrtManagedHeader *owned = string;
    status = xrt_managed_slot_replace(frame, slot, &owned);
    if (status != XRT_MANAGED_OK) xrt_managed_drop(owned);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_literal_borrow(const XrtLiteralSet *set, uint32_t ordinal,
    const char *bytes, size_t length, uint32_t source_id) {
    XrtManagedHeader *string = NULL;
    XrtManagedStatus status = set ? xrt_native_literal_find(xrt_value_root_current(source_id), set, set->count,
        ordinal, bytes, length, &string) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return string;
}
XRAY_API void xrt_native_literal_keep(XrtManagedFrame *frame, size_t slot, const XrtLiteralSet *set,
    uint32_t ordinal, const char *bytes, size_t length, uint32_t source_id) {
    XrtManagedStatus status = set ? xrt_native_literal_place(xrt_value_root_current(source_id), frame, slot, set,
        set->count, ordinal, bytes, length) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API void xrt_native_host_string_create(uint32_t callable, XrtManagedFrame *frame, size_t slot,
    uint32_t source) {
    if (xr_native_host_shape(callable) != XR_NATIVE_HOST_OWNED_STRING_QUERY)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtValueRoot *root = xrt_value_root_current(source);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(root, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(root, &types);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    char *text = NULL;
    XrOsIoStatus host = callable == XR_NATIVE_CALLABLE_OS_HOSTNAME ?
        xr_os_io_hostname(&policy, &text) : xr_os_io_getcwd_owned(&policy, &text);
    if (host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(host), source);
    XR_CHECK(text, "the successful host query owns a terminated String");
    status = xrt_string_backing_create(frame, slot, types, text, strlen(text), 0);
    policy.free(policy.context, text);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_string_i64_create(XrtManagedFrame *frame, size_t slot,
    int64_t value, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_string_backing_i64_create(frame,slot,types,value);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_string_rune_create(XrtManagedFrame *frame, size_t slot,
    uint64_t value, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = value <= UINT32_MAX ?
        xrt_string_backing_rune_create(frame, slot, types, (uint32_t)value) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_f64_create(XrtManagedFrame *frame, size_t slot,
    uint64_t bits, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_f64_create(frame, slot, types, bits);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API void xrt_native_string_concat_create(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *left, const XrtManagedHeader *right, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_concat_create(frame, slot, types,
            (const XrtStringBacking *)left, (const XrtStringBacking *)right, 0);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_slice_create(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *receiver, int64_t start, int64_t end, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) {
        status = xrt_string_backing_slice_create(frame, slot, types, (const XrtStringBacking *)receiver, start, end);
        if (status == XRT_MANAGED_BOUNDS) xrt_typed_panic(XR_ERR_STRING_SLICE_RANGE, source_id);
    }
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_replace_create(XrtManagedFrame *frame, size_t slot,
    const XrtStringBacking *text, const XrtStringBacking *search, const XrtStringBacking *replacement,
    bool all, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_replace_create(frame, slot, types, text,
            (XrtStringReplacement){search, replacement, all});
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API int64_t xrt_native_string_index_of(const XrtStringBacking *text, const XrtStringBacking *search,
    int64_t start, uint32_t source_id) {
    int64_t ordinal;
    XrtManagedStatus status = xrt_string_backing_index_of(text, search, start, &ordinal);
    if (status == XRT_MANAGED_BOUNDS) xrt_typed_panic(422, source_id);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return ordinal;
}
XRAY_API int32_t xrt_native_string_order(const XrtStringBacking *left, const XrtStringBacking *right,
    uint32_t source_id) {
    int order = 0;
    XrtManagedStatus status = xrt_string_backing_compare(left, right, &order);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return order < 0 ? -1 : order > 0 ? 1 : 0;
}
XRAY_API int64_t xrt_native_string_last_index_of(const XrtStringBacking *text, const XrtStringBacking *search,
    uint32_t source_id) {
    int64_t ordinal;
    XrtManagedStatus status = xrt_string_backing_last_index_of(text, search, &ordinal);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return ordinal;
}
XRAY_API bool xrt_native_string_test(const XrtStringBacking *text, const XrtStringBacking *pattern,
    uint32_t test, uint32_t source_id) {
    bool output = false;
    XrtManagedStatus status = xrt_string_backing_test(text, pattern, (XrtStringTest)test, &output);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return output;
}
XRAY_API void xrt_native_string_append_owned(XrtManagedFrame *frame,
    const XrtStringAppendOwned *input, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_append_owned(frame, types, input);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_binding_prepare(uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_append_place(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtStringBacking *suffix, uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    const XrtBackingTypes *types = owner->managed && owner->managed->backings.string ?
        &owner->managed->backings : NULL;
    XrtManagedStatus status = types ? xrt_string_backing_append_place(binding, frame, workspace, types, suffix) :
        XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API void xrt_native_array_create(XrtManagedFrame *frame, size_t slot,
    const XrtArrayInput *input, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = input ? xrt_native_values_backings(xrt_value_root_current(source_id),&types) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) {
        switch (input->kind) {
        case XRT_BACKING_ARRAY_I64: status=xrt_array_backing_i64_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_STRING: status=xrt_array_backing_string_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_U8: status=xrt_array_backing_u8_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_U64: status=xrt_array_backing_u64_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_U32: status=xrt_array_backing_u32_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_F64: status=xrt_array_backing_f64_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_BOOL: status=xrt_array_backing_bool_create(frame,slot,types,input->values,input->count,input->count); break;
        case XRT_BACKING_ARRAY_RUNE: status=xrt_array_backing_rune_create(frame,slot,types,input->values,input->count,input->count); break;
        default: status=XRT_MANAGED_ARGUMENT; break;
        }
    }
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}

XRAY_API XrtManagedStatus xrt_native_array_empty_checked(XrtManagedFrame *frame, size_t slot,
    XrtBackingArrayKind kind) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || (unsigned)kind >= XRT_BACKING_ARRAY_COUNT) return XRT_MANAGED_ARGUMENT;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    if (status != XRT_MANAGED_OK) return status;
    status = native_array_empty_slot(frame, slot);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_array_backing_with_capacity_create(frame, slot, types, kind, 0);
}

XRAY_API void xrt_native_array_repeat(XrtManagedFrame *frame, size_t slot,
    const XrtArrayItem *item, int64_t length, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_array_backing_repeat_create(frame,slot,types,item,length);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_array_with_capacity(XrtManagedFrame *frame, size_t slot,
    XrtBackingArrayKind kind, int64_t capacity, uint32_t source_id) {
    if (capacity < 0) xrt_typed_panic(422, source_id);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_with_capacity_create(frame, slot, types, kind, capacity);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_string_copy_bytes(XrtManagedFrame *frame, size_t slot,
    const XrtStringBacking *string, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_copy_bytes_create(frame,slot,types,string);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API int64_t xrt_native_array_capacity(const XrtManagedHeader *array,
    XrtBackingArrayKind kind, uint32_t source_id) {
    int64_t capacity = 0;
    XrtManagedStatus status = xrt_array_backing_capacity(array,kind,&capacity);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    return capacity;
}
XRAY_API void xrt_native_array_reserve(XrtManagedFrame *frame, size_t slot, const XrtManagedHeader *array,
    XrtBackingArrayKind kind, int64_t capacity, uint32_t source_id) {
    if (capacity < 0) xrt_typed_panic(422,source_id);
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status == XRT_MANAGED_OK) status = xrt_array_backing_reserve_create(frame,slot,types,kind,array,capacity);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_array_append_bytes(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *prefix, const XrtManagedHeader *suffix, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_append_bytes_create(frame, slot, types, prefix, suffix);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_array_repeat_bytes(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *source, int64_t distance, int64_t count, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_array_backing_repeat_bytes_create(frame, slot, types, source, distance, count);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_array_get(const XrtManagedHeader *array, XrtBackingArrayKind kind,
    int64_t index, XrtArrayItem *output, uint32_t source_id) {
    XrtManagedStatus status=xrt_array_backing_get((const XrtArrayBacking *)array,kind,index,output);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API XrtManagedStatus xrt_native_capture_byte_get(const XrtManagedHeader *array, int64_t index, uint8_t *byte) {
    if (!byte) return XRT_MANAGED_ARGUMENT;
    XrtArrayItem item = {0};
    const XrtManagedStatus status = xrt_array_backing_get((const XrtArrayBacking *)array,
        XRT_BACKING_ARRAY_U8, index, &item);
    if (status == XRT_MANAGED_OK) *byte = item.value.u8;
    return status;
}
XRAY_API void xrt_native_array_string_read_copy(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *array, int64_t index, uint32_t source_id) {
    XrtArrayItem item = {0};
    xrt_native_array_get(array, XRT_BACKING_ARRAY_STRING, index, &item, source_id);
    XrtManagedHeader *owner = &item.value.string->managed;
    if (!xrt_managed_retain(owner)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source_id);
    XrtManagedStatus status = xrt_managed_slot_replace(frame, slot, &owner);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(owner);
        xrt_native_managed_failure(status, source_id);
    }
}
XRAY_API void xrt_native_array_display(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *array, XrtBackingArrayKind kind, uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_array_backing_display_create(frame,slot,types,(const XrtArrayBacking *)array,kind);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
static XrtManagedStatus native_array_update_place(XrtValueRoot *owner, XrtPlace binding,
    XrtBackingArrayKind kind, XrtManagedFrame *frame, size_t workspace, const XrtArrayUpdate *update) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(owner, &types);
    return status == XRT_MANAGED_OK ? xrt_array_update_place(binding, kind, frame, workspace, types, update) : status;
}

XRAY_API void xrt_native_array_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t workspace, const XrtArrayUpdate *update, uint32_t source_id) {
    XrtManagedStatus status = native_array_update_place(xrt_value_root_current(source_id), binding, kind,
        frame, workspace, update);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API XrtManagedStatus xrt_native_array_update_place_checked(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t workspace, const XrtArrayUpdate *update) {
    XrtValueRoot *owner = native_frame_execution(frame);
    if (!owner || binding.frame != frame || binding.external) return XRT_MANAGED_ARGUMENT;
    return native_array_update_place(owner, binding, kind, frame, workspace, update);
}
XRAY_API void xrt_native_array_held_update_place(XrtPlace binding, XrtBackingArrayKind kind,
    XrtManagedFrame *frame, size_t workspace, const XrtArrayUpdate *update, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = xrt_array_held_update_place(binding, kind, frame, workspace, types, update);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

#include "xnative_map_literal_value.inc.c"
XRAY_API void xrt_native_map_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapInput *input, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = input ? xrt_native_values_backings(xrt_value_root_current(source_id), &types) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK)
        status = xrt_map_backing_create(frame, slot, types, input->keys, input->values, input->count);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API bool xrt_native_map_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    int64_t *value, uint32_t source_id) {
    bool found = false;
    XrtManagedStatus status = xrt_map_backing_get((const XrtMapBacking *)map, key, value, &found);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return found;
}
XRAY_API bool xrt_native_map_bool_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    bool *value, uint32_t source_id) {
    bool found = false;
    XrtManagedStatus status = xrt_map_bool_get((const XrtMapBacking *)map, key, value, &found);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    return found;
}
XRAY_API bool xrt_native_map_f64_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    double *value, uint32_t source_id) {
    _Static_assert(sizeof(double) == sizeof(int64_t), "F64 Map storage preserves the entire scalar lane");
    bool found = false;
    int64_t bits = 0;
    XrtManagedStatus status = value ? xrt_map_f64_get_bits((const XrtMapBacking *)map, key, &bits, &found) :
        XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    memcpy(value, &bits, sizeof(bits));
    return found;
}
typedef enum CollectionProjection {
    COLLECTION_MAP_KEYS=XRT_MAP_KEYS,
    COLLECTION_MAP_VALUES=XRT_MAP_VALUES,
    COLLECTION_MAP_DISPLAY=XRT_MAP_DISPLAY,
    COLLECTION_SET_DISPLAY,
} CollectionProjection;
static void native_collection_project(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *collection, CollectionProjection projection,
    const XrtMapValuesResolver *resolver, uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = collection ? xrt_managed_slot_location(frame, slot, &guard) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);

    /* Even the lazy backing family may invoke an allocator callback. Pin the
     * source before either allocation so another root must detach it. */
    XrtManagedHeader *pin = (XrtManagedHeader *)collection;
    if (!xrt_managed_retain(pin)) {
        xrt_managed_domain_leave(guard);
        xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source_id);
    }
    const XrtBackingTypes *types = NULL;
    XrtBoundInlineArray array = {0};
    status = resolver ? resolver->resolve(resolver->context,&array) : xrt_native_values_backings(owner,&types);
    xrt_managed_domain_leave(guard);
    if (status == XRT_MANAGED_OK && resolver) {
        status = xrt_map_json_values_held(frame,slot,(const XrtMapBacking *)collection,&array);
    } else if (status == XRT_MANAGED_OK) {
        switch (projection) {
        case COLLECTION_MAP_KEYS: case COLLECTION_MAP_VALUES:
            status = xrt_map_backing_snapshot_held(frame, slot, types,
                (const XrtMapBacking *)collection, projection == COLLECTION_MAP_KEYS);
            break;
        case COLLECTION_MAP_DISPLAY:
            status = xrt_map_backing_display_held(frame, slot, types, (const XrtMapBacking *)collection);
            break;
        case COLLECTION_SET_DISPLAY:
            status = xrt_set_backing_display_held(frame, slot, types, (const XrtSetBacking *)collection);
            break;
        }
    }
    XR_CHECK(xrt_managed_domain_enter(guard) == XRT_MANAGED_OK,
        "collection projection retirement uses the same live caller Root domain");
    xrt_managed_drop(pin);
    xrt_managed_domain_leave(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_map_project(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *map, XrtMapProjection projection, uint32_t source_id) {
    if (projection != XRT_MAP_KEYS && projection != XRT_MAP_VALUES && projection != XRT_MAP_DISPLAY)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    native_collection_project(frame, slot, map, (CollectionProjection)projection, NULL, source_id);
}
XR_FUNCDEF void xrt_map_json_values_publish(XrtManagedFrame *frame, size_t slot, const XrtManagedHeader *map,
    const XrtMapValuesResolver *resolver, uint32_t source) {
    if (!resolver || !resolver->resolve) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    native_collection_project(frame,slot,map,COLLECTION_MAP_VALUES,resolver,source);
}

typedef struct NativeMapValuesResolve {
    const XrtValueImage *image;
    uint32_t type;
} NativeMapValuesResolve;
static XrtManagedStatus native_map_values_resolve(void *context, XrtBoundInlineArray *out) {
    const NativeMapValuesResolve *call = context;
    XrtValueRoot *owner = xrt_value_root_active();
    if (!owner || !owner->managed || !call->image) return XRT_MANAGED_ARGUMENT;
    return native_inline_array_lookup(owner->managed,call->image,call->type,out);
}
XRAY_API void xrt_native_map_json_values(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t array_type, const XrtManagedHeader *map, uint32_t source) {
    NativeMapValuesResolve call = {image,array_type};
    const XrtMapValuesResolver resolver = {native_map_values_resolve,&call};
    xrt_map_json_values_publish(frame,slot,map,&resolver,source);
}
XRAY_API void xrt_native_set_display(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *set, uint32_t source_id) {
    native_collection_project(frame, slot, set, COLLECTION_SET_DISPLAY, NULL, source_id);
}
XRAY_API uint64_t xrt_string_hash(const XrtStringBacking *text) {
    return xrt_string_backing_hash(text);
}
XRAY_API int64_t xrt_native_map_index(const XrtManagedHeader *map, const XrtStringBacking *key, uint32_t source_id) {
    int64_t value = 0;
    if (!xrt_native_map_get(map, key, &value, source_id)) xrt_typed_panic(431, source_id);
    return value;
}
XRAY_API void xrt_native_map_update_place(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtMapUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    bool applied = false;
    /* One real Frame already protects both slots during key retirement. */
    if (status == XRT_MANAGED_OK && frame && binding.frame == frame && !binding.external &&
        binding.nulls == XRT_PLACE_NONNULL)
        status = xrt_map_try_update_local(frame, binding.slot, workspace, update, &applied, removed);
    if (status == XRT_MANAGED_OK && !applied)
        status = xrt_map_update_place(binding, frame, workspace, types, update, removed);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_map_string_set_local(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtStringBacking *key, const XrtStringBacking *value, uint32_t source_id) {
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = (!frame || binding.frame != frame || binding.external ||
        binding.nulls != XRT_PLACE_NONNULL) ? XRT_MANAGED_ARGUMENT :
        xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
    if (status == XRT_MANAGED_OK)
        status = xrt_map_string_set_place(binding, frame, workspace, billing, key, value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

static void native_scalar_map_set_local(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtStringBacking *key, int64_t value, bool floating, uint32_t source_id) {
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = (!frame || binding.frame != frame || binding.external ||
        binding.nulls != XRT_PLACE_NONNULL) ? XRT_MANAGED_ARGUMENT :
        xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
    if (status == XRT_MANAGED_OK)
        status = floating ? xrt_map_f64_set_bits_local(frame, binding.slot, workspace, billing, key, value) :
            xrt_map_bool_set_local(frame, binding.slot, workspace, billing, key, value != 0);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_map_bool_set_local(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtStringBacking *key, bool value, uint32_t source_id) {
    native_scalar_map_set_local(binding, frame, workspace, key, value, false, source_id);
}
XRAY_API void xrt_native_map_f64_set_local(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtStringBacking *key, int64_t bits, uint32_t source_id) {
    native_scalar_map_set_local(binding, frame, workspace, key, bits, true, source_id);
}
XRAY_API void xrt_native_set_create(XrtManagedFrame *frame, size_t slot,
    const XrtSetInput *input, uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=input ? xrt_native_values_backings(xrt_value_root_current(source_id),&types) : XRT_MANAGED_ARGUMENT;
    if (status==XRT_MANAGED_OK) status=xrt_set_backing_create(frame,slot,types,input->values,input->count);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API bool xrt_native_set_contains(const XrtManagedHeader *set, int64_t key, uint32_t source_id) {
    bool found=false;
    XrtManagedStatus status=xrt_set_backing_contains((const XrtSetBacking *)set,key,&found);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
    return found;
}
XRAY_API void xrt_native_set_update_place(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtSetUpdate *update, bool *removed, uint32_t source_id) {
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source_id),&types);
    if (status==XRT_MANAGED_OK) status=xrt_set_update_place(binding,frame,workspace,types,update,removed);
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source_id);
}
XRAY_API void xrt_native_pod_display_create(XrtManagedFrame *frame, size_t slot,
    const XrtPodDisplay *description, const void *bytes, uint32_t source_id) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_pod_display_create(frame, slot, types, description, bytes);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API void xrt_native_tuple_display_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const void *bytes, uint32_t source_id) {
    if (!image || !image->types || !type || type > image->type_count ||
        image->types[type - 1].kind != XRT_VALUE_TUPLE ||
        !(image->types[type - 1].flags & XRT_VALUE_INLINE_DISPLAY))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    struct XrtNativeValues *values = native_values(source_id);
    const XrtModuleState *state = image == values->state_image ? values->state : NULL;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = native_capture_plan(values, image, state,
        (XrtManagedLease){0}, type, &plan);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_tuple_display_create(frame, slot, types, image, type, bytes);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XR_FUNCDEF XrtManagedStatus xrt_json_display_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan *plan, const void *bytes) {
    if (!bytes || !image || !image->types || !type || type > image->type_count ||
        !xrt_value_image_json_scalar_shape(image, type - 1))
        return XRT_MANAGED_ARGUMENT;

    uint64_t snapshot[2];
    memcpy(snapshot, bytes, sizeof(snapshot));
    if (!xrt_value_json_input_valid(plan, snapshot)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *pin = NULL;
    if (xrt_value_json_owns(((const unsigned char *)snapshot)[0])) {
        memcpy(&pin, snapshot + 1, sizeof(pin));
        if (!xrt_managed_retain(pin)) return XRT_MANAGED_REFCOUNT;
    }

    XrtValueRoot *owner = native_frame_execution(frame);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = owner ? xrt_managed_slot_location(frame, slot, &guard) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) {
        /* Both metadata binding and output construction may invoke the provider. */
        if (!plan) {
            struct XrtNativeValues *values = owner->managed;
            const XrtModuleState *state = image == values->state_image ? values->state : NULL;
            status = native_capture_plan(values, image, state, (XrtManagedLease){0}, type, &plan);
            if (status == XRT_MANAGED_OK && !xrt_value_json_input_valid(plan, snapshot))
                status = XRT_MANAGED_ARGUMENT;
        }
        if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
        xrt_managed_domain_leave(guard);
    }
    if (status == XRT_MANAGED_OK)
        status = xrt_string_backing_json_display_held(frame, slot, types, image, type, snapshot);
    xrt_managed_drop(pin);
    return status;
}

XR_FUNCDEF void xrt_native_json_scalar_display_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const void *bytes, uint32_t source_id) {
    XrtManagedStatus status = xrt_json_display_create(frame, slot, image, type, NULL, bytes);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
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
