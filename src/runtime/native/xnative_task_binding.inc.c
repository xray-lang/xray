/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_binding.inc.c - The values that provide binds for a task
 *
 * KEY CONCEPT:
 *   A task's bindings are an immutable map from key identity to value. A
 *   provide makes a new map that shares most of the old one and remembers
 *   the old one for its end, so a child or a Context keeps the bindings it
 *   saw by owning one map, and a lookup never walks the enclosing provides.
 *
 *   The map is a trie of entries, each with one key and four branches, that
 *   a key descends by successive digits of its mixed address. The mix is a
 *   bijection on 64 bits, so two keys part within 32 digits: no lookup
 *   takes more steps than that, however many keys are bound, and a few keys
 *   take one or two.
 *
 * Entry counts are atomic, since children on any runner and Contexts share
 * them. An entry frees itself into the billing it was charged to, so a map
 * may outlive the task that made it.
 */
#define BINDING_DIGIT_BITS 2u
#define BINDING_BRANCHES (1u << BINDING_DIGIT_BITS)
struct XrtTaskBinding {
    _Atomic(size_t) owners;
    XrtManagedHeader *key, *box;
    XrtTaskBinding *branches[BINDING_BRANCHES];
    XrtBillingOwner *billing;
};
/* A provide in force: its end restores the map that was there before. Only
 * the task or the lane that provided reaches it. */
struct XrtTaskProvide {
    XrtTaskProvide *outer;
    XrtTaskBinding *restored;
};
/* The lanes of a batch run their callbacks at the same time for one task. Each
 * starts from the bindings of that task and has its own from there. */
typedef struct XrtLaneState {
    struct XrtBatch *batch;
    XrtTask *task; /* The one that waits for the batch, NULL for the root. */
    XrtTaskBinding *bindings;
    XrtTaskProvide *provides;
} XrtLaneState;
/* The lane that this thread runs. */
static XR_THREAD_LOCAL XrtLaneState *lane_here;
/* The task that the running code belongs to, NULL for the root. */
static XrtTask *task_here(const XrtScheduler *scheduler) {
    return lane_here ? lane_here->task : xrt_task_current(scheduler);
}
static XrtTaskBinding **binding_head(XrtScheduler *scheduler) {
    if (lane_here) return &lane_here->bindings;
    XrtTask *task=xrt_task_current(scheduler);
    return task ? &task->bindings : &scheduler->root_bindings;
}
static uint64_t binding_digits(const XrtManagedHeader *key) {
    return (uint64_t)(uintptr_t)key * UINT64_C(0x9e3779b97f4a7c15);
}
static unsigned binding_digit(uint64_t *digits) {
    unsigned digit=(unsigned)(*digits >> (64u-BINDING_DIGIT_BITS));
    *digits <<= BINDING_DIGIT_BITS;
    return digit;
}
static XrtTaskBinding *binding_retain(XrtTaskBinding *map) {
    /* Every owner occupies a distinct pointer slot in the scheduler or in a live entry. */
    if (map) atomic_fetch_add_explicit(&map->owners,1u,memory_order_relaxed);
    return map;
}
/* Recursion here and below is as deep as the trie: at most 32 entries. */
static void binding_release_within(XrtTaskBinding *map,XrtManagedHeader *dying) {
    if (!map || atomic_fetch_sub_explicit(&map->owners,1u,memory_order_acq_rel) != 1u) return;
    for (unsigned i=0;i<BINDING_BRANCHES;++i) binding_release_within(map->branches[i],dying);
    if (map->box) xrt_managed_drop_within(dying,map->box);
    if (map->key) xrt_managed_drop_within(dying,map->key);
    xrt_managed_metadata_free(map->billing,map,sizeof(*map));
}
static void binding_release(XrtTaskBinding *map) {
    binding_release_within(map,NULL);
}
static void binding_clear(XrtTaskBinding **head) {
    XrtTaskBinding *map=*head;
    *head=NULL;
    binding_release(map);
}
static void binding_provides_clear(XrtScheduler *scheduler,XrtTaskProvide **innermost) {
    while (*innermost) {
        XrtTaskProvide *provide=*innermost;
        *innermost=provide->outer;
        binding_release(provide->restored);
        xrt_managed_metadata_free(scheduler->billing,provide,sizeof(*provide));
    }
}
/* What a task bound or inherited, once it will run no more. */
static void binding_task_clear(XrtScheduler *scheduler,XrtTask *task) {
    XrtTaskCold *cold=task_cold_existing(task);
    if (cold) binding_provides_clear(scheduler,&cold->provides);
    binding_clear(&task->bindings);
}
static XrtManagedStatus binding_visit(XrtTaskBinding *map,XrtManagedOwnerVisitor visit,void *context) {
    if (!map) return XRT_MANAGED_OK;
    XrtManagedStatus status=visit(context,&map->key);
    if (status==XRT_MANAGED_OK) status=visit(context,&map->box);
    for (unsigned i=0;i<BINDING_BRANCHES && status==XRT_MANAGED_OK;++i)
        status=binding_visit(map->branches[i],visit,context);
    return status;
}
/* Makes the map that binds one more key, or binds it again: new entries on
 * the way to the key, and every other branch shared. */
static XrtManagedStatus binding_with(XrtScheduler *scheduler,XrtTaskBinding *map,
    XrtManagedHeader *key,XrtManagedHeader *box,XrtTaskBinding **out) {
    XrtTaskBinding *made=NULL,**slot=&made;
    uint64_t digits=binding_digits(key);
    for (;;) {
        bool here=!map || map->key==key;
        void *storage=NULL;
        XrtManagedStatus status=xrt_managed_metadata_allocate(scheduler->billing,sizeof(XrtTaskBinding),&storage);
        if (status!=XRT_MANAGED_OK) {
            binding_release(made);
            return status;
        }
        XrtTaskBinding *entry=storage;
        *entry=(XrtTaskBinding){.owners=1u,.billing=scheduler->billing};
        *slot=entry;
        XrtManagedHeader *bound_key=here ? key : map->key,*bound_box=here ? box : map->box;
        if (xrt_managed_retain(bound_key)) entry->key=bound_key;
        if (entry->key && xrt_managed_retain(bound_box)) entry->box=bound_box;
        if (!entry->box) {
            binding_release(made);
            return XRT_MANAGED_REFCOUNT;
        }
        unsigned next=here ? BINDING_BRANCHES : binding_digit(&digits);
        for (unsigned i=0;map && i<BINDING_BRANCHES;++i)
            if (i!=next) entry->branches[i]=binding_retain(map->branches[i]);
        if (here) break;
        slot=&entry->branches[next];
        map=map->branches[next];
    }
    *out=made;
    return XRT_MANAGED_OK;
}
static XrtTaskBinding *binding_snapshot(int64_t context) {
    XrtTaskBinding *map=NULL;
    memcpy(&map,&(uintptr_t){(uintptr_t)context},sizeof(map));
    return map;
}
XR_FUNC void xrt_task_context_retain(int64_t context) {
    (void)binding_retain(binding_snapshot(context));
}
XR_FUNC void xrt_task_context_release(int64_t context,XrtManagedHeader *dying) {
    binding_release_within(binding_snapshot(context),dying);
}
XR_FUNC XrtManagedStatus xrt_task_context_owners(int64_t context,XrtManagedOwnerVisitor visit,void *visitor_context) {
    return binding_visit(binding_snapshot(context),visit,visitor_context);
}
/* The map in force, borrowed: a Context retains it when made. */
XR_FUNC int64_t xrt_sched_context_capture(XrtScheduler *scheduler) {
    XrtTaskBinding *map=scheduler?*binding_head(scheduler):NULL;
    return (int64_t)(uintptr_t)map;
}
XR_FUNC XrtManagedHeader *xrt_sched_binding_lookup(XrtScheduler *scheduler,XrtManagedHeader *key) {
    uint64_t digits=binding_digits(key);
    for (const XrtTaskBinding *map=scheduler?*binding_head(scheduler):NULL;map;
         map=map->branches[binding_digit(&digits)])
        if (map->key==key) return map->box;
    return key;
}
/* The provides that the running code may end. The root continuation ends
 * what the root provided before its first wait, so both use the root's. */
static XrtManagedStatus binding_provides(XrtScheduler *scheduler,XrtTaskProvide ***out) {
    if (lane_here) {
        *out=&lane_here->provides;
        return XRT_MANAGED_OK;
    }
    XrtTask *task=xrt_task_current(scheduler);
    XrtTaskCold *cold=NULL;
    if (!task || task->root_continuation) {
        *out=&scheduler->root_provides;
        return XRT_MANAGED_OK;
    }
    XrtManagedStatus status=task_cold(scheduler,task,&cold);
    if (status==XRT_MANAGED_OK) *out=&cold->provides;
    return status;
}
/* Puts a map in force until the matching pop. Owns the map either way. */
static XrtManagedStatus binding_enter(XrtScheduler *scheduler,XrtTaskBinding *map) {
    XrtTaskProvide **innermost=NULL;
    void *storage=NULL;
    XrtManagedStatus status=binding_provides(scheduler,&innermost);
    if (status==XRT_MANAGED_OK)
        status=xrt_managed_metadata_allocate(scheduler->billing,sizeof(XrtTaskProvide),&storage);
    if (status!=XRT_MANAGED_OK) {
        binding_release(map);
        return status;
    }
    XrtTaskBinding **head=binding_head(scheduler);
    XrtTaskProvide *provide=storage;
    *provide=(XrtTaskProvide){*innermost,*head};
    *innermost=provide;
    *head=map;
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_sched_binding_push(XrtScheduler *scheduler,XrtManagedHeader *key,XrtManagedHeader *box) {
    XRT_PROVEN(key && box && key->ops==box->ops, "a binding boxes a value of its key's type");
    XrtManagedStatus status=prepare(scheduler);
    if (status!=XRT_MANAGED_OK) return status;
    XrtTaskBinding *map=NULL;
    status=binding_with(scheduler,*binding_head(scheduler),key,box,&map);
    if (status!=XRT_MANAGED_OK) return status;
    XrtManagedPublication publication = {.billing=scheduler->billing};
    (void)xrt_managed_publication_add(&publication,key);
    (void)xrt_managed_publication_add(&publication,box);
    status = xrt_managed_publication_commit(&publication);
    if (status != XRT_MANAGED_OK) {
        binding_release(map);
        return status;
    }
    return binding_enter(scheduler,map);
}
/* Adds the bindings of one map to another, which it owns and replaces. */
static XrtManagedStatus binding_merge(XrtScheduler *scheduler,XrtTaskBinding **map,const XrtTaskBinding *added) {
    if (!added) return XRT_MANAGED_OK;
    XrtTaskBinding *next=NULL;
    XrtManagedStatus status=binding_with(scheduler,*map,added->key,added->box,&next);
    if (status!=XRT_MANAGED_OK) return status;
    binding_release(*map);
    *map=next;
    for (unsigned i=0;i<BINDING_BRANCHES && status==XRT_MANAGED_OK;++i)
        status=binding_merge(scheduler,map,added->branches[i]);
    return status;
}
/* Binds every key of a Context as one provide. */
XR_FUNC XrtManagedStatus xrt_sched_binding_spread(XrtScheduler *scheduler,int64_t context) {
    XrtTaskBinding *added=binding_snapshot(context);
    XrtManagedStatus status=prepare(scheduler);
    if (status!=XRT_MANAGED_OK) return status;
    XrtTaskBinding *current=*binding_head(scheduler);
    /* A task that has bound nothing else, or nothing since the capture,
     * shares the whole map. */
    bool whole=!current || current==added;
    XrtTaskBinding *map=binding_retain(whole ? added : current);
    if (!whole) status=binding_merge(scheduler,&map,added);
    if (status!=XRT_MANAGED_OK) {
        binding_release(map);
        return status;
    }
    return binding_enter(scheduler,map);
}
XR_FUNC XrtManagedStatus xrt_sched_binding_pop(XrtScheduler *scheduler) {
    XRT_PROVEN(scheduler, "bindings pop inside an execution");
    XrtTaskProvide **innermost=NULL;
    XrtManagedStatus status=binding_provides(scheduler,&innermost);
    XRT_PROVEN(status==XRT_MANAGED_OK && *innermost, "a provide ends in the task that began it");
    XrtTaskProvide *provide=*innermost;
    XrtTaskBinding **head=binding_head(scheduler),*map=*head;
    *innermost=provide->outer;
    *head=provide->restored;
    xrt_managed_metadata_free(scheduler->billing,provide,sizeof(*provide));
    binding_release(map);
    return XRT_MANAGED_OK;
}
