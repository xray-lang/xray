/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_copy.c - Storage that one value alone holds
 *
 * KEY CONCEPT:
 *   One pass repeats each shared level and then looks into its rows. A queue
 *   holds the levels to look into, so deep values need no deep stack.
 */
#include "xnative_value_copy.h"
#include "xnative_array_backing.h"
#include "xnative_hash_table.h"
#include "xnative_map_backing.h"
#include "xnative_status.h"
#include "xnative_task.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include <string.h>

typedef struct Separation {
    const XrtBackingTypes *types;
    XrtBillingOwner *billing;
    XrtManagedHeader **storage;
    size_t count, capacity;
    XrtManagedHeader *local[16];
} Separation;

/* What a level is made of, read from the object itself. */
typedef enum LevelKind {
    LEVEL_NONE, LEVEL_SCALARS, LEVEL_ROWS, LEVEL_TABLE, LEVEL_TEXT_MAP, LEVEL_TASKS
} LevelKind;
typedef struct Level {
    LevelKind kind;
    XrtBackingArrayKind family;
    const XrtValuePlan *row; /* What the rows hold besides keys. */
} Level;

static Level level_of(const XrtManagedHeader *owner) {
    Level level = {LEVEL_NONE, XRT_BACKING_ARRAY_COUNT, NULL};
    if ((level.row = xrt_array_backing_inline_element(owner))) level.kind = LEVEL_ROWS;
    else if ((level.row = xrt_hash_type(owner))) {
        level.kind = LEVEL_TABLE;
        level.row = xrt_value_plan_hash_layout(level.row)->value;
    } else if ((level.family = xrt_backing_array_family(owner)) != XRT_BACKING_ARRAY_COUNT) level.kind = LEVEL_SCALARS;
    else if (xrt_map_backing_matches(owner)) level.kind = LEVEL_TEXT_MAP;
    else if (xrt_task_array_owner(owner)) level.kind = LEVEL_TASKS;
    return level;
}
static XrtManagedStatus level_repeat(const Separation *work, const Level *level, const XrtManagedHeader *source,
    XrtManagedHeader **empty) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)source;
    switch (level->kind) {
    case LEVEL_SCALARS:
        return xrt_array_backing_copy_create(work->types, level->family, array, array->capacity, empty);
    case LEVEL_ROWS: return xrt_array_backing_inline_copy_create(array, empty);
    case LEVEL_TABLE: return xrt_hash_copy_create(source, empty);
    case LEVEL_TEXT_MAP: return xrt_map_backing_copy_create(work->types, (const XrtMapBacking *)source, empty);
    case LEVEL_TASKS: return xrt_task_array_copy_create(source, empty);
    case LEVEL_NONE: break;
    }
    XR_UNREACHABLE();
}

static XrtManagedStatus separation_queue(Separation *work, XrtManagedHeader *level) {
    if (work->count == work->capacity) {
        if (work->capacity > SIZE_MAX / (2 * sizeof(*work->storage))) return XRT_MANAGED_OVERFLOW;
        void *block = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(work->billing,
            2 * work->capacity * sizeof(*work->storage), &block);
        if (status != XRT_MANAGED_OK) return status;
        memcpy(block, work->storage, work->count * sizeof(*work->storage));
        if (work->storage != work->local)
            xrt_managed_metadata_free(work->billing, work->storage, work->capacity * sizeof(*work->storage));
        work->storage = block;
        work->capacity *= 2;
    }
    work->storage[work->count++] = level;
    return XRT_MANAGED_OK;
}
/* The slot belongs to the value, or to a level that the value alone holds. */
static XrtManagedStatus separate_slot(void *context, XrtManagedHeader **slot) {
    Separation *work = context;
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, slot, sizeof(owner));
    if (!owner) return XRT_MANAGED_OK;
    const Level level = level_of(owner);
    if (level.kind == LEVEL_NONE) return XRT_MANAGED_OK;
    if (!xr_signed_rc_unique(&owner->references)) {
        XrtManagedHeader *made = NULL;
        XrtManagedStatus status = level_repeat(work, &level, owner, &made);
        if (status != XRT_MANAGED_OK) return status;
        memcpy(slot, &made, sizeof(made));
        xrt_managed_drop(owner);
        owner = made;
    }
    if (!work->billing) work->billing = owner->ops->billing;
    return level.row && xrt_value_plan_holds_storage(level.row) ? separation_queue(work, owner) : XRT_MANAGED_OK;
}
static XrtManagedStatus separation_finish(Separation *work, XrtManagedStatus status) {
    while (status == XRT_MANAGED_OK && work->count)
        status = xrt_managed_owners_traverse(work->storage[--work->count], separate_slot, work);
    if (work->storage != work->local)
        xrt_managed_metadata_free(work->billing, work->storage, work->capacity * sizeof(*work->storage));
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_owner_separate(const XrtBackingTypes *types, XrtManagedHeader **slot) {
    XRT_PROVEN(types && slot, "a separated owner names its slot");
    Separation work = {.types=types, .capacity=sizeof(work.local) / sizeof(*work.local)};
    work.storage = work.local;
    return separation_finish(&work, separate_slot(&work, slot));
}
XR_FUNCDEF XrtManagedStatus xrt_value_separate(const XrtBackingTypes *types, const XrtValuePlan *plan, void *value) {
    XRT_PROVEN(types && plan && value, "a separated value names its type");
    if (!xrt_value_plan_holds_storage(plan)) return XRT_MANAGED_OK;
    Separation work = {.types=types, .capacity=sizeof(work.local) / sizeof(*work.local)};
    work.storage = work.local;
    return separation_finish(&work, xrt_value_owners_traverse(plan, value, separate_slot, &work));
}
