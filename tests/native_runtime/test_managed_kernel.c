/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_managed_kernel.c - Dynamic allocator, schema and physical-owner retirement
 */
#include "runtime/native/xnative_managed.h"
#include "runtime/native/xnative_managed_root.h"
#include "xray_native_managed_root.h"
#include "base/xmalloc.h"
#include "os/os_thread.h"
#include <stdalign.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Audit {
    _Atomic(size_t) bytes, blocks, finalized, callbacks, fail_after, allocation_calls;
    _Atomic(bool) reenter;
    XrtBillingOwner *owner;
    XrtRuntimeTypePlan *plan;
    XrtManagedOps *saved;
} Audit;
typedef struct Provider { _Atomic(int32_t) references; Audit *audit; } Provider;
typedef struct Payload {
    XrtManagedHeader header;
    XrtManagedHeader *child;
    size_t capacity, length;
} Payload;

static Provider *provider_new(Audit *audit) {
    Provider *provider = xr_malloc(sizeof(*provider));
    CHECK(provider);
    atomic_init(&provider->references, -1);
    provider->audit = audit;
    atomic_fetch_add(&audit->bytes, sizeof(*provider));
    atomic_fetch_add(&audit->blocks, 1);
    atomic_store(&audit->fail_after, SIZE_MAX);
    return provider;
}
static bool provider_retain(void *context) {
    Provider *provider = context;
    return xr_signed_rc_retain(&provider->references);
}
static void provider_drop(void *context) {
    Provider *provider = context;
    XrSignedRcRelease release = xr_signed_rc_release(&provider->references);
    CHECK(release != XR_SIGNED_RC_INVALID);
    if (release != XR_SIGNED_RC_LAST) return;
    Audit *audit = provider->audit;
    CHECK(atomic_fetch_sub(&audit->bytes, sizeof(*provider)) == sizeof(*provider));
    CHECK(atomic_fetch_sub(&audit->blocks, 1) == 1);
    xr_free(provider);
    atomic_fetch_add(&audit->finalized, 1);
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = ((Provider *)context)->audit;
    atomic_fetch_add(&audit->allocation_calls, 1);
    size_t budget = atomic_load(&audit->fail_after);
    while (budget != SIZE_MAX) {
        if (!budget) return NULL;
        if (atomic_compare_exchange_weak(&audit->fail_after, &budget, budget - 1)) break;
    }
    if (atomic_exchange(&audit->reenter, false))
        OK(xrt_managed_ops_bind(audit->owner, audit->plan, &audit->saved));
    void *memory = xr_malloc(bytes);
    if (memory) { atomic_fetch_add(&audit->bytes, bytes); atomic_fetch_add(&audit->blocks, 1); }
    return memory;
}
static void provider_deallocate(void *context, void *memory, size_t bytes) {
    Audit *audit = ((Provider *)context)->audit;
    CHECK(atomic_fetch_sub(&audit->bytes, bytes) >= bytes);
    CHECK(atomic_fetch_sub(&audit->blocks, 1) > 1);
    xr_free(memory);
}
static XrtManagedAllocator allocator_for(Provider *provider) {
    return (XrtManagedAllocator){provider, provider_allocate, provider_deallocate,
        {provider, provider_retain, provider_drop}};
}
static void payload_callback(XrtManagedHeader *value, void *context) {
    Provider *provider = context;
    CHECK(!((Payload *)value)->child && atomic_load(&provider->audit->bytes) > 0);
    atomic_fetch_add(&provider->audit->callbacks, 1);
}
static XrtRuntimeTypeSpec payload_spec(Provider *provider, const size_t *fields, size_t count) {
    return (XrtRuntimeTypeSpec){.fixed_size=sizeof(Payload), .alignment=alignof(Payload),
        .capacity_offset=offsetof(Payload, capacity), .stride=1, .child_offsets=fields, .child_count=count,
        .drop_payload=provider ? payload_callback : NULL,
        .code=provider ? (XrtManagedLease){provider, provider_retain, provider_drop} : (XrtManagedLease){0}};
}
static void balanced(Audit *audit) {
    CHECK(!atomic_load(&audit->bytes) && !atomic_load(&audit->blocks) && atomic_load(&audit->finalized) == 1);
}
static void *retire_worker(void *value) {
    xrt_managed_drop(value);
    return NULL;
}

static XrtBillingOwner *default_owner_borrow;
static XrtBillingStats default_baseline;
static unsigned default_callbacks;
static void default_payload_callback(XrtManagedHeader *value, void *context) {
    Payload *payload = (Payload *)value;
    CHECK(!context && !payload->child && payload->capacity > payload->length);
    ++default_callbacks;
    if (payload->length == 1) {
        XrtBillingStats stats = xrt_billing_owner_stats(default_owner_borrow);
        CHECK(default_callbacks == 2);
        CHECK(stats.bytes == default_baseline.bytes + sizeof(Payload) + 129 &&
            stats.blocks == default_baseline.blocks + 1);
        default_owner_borrow = NULL;
    }
}
static void default_provider_retirement(void) {
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &owner));
    size_t field = offsetof(Payload, child);
    XrtRuntimeTypeSpec spec = payload_spec(NULL, &field, 1);
    spec.drop_payload = default_payload_callback;
    CHECK(!spec.code.context && !spec.code.retain && !spec.code.drop);
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    default_baseline = xrt_billing_owner_stats(owner);
    XrtManagedPending parent = {0}, child = {0};
    OK(xrt_managed_prepare(ops, sizeof(Payload) + 129, &parent));
    OK(xrt_managed_prepare(ops, sizeof(Payload) + 9, &child));
    CHECK(((Payload *)parent.value)->capacity == 129 && ((Payload *)child.value)->capacity == 9);
    ((Payload *)parent.value)->length = 1;
    ((Payload *)child.value)->length = 2;
    XrtManagedHeader *leaf = NULL, *root = NULL;
    OK(xrt_managed_commit(&child, &leaf));
    ((Payload *)parent.value)->child = leaf;
    OK(xrt_managed_commit(&parent, &root));
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    default_owner_borrow = owner;
    xrt_billing_owner_drop(owner);
    CHECK(!default_callbacks);
    xrt_managed_drop(root);
    CHECK(default_callbacks == 2 && !default_owner_borrow);
}

static void dynamic_retirement(void) {
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *left = NULL, *right = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &left));
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &right));
    size_t field = offsetof(Payload, child);
    XrtRuntimeTypeSpec spec = payload_spec(provider, &field, 1);
    XrtRuntimeTypePlan *plan = NULL;
    OK(xrt_runtime_type_plan_new(right, &spec, &plan));
    field = SIZE_MAX; /* The plan owns the original physical field inventory. */
    XrtManagedOps *a = NULL, *b = NULL;
    OK(xrt_managed_ops_bind(left, plan, &a));
    OK(xrt_managed_ops_bind(right, plan, &b));
    XrtManagedPending parent = {0}, child = {0};
    OK(xrt_managed_prepare(a, sizeof(Payload) + 129, &parent));
    OK(xrt_managed_prepare(b, sizeof(Payload) + 67, &child));
    XrtManagedHeader *leaf = NULL, *root = NULL;
    OK(xrt_managed_commit(&child, &leaf));
    ((Payload *)parent.value)->child = leaf;
    ((Payload *)parent.value)->length = 1;
    OK(xrt_managed_commit(&parent, &root));
    CHECK(((Payload *)root)->capacity == 129);
    xrt_managed_ops_drop(a); xrt_managed_ops_drop(b);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(left); xrt_billing_owner_drop(right);
    provider_drop(provider);
    CHECK(!atomic_load(&audit.finalized) && atomic_load(&audit.callbacks) == 0);
    xr_thread_t retire;
    CHECK(xr_thread_create(&retire, retire_worker, root));
    CHECK(xr_thread_join(retire, NULL) == 0);
    CHECK(atomic_load(&audit.callbacks) == 2);
    balanced(&audit);
}

static void failure_atomicity(void) {
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *owner = NULL;
    atomic_store(&audit.fail_after, 0);
    CHECK(xrt_billing_owner_new(&allocator, SIZE_MAX, &owner) == XRT_MANAGED_OOM && !owner);
    atomic_store(&audit.fail_after, SIZE_MAX);
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &owner));
    XrtBillingStats baseline = xrt_billing_owner_stats(owner);
    XrtRuntimeTypeSpec spec = payload_spec(NULL, NULL, 0);
    XrtRuntimeTypePlan *plan = NULL;
    xrt_billing_owner_fail_after(owner, 0);
    CHECK(xrt_runtime_type_plan_new(owner, &spec, &plan) == XRT_MANAGED_OOM && !plan);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes);
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    XrtManagedOps *ops = NULL;
    baseline = xrt_billing_owner_stats(owner);
    xrt_billing_owner_fail_after(owner, 0);
    CHECK(xrt_managed_ops_bind(owner, plan, &ops) == XRT_MANAGED_OOM && !ops);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes);
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    XrtManagedPending pending = {0};
    baseline = xrt_billing_owner_stats(owner);
    xrt_billing_owner_fail_after(owner, 0);
    CHECK(xrt_managed_prepare(ops, sizeof(Payload) + 100, &pending) == XRT_MANAGED_OOM && !pending.value);
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    atomic_store(&audit.fail_after, 0);
    CHECK(xrt_managed_prepare(ops, sizeof(Payload) + 100, &pending) == XRT_MANAGED_OOM && !pending.value);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes &&
        xrt_billing_owner_stats(owner).blocks == baseline.blocks &&
        xrt_billing_owner_stats(owner).allocations == baseline.allocations);
    atomic_store(&audit.fail_after, SIZE_MAX);
    OK(xrt_managed_prepare(ops, sizeof(Payload) + 100, &pending));
    XrtManagedHeader *result = NULL;
    /* Abort releases the token's real extent whatever the payload's capacity says. */
    ((Payload *)pending.value)->capacity = SIZE_MAX;
    xrt_managed_abort(&pending);
    CHECK(!pending.value && xrt_billing_owner_stats(owner).bytes == baseline.bytes);
    OK(xrt_managed_prepare(ops, sizeof(Payload) + 2, &pending));
    OK(xrt_managed_commit(&pending, &result));
    xrt_managed_drop(result);
    xrt_managed_ops_drop(ops); xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner); provider_drop(provider);
    balanced(&audit);
}

static void reentrant_binding(void) {
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &owner));
    XrtRuntimeTypeSpec spec = payload_spec(NULL, NULL, 0);
    XrtRuntimeTypePlan *plan = NULL;
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    XrtBillingStats baseline = xrt_billing_owner_stats(owner);
    audit.owner = owner; audit.plan = plan;
    atomic_store(&audit.reenter, true);
    XrtManagedOps *ops = NULL;
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    CHECK(ops == audit.saved && xrt_billing_owner_stats(owner).blocks == baseline.blocks + 1 &&
        xrt_billing_owner_stats(owner).allocations == baseline.allocations + 2);
    xrt_managed_ops_drop(ops); xrt_managed_ops_drop(audit.saved);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes);
    xrt_runtime_type_plan_drop(plan); xrt_billing_owner_drop(owner); provider_drop(provider);
    balanced(&audit);
}

typedef struct Worker { XrtBillingOwner *owner; XrtRuntimeTypePlan *plan; } Worker;
static void *bind_worker(void *opaque) {
    Worker *worker = opaque;
    for (unsigned i = 0; i < 250; ++i) {
        XrtManagedOps *ops = NULL;
        OK(xrt_managed_ops_bind(worker->owner, worker->plan, &ops));
        XrtManagedPending pending = {0};
        OK(xrt_managed_prepare(ops, sizeof(Payload) + i, &pending));
        XrtManagedHeader *value = NULL;
        OK(xrt_managed_commit(&pending, &value));
        xrt_managed_ops_drop(ops);
        xrt_managed_drop(value);
    }
    return NULL;
}
static void concurrent_final_free(void) {
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &owner));
    XrtRuntimeTypeSpec spec = payload_spec(NULL, NULL, 0);
    XrtRuntimeTypePlan *plan = NULL;
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    XrtBillingStats baseline = xrt_billing_owner_stats(owner);
    Worker worker = {owner, plan};
    xr_thread_t threads[4];
    for (unsigned i = 0; i < 4; ++i) CHECK(xr_thread_create(&threads[i], bind_worker, &worker));
    for (unsigned i = 0; i < 4; ++i) CHECK(xr_thread_join(threads[i], NULL) == 0);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes &&
        xrt_billing_owner_stats(owner).blocks == baseline.blocks);
    xrt_runtime_type_plan_drop(plan); xrt_billing_owner_drop(owner); provider_drop(provider);
    balanced(&audit);
}

static void deep_chain_retirement(void) {
    typedef struct Node { XrtManagedHeader header; XrtManagedHeader *child; } Node;
    const size_t count = 100000;
    size_t field = offsetof(Node, child);
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(Node), .alignment=alignof(Node),
        .capacity_offset=SIZE_MAX, .child_offsets=&field, .child_count=1};
    XrtBillingOwner *owner = NULL;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &owner));
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    XrtBillingStats baseline = xrt_billing_owner_stats(owner);
    XrtManagedHeader *head = NULL;
    for (size_t i = 0; i < count; ++i) {
        XrtManagedPending pending = {0};
        OK(xrt_managed_prepare(ops, sizeof(Node), &pending));
        CHECK(!((Node *)pending.value)->child);
        ((Node *)pending.value)->child = head;
        head = NULL;
        OK(xrt_managed_commit(&pending, &head));
    }
    size_t actual = 0;
    for (Node *node = (Node *)head; node; node = (Node *)node->child) {
        CHECK(++actual <= count && xr_signed_rc_read(&node->header.references) == 1);
    }
    CHECK(actual == count && xrt_billing_owner_stats(owner).blocks == baseline.blocks + count &&
        xrt_billing_owner_stats(owner).bytes == baseline.bytes + count * sizeof(Node));
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner);
    puts("built and verified 100000 single-owner nodes");
    CHECK(fflush(stdout) == 0);
    xrt_managed_drop(head);
    puts("deep managed chain passed");
}

typedef struct RetireNode {
    XrtManagedHeader header;
    size_t serial, charge;
    XrtManagedHeader *first;
    uint64_t gap[3];
    XrtManagedHeader *second;
    size_t capacity;
    uint64_t gap_after;
    XrtManagedHeader *third;
} RetireNode;
typedef struct RetirementAudit {
    Audit provider;
    XrtBillingOwner *owner;
    XrtBillingStats metadata;
    size_t bytes, blocks, callbacks, allocations, provider_allocations;
    XrtManagedHeader *shared;
} RetirementAudit;
/* The mark of a literal. Retirement keeps it, and the bits below count weak
 * references, of which there are none here. */
static const uint32_t payload_flags = UINT32_C(0x40000000);

static void retirement_callback(XrtManagedHeader *value, void *context) {
    Provider *provider = context;
    RetirementAudit *audit = (RetirementAudit *)provider->audit;
    RetireNode *node = (RetireNode *)value;
    CHECK(xr_signed_rc_read(&value->references) == 0 && value->flags == payload_flags);
    CHECK(!node->first && !node->second && !node->third);
    CHECK(node->gap[0] == UINT64_C(0x123456789abcdef0) &&
        node->gap[1] == node->serial && node->gap[2] == ~node->serial &&
        node->gap_after == UINT64_C(0xfedcba9876543210));
    CHECK(node->serial == audit->callbacks);
    if (audit->shared && !node->serial) {
        CHECK(xr_signed_rc_read(&audit->shared->references) == 1 &&
            audit->shared->flags == payload_flags);
    }
    if (value == audit->shared) audit->shared = NULL;
    XrtBillingStats stats = xrt_billing_owner_stats(audit->owner);
    CHECK(!stats.fail_after && stats.allocations == audit->allocations);
    CHECK(atomic_load(&audit->provider.allocation_calls) == audit->provider_allocations);
    CHECK(stats.bytes == audit->metadata.bytes + audit->bytes &&
        stats.blocks == audit->metadata.blocks + audit->blocks);
    CHECK(atomic_load(&audit->provider.bytes) == stats.bytes + sizeof(*provider) &&
        atomic_load(&audit->provider.blocks) == stats.blocks + 1);
    CHECK(audit->bytes >= node->charge && audit->blocks > 0);
    audit->bytes -= node->charge;
    --audit->blocks;
    ++audit->callbacks;
}
static XrtRuntimeTypeSpec retirement_spec(Provider *provider, size_t count) {
    static const size_t fields[] = {offsetof(RetireNode, first),
        offsetof(RetireNode, second), offsetof(RetireNode, third)};
    CHECK(count <= 3);
    return (XrtRuntimeTypeSpec){.fixed_size=sizeof(RetireNode), .alignment=alignof(RetireNode),
        .capacity_offset=offsetof(RetireNode, capacity), .stride=3, .child_offsets=fields,
        .child_count=count, .drop_payload=retirement_callback, .code={provider, provider_retain, provider_drop}};
}
static void retirement_prepare(XrtManagedOps *ops, size_t serial, XrtManagedPending *pending) {
    size_t bytes = sizeof(RetireNode) + (7 + serial % 11) * 3;
    OK(xrt_managed_prepare(ops, bytes, pending));
    RetireNode *node = (RetireNode *)pending->value;
    CHECK(!node->first && !node->second && !node->third);
    node->header.flags = payload_flags;
    node->serial = serial; node->charge = bytes;
    node->gap[0] = UINT64_C(0x123456789abcdef0);
    node->gap[1] = serial; node->gap[2] = ~serial;
    node->gap_after = UINT64_C(0xfedcba9876543210);
}
static XrtManagedHeader *retirement_node(XrtManagedOps *ops, size_t serial,
    XrtManagedHeader *first, XrtManagedHeader *second, XrtManagedHeader *third) {
    XrtManagedPending pending = {0};
    retirement_prepare(ops, serial, &pending);
    RetireNode *node = (RetireNode *)pending.value;
    node->first = first; node->second = second; node->third = third;
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_commit(&pending, &value));
    return value;
}
static void retirement_begin(RetirementAudit *audit, size_t count) {
    XrtBillingStats stats = xrt_billing_owner_stats(audit->owner);
    audit->bytes = stats.bytes - audit->metadata.bytes;
    audit->blocks = stats.blocks - audit->metadata.blocks;
    audit->allocations = stats.allocations;
    audit->provider_allocations = atomic_load(&audit->provider.allocation_calls);
    CHECK(audit->blocks == count && stats.allocations == audit->metadata.allocations + count);
    xrt_billing_owner_fail_after(audit->owner, 0);
    atomic_store(&audit->provider.fail_after, 0);
}

/* Two different parents consume the shared leaf's two real references. The
 * first parent's callback precedes that leaf's last release through the other. */
static void sparse_dag_retirement(void) {
    RetirementAudit audit = {0};
    Provider *provider = provider_new(&audit.provider);
    XrtManagedAllocator allocator = allocator_for(provider);
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &audit.owner));
    const size_t counts[] = {0, 1, 3};
    XrtRuntimeTypePlan *plans[3] = {0};
    XrtManagedOps *ops[3] = {0};
    for (size_t i = 0; i < 3; ++i) {
        XrtRuntimeTypeSpec spec = retirement_spec(provider, counts[i]);
        OK(xrt_runtime_type_plan_new(audit.owner, &spec, &plans[i]));
        OK(xrt_managed_ops_bind(audit.owner, plans[i], &ops[i]));
    }
    audit.metadata = xrt_billing_owner_stats(audit.owner);
    XrtManagedHeader *shared = retirement_node(ops[0], 2, NULL, NULL, NULL);
    CHECK(xrt_managed_retain(shared) && xr_signed_rc_read(&shared->references) == 2);
    audit.shared = shared;
    XrtManagedHeader *left = retirement_node(ops[1], 0, shared, NULL, NULL);
    XrtManagedHeader *leaf = retirement_node(ops[0], 1, NULL, NULL, NULL);
    XrtManagedHeader *right = retirement_node(ops[2], 3, leaf, shared, NULL);
    leaf = NULL; shared = NULL;
    XrtManagedHeader *root = retirement_node(ops[2], 4, left, NULL, right);
    left = NULL; right = NULL;
    retirement_begin(&audit, 5);
    xrt_managed_drop(root);
    CHECK(audit.callbacks == 5 && !audit.bytes && !audit.blocks && !audit.shared);
    XrtBillingStats final = xrt_billing_owner_stats(audit.owner);
    CHECK(final.bytes == audit.metadata.bytes && final.blocks == audit.metadata.blocks &&
        final.allocations == audit.allocations);
    for (size_t i = 0; i < 3; ++i) {
        xrt_managed_ops_drop(ops[i]); xrt_runtime_type_plan_drop(plans[i]);
    }
    xrt_billing_owner_drop(audit.owner); provider_drop(provider);
    balanced(&audit.provider);
    CHECK(atomic_load(&audit.provider.allocation_calls) == audit.provider_allocations);
    puts("sparse owned schemas and shared DAG passed");
}

static void deep_branch_retirement(bool abort_pending) {
    const size_t count = 100000;
    RetirementAudit audit = {0};
    Provider *provider = provider_new(&audit.provider);
    XrtManagedAllocator allocator = allocator_for(provider);
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &audit.owner));
    XrtRuntimeTypeSpec spec = retirement_spec(provider, 2);
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new(audit.owner, &spec, &plan));
    OK(xrt_managed_ops_bind(audit.owner, plan, &ops));
    audit.metadata = xrt_billing_owner_stats(audit.owner);
    XrtManagedHeader *head = NULL;
    size_t bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        XrtManagedPending pending = {0};
        retirement_prepare(ops, i, &pending);
        bytes += pending.allocation_bytes;
        ((RetireNode *)pending.value)->first = head;
        head = NULL;
        OK(xrt_managed_commit(&pending, &head));
    }
    size_t actual = 0;
    for (RetireNode *node = (RetireNode *)head; node; node = (RetireNode *)node->first) {
        CHECK(++actual <= count && node->serial == count - actual &&
            !node->second && !node->third && node->header.flags == payload_flags &&
            xr_signed_rc_read(&node->header.references) == 1);
    }
    CHECK(actual == count && xrt_billing_owner_stats(audit.owner).bytes == audit.metadata.bytes + bytes);
    XrtManagedPending pending = {0};
    if (abort_pending) {
        retirement_prepare(ops, count, &pending);
        ((RetireNode *)pending.value)->first = head;
        head = NULL;
        ((RetireNode *)pending.value)->capacity = SIZE_MAX;
    }
    retirement_begin(&audit, count + (abort_pending ? 1 : 0));
    xrt_managed_ops_drop(ops); xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(audit.owner); provider_drop(provider);
    CHECK(!atomic_load(&audit.provider.finalized));
    if (abort_pending) {
        xrt_managed_abort(&pending);
        CHECK(!pending.value && !pending.allocation_bytes);
    } else xrt_managed_drop(head);
    CHECK(audit.callbacks == count + (abort_pending ? 1 : 0) && !audit.bytes && !audit.blocks);
    balanced(&audit.provider);
    CHECK(atomic_load(&audit.provider.allocation_calls) == audit.provider_allocations);
    puts(abort_pending ? "pending abort with deep published child passed" :
        "100000 two-child nodes with NULL second edges passed");
}

typedef struct TailRow {
    uint64_t marker;
    XrtManagedHeader *first;
    uint64_t gap;
    XrtManagedHeader *second;
} TailRow;
typedef struct TailPayload {
    XrtManagedHeader header;
    XrtManagedHeader *fixed;
    size_t capacity, serial, rows, charge, owner, fixed_count, tail_count;
} TailPayload;
typedef struct TailInit { size_t serial, rows, owner, fixed_count, tail_count; } TailInit;
typedef struct TailAudit {
    Audit provider;
    XrtBillingOwner *owners[2];
    XrtBillingStats metadata[2];
    size_t bytes[2], blocks[2], allocations[2], callbacks, provider_allocations;
    XrtManagedHeader *shared;
} TailAudit;
static TailRow *tail_rows(TailPayload *value) { return (TailRow *)(value + 1); }
static void tail_callback(XrtManagedHeader *header, void *context) {
    Provider *provider = context;
    TailAudit *audit = (TailAudit *)provider->audit;
    TailPayload *value = (TailPayload *)header;
    CHECK(xr_signed_rc_read(&header->references) == 0 && header->flags == payload_flags);
    CHECK(value->serial == audit->callbacks && value->owner < 2 && value->capacity == value->rows);
    if (value->fixed_count) CHECK(!value->fixed);
    for (size_t i = 0; i < value->rows; ++i) {
        TailRow *row = &tail_rows(value)[i];
        CHECK(row->marker == UINT64_C(0x13579bdf2468ace0) && row->gap == i);
        if (value->tail_count) CHECK(!row->first);
        if (value->tail_count > 1) CHECK(!row->second);
    }
    if (audit->shared && !value->serial)
        CHECK(xr_signed_rc_read(&audit->shared->references) == 1 && audit->shared->flags == payload_flags);
    if (header == audit->shared) audit->shared = NULL;
    size_t bytes = sizeof(*provider), blocks = 1;
    for (size_t i = 0; i < 2; ++i) if (audit->owners[i]) {
        XrtBillingStats stats = xrt_billing_owner_stats(audit->owners[i]);
        CHECK(!stats.fail_after && stats.allocations == audit->allocations[i]);
        CHECK(stats.bytes == audit->metadata[i].bytes + audit->bytes[i] &&
            stats.blocks == audit->metadata[i].blocks + audit->blocks[i]);
        bytes += stats.bytes; blocks += stats.blocks;
    }
    CHECK(atomic_load(&audit->provider.bytes) == bytes && atomic_load(&audit->provider.blocks) == blocks &&
        atomic_load(&audit->provider.allocation_calls) == audit->provider_allocations);
    CHECK(audit->bytes[value->owner] >= value->charge && audit->blocks[value->owner] > 0);
    audit->bytes[value->owner] -= value->charge; --audit->blocks[value->owner];
    ++audit->callbacks;
}
static XrtRuntimeTypeSpec tail_spec(Provider *provider, size_t fixed_count, size_t tail_count) {
    static const size_t fixed = offsetof(TailPayload, fixed);
    static const size_t fields[] = {offsetof(TailRow, first), offsetof(TailRow, second)};
    CHECK(fixed_count <= 1 && tail_count <= 2);
    return (XrtRuntimeTypeSpec){.fixed_size=sizeof(TailPayload), .alignment=alignof(TailPayload),
        .capacity_offset=offsetof(TailPayload, capacity), .stride=sizeof(TailRow),
        .child_offsets=&fixed, .child_count=fixed_count, .drop_payload=tail_callback,
        .code={provider, provider_retain, provider_drop}, .tail_child_offsets=fields, .tail_child_count=tail_count};
}
static void tail_prepare(XrtManagedOps *ops, TailInit init, XrtManagedPending *pending) {
    size_t bytes = sizeof(TailPayload) + init.rows * sizeof(TailRow);
    OK(xrt_managed_prepare(ops, bytes, pending));
    TailPayload *value = (TailPayload *)pending->value;
    CHECK(value->capacity == init.rows);
    if (init.fixed_count) CHECK(!value->fixed);
    value->header.flags = payload_flags;
    value->serial = init.serial; value->rows = init.rows; value->charge = bytes;
    value->owner = init.owner; value->fixed_count = init.fixed_count; value->tail_count = init.tail_count;
    for (size_t i = 0; i < init.rows; ++i) {
        TailRow *row = &tail_rows(value)[i];
        if (init.tail_count) CHECK(!row->first);
        if (init.tail_count > 1) CHECK(!row->second);
        row->marker = UINT64_C(0x13579bdf2468ace0); row->gap = i;
    }
}
static XrtManagedHeader *tail_new(XrtManagedOps *ops, TailInit init) {
    XrtManagedPending pending = {0};
    tail_prepare(ops, init, &pending);
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_commit(&pending, &value));
    return value;
}
static void tail_begin(TailAudit *audit, size_t count) {
    size_t blocks = 0;
    for (size_t i = 0; i < 2; ++i) if (audit->owners[i]) {
        XrtBillingStats stats = xrt_billing_owner_stats(audit->owners[i]);
        audit->bytes[i] = stats.bytes - audit->metadata[i].bytes;
        audit->blocks[i] = stats.blocks - audit->metadata[i].blocks;
        audit->allocations[i] = stats.allocations;
        CHECK(stats.allocations == audit->metadata[i].allocations + audit->blocks[i]);
        blocks += audit->blocks[i];
        xrt_billing_owner_fail_after(audit->owners[i], 0);
    }
    CHECK(blocks == count);
    audit->provider_allocations = atomic_load(&audit->provider.allocation_calls);
    atomic_store(&audit->provider.fail_after, 0);
}
static void tail_finished(TailAudit *audit, size_t count) {
    CHECK(audit->callbacks == count && !audit->shared && !audit->bytes[0] && !audit->bytes[1] &&
        !audit->blocks[0] && !audit->blocks[1]);
    CHECK(atomic_load(&audit->provider.allocation_calls) == audit->provider_allocations);
}

static void repeated_tail_dag(void) {
    TailAudit audit = {0};
    Provider *provider = provider_new(&audit.provider);
    XrtManagedAllocator allocator = allocator_for(provider);
    for (size_t i = 0; i < 2; ++i) OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &audit.owners[i]));
    XrtRuntimeTypePlan *plain = NULL, *mixed = NULL;
    XrtManagedOps *ops[2][2] = {{0}};
    XrtRuntimeTypeSpec spec = tail_spec(provider, 0, 1);
    OK(xrt_runtime_type_plan_new(audit.owners[0], &spec, &plain));
    size_t fixed = offsetof(TailPayload, fixed);
    size_t fields[] = {offsetof(TailRow, first), offsetof(TailRow, second)};
    spec = tail_spec(provider, 1, 2);
    spec.child_offsets = &fixed; spec.tail_child_offsets = fields;
    XrtBillingStats before = xrt_billing_owner_stats(audit.owners[1]);
    OK(xrt_runtime_type_plan_new(audit.owners[1], &spec, &mixed));
    XrtBillingStats with_fields = xrt_billing_owner_stats(audit.owners[1]);
    XrtRuntimeTypeSpec empty_spec = tail_spec(provider, 0, 0);
    XrtRuntimeTypePlan *empty = NULL;
    OK(xrt_runtime_type_plan_new(audit.owners[1], &empty_spec, &empty));
    XrtBillingStats with_empty = xrt_billing_owner_stats(audit.owners[1]);
    CHECK(with_fields.bytes - before.bytes == with_empty.bytes - with_fields.bytes + 3 * sizeof(size_t));
    xrt_runtime_type_plan_drop(empty);
    CHECK(xrt_billing_owner_stats(audit.owners[1]).bytes == with_fields.bytes);
    fixed = SIZE_MAX; fields[0] = SIZE_MAX; fields[1] = SIZE_MAX;
    for (size_t i = 0; i < 2; ++i) {
        OK(xrt_managed_ops_bind(audit.owners[i], plain, &ops[i][0]));
        OK(xrt_managed_ops_bind(audit.owners[i], mixed, &ops[i][1]));
        audit.metadata[i] = xrt_billing_owner_stats(audit.owners[i]);
    }
    XrtManagedHeader *shared = tail_new(ops[1][0], (TailInit){2, 2, 1, 0, 1});
    CHECK(xrt_managed_retain(shared) && xr_signed_rc_read(&shared->references) == 2);
    audit.shared = shared;
    XrtManagedHeader *left = tail_new(ops[0][0], (TailInit){0, 1, 0, 0, 1});
    tail_rows((TailPayload *)left)[0].first = shared;
    XrtManagedHeader *leaf = tail_new(ops[0][0], (TailInit){1, 0, 0, 0, 1});
    XrtManagedHeader *right = tail_new(ops[1][1], (TailInit){3, 3, 1, 1, 2});
    ((TailPayload *)right)->fixed = leaf;
    tail_rows((TailPayload *)right)[0].second = shared;
    leaf = NULL; shared = NULL;
    XrtManagedHeader *root = tail_new(ops[0][1], (TailInit){4, 2, 0, 1, 2});
    ((TailPayload *)root)->fixed = left;
    tail_rows((TailPayload *)root)[1].second = right;
    left = NULL; right = NULL;
    tail_begin(&audit, 5);
    xrt_managed_drop(root);
    tail_finished(&audit, 5);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(xrt_billing_owner_stats(audit.owners[i]).bytes == audit.metadata[i].bytes);
        xrt_managed_ops_drop(ops[i][0]); xrt_managed_ops_drop(ops[i][1]);
    }
    xrt_runtime_type_plan_drop(plain); xrt_runtime_type_plan_drop(mixed);
    for (size_t i = 0; i < 2; ++i) xrt_billing_owner_drop(audit.owners[i]);
    provider_drop(provider); balanced(&audit.provider);
    puts("repeated tail rows, mixed slots and cross-owner DAG passed");
}

typedef struct TaggedChild {
    uint8_t tag;
    union {
        uintptr_t bits;
        XrtManagedHeader *owner;
    } payload;
} TaggedChild;
typedef struct TaggedTail {
    XrtManagedHeader header;
    size_t capacity;
} TaggedTail;
_Static_assert(sizeof(TaggedTail) % _Alignof(TaggedChild) == 0,
    "the fixed test prefix aligns its first tagged row");
static bool conditional_child(const XrtManagedHeader *value, size_t offset) {
    const unsigned char *bytes = (const unsigned char *)value;
    return bytes[offset - offsetof(TaggedChild, payload)] == 1;
}
static void deep_tagged_tail_retirement(void) {
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &billing));
    const size_t child = offsetof(TaggedChild, payload);
    const XrtRuntimeTypeSpec spec = {
        .fixed_size=sizeof(TaggedTail), .alignment=_Alignof(TaggedTail),
        .capacity_offset=offsetof(TaggedTail, capacity), .stride=sizeof(TaggedChild),
        .tail_child_offsets=&child, .tail_child_count=1
    };
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new_tagged(billing, &spec, conditional_child, &plan));
    OK(xrt_managed_ops_bind(billing, plan, &ops));
    const XrtBillingStats metadata = xrt_billing_owner_stats(billing);

    XrtManagedHeader *head = NULL;
    for (size_t i = 0; i < 100000; ++i) {
        XrtManagedPending pending = {0};
        OK(xrt_managed_prepare(ops, spec.fixed_size + 3 * spec.stride, &pending));
        TaggedTail *tail = (TaggedTail *)pending.value;
        TaggedChild *rows = (TaggedChild *)(tail + 1);
        rows[0].payload.bits = UINTPTR_MAX;
        rows[1].tag = 1;
        rows[1].payload.owner = head;
        rows[2].payload.bits = 1;
        head = NULL;
        OK(xrt_managed_commit(&pending, &head));
    }
    CHECK(!xrt_managed_layout_matches(head, &spec));
    OK(xrt_managed_publish(billing, head));
    OK(xrt_managed_thaw(&head));
    const TaggedTail *tail = (const TaggedTail *)head;
    const TaggedChild *rows = (const TaggedChild *)(tail + 1);
    CHECK(rows[0].payload.bits == UINTPTR_MAX && rows[2].payload.bits == 1);

    xrt_billing_owner_fail_after(billing, 0);
    xrt_managed_drop(head);
    CHECK(xrt_billing_owner_stats(billing).bytes == metadata.bytes);
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(billing);
    provider_drop(provider);
    balanced(&audit);
}

static void deep_tail_retirement(bool abort_pending) {
    const size_t count = 100000;
    TailAudit audit = {0};
    Provider *provider = provider_new(&audit.provider);
    XrtManagedAllocator allocator = allocator_for(provider);
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &audit.owners[0]));
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    XrtRuntimeTypeSpec spec = tail_spec(provider, 0, 1);
    OK(xrt_runtime_type_plan_new(audit.owners[0], &spec, &plan));
    OK(xrt_managed_ops_bind(audit.owners[0], plan, &ops));
    audit.metadata[0] = xrt_billing_owner_stats(audit.owners[0]);
    XrtManagedHeader *head = NULL;
    size_t bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        XrtManagedPending pending = {0};
        tail_prepare(ops, (TailInit){i, 1 + i % 2, 0, 0, 1}, &pending);
        bytes += pending.allocation_bytes;
        tail_rows((TailPayload *)pending.value)[0].first = head;
        head = NULL;
        OK(xrt_managed_commit(&pending, &head));
    }
    size_t actual = 0;
    for (TailPayload *node = (TailPayload *)head; node; node = (TailPayload *)tail_rows(node)[0].first) {
        CHECK(++actual <= count && node->serial == count - actual &&
            xr_signed_rc_read(&node->header.references) == 1);
        if (node->rows > 1) CHECK(!tail_rows(node)[1].first);
    }
    CHECK(actual == count && xrt_billing_owner_stats(audit.owners[0]).bytes == audit.metadata[0].bytes + bytes);
    XrtManagedPending pending = {0};
    if (abort_pending) {
        tail_prepare(ops, (TailInit){count, 4, 0, 0, 1}, &pending);
        tail_rows((TailPayload *)pending.value)[3].first = head;
        head = NULL;
        ((TailPayload *)pending.value)->capacity = SIZE_MAX;
    }
    tail_begin(&audit, count + (abort_pending ? 1 : 0));
    xrt_managed_ops_drop(ops); xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(audit.owners[0]); provider_drop(provider);
    CHECK(!atomic_load(&audit.provider.finalized));
    if (abort_pending) {
        xrt_managed_abort(&pending);
        CHECK(!pending.value && !pending.allocation_bytes);
    } else xrt_managed_drop(head);
    tail_finished(&audit, count + (abort_pending ? 1 : 0));
    balanced(&audit.provider);
    puts(abort_pending ? "corrupt-capacity pending abort with deep owned tail passed" :
        "100000 repeated-tail nodes retired on the default stack");
}

static void tail_admission_and_oom(void) {
    TailAudit audit = {0};
    Provider *provider = provider_new(&audit.provider);
    XrtManagedAllocator allocator = allocator_for(provider);
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &audit.owners[0]));
    XrtRuntimeTypeSpec good = tail_spec(provider, 1, 2);
    XrtRuntimeTypePlan *plan = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(audit.owners[0]);
    atomic_store(&audit.provider.fail_after, 0);
    CHECK(xrt_runtime_type_plan_new(audit.owners[0], &good, &plan) == XRT_MANAGED_OOM && !plan);
    CHECK(xrt_billing_owner_stats(audit.owners[0]).bytes == baseline.bytes &&
        xrt_billing_owner_stats(audit.owners[0]).allocations == baseline.allocations);
    atomic_store(&audit.provider.fail_after, SIZE_MAX);
    OK(xrt_runtime_type_plan_new(audit.owners[0], &good, &plan));
    XrtManagedOps *ops = NULL;
    OK(xrt_managed_ops_bind(audit.owners[0], plan, &ops));
    baseline = xrt_billing_owner_stats(audit.owners[0]);
    XrtManagedPending pending = {0};
    atomic_store(&audit.provider.fail_after, 0);
    CHECK(xrt_managed_prepare(ops, sizeof(TailPayload) + 4 * sizeof(TailRow), &pending) == XRT_MANAGED_OOM && !pending.value);
    CHECK(xrt_billing_owner_stats(audit.owners[0]).bytes == baseline.bytes &&
        xrt_billing_owner_stats(audit.owners[0]).blocks == baseline.blocks &&
        xrt_billing_owner_stats(audit.owners[0]).allocations == baseline.allocations);
    atomic_store(&audit.provider.fail_after, SIZE_MAX);
    audit.metadata[0] = baseline;
    XrtManagedHeader *child = tail_new(ops, (TailInit){0, 0, 0, 1, 2});
    tail_prepare(ops, (TailInit){1, 4, 0, 1, 2}, &pending);
    tail_rows((TailPayload *)pending.value)[3].second = child;
    child = NULL;
    ((TailPayload *)pending.value)->capacity = 0;
    tail_begin(&audit, 2);
    xrt_managed_abort(&pending);
    tail_finished(&audit, 2);
    CHECK(xrt_billing_owner_stats(audit.owners[0]).bytes == baseline.bytes);
    xrt_managed_ops_drop(ops); xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(audit.owners[0]); provider_drop(provider);
    balanced(&audit.provider);
    puts("owned-tail admission, provider OOM and partial abort passed");
}

/* An explicit alignment above the fundamental one is honoured by over-allocating
 * a block and remembering the provider pointer in front of the returned address.
 * Billing still counts the requested bytes, so the slack never changes a limit
 * decision, and the release path mirrors the reservation exactly. */
static void explicit_alignment_retirement(void) {
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &owner));
    XrtRuntimeTypeSpec spec = {.fixed_size = 128, .alignment = 128, .capacity_offset = SIZE_MAX};
    XrtRuntimeTypePlan *plan = NULL;
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    XrtManagedOps *ops = NULL;
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    XrtBillingStats baseline = xrt_billing_owner_stats(owner);
    XrtManagedPending pending = {0};
    OK(xrt_managed_prepare(ops, 128, &pending));
    CHECK(((uintptr_t)pending.value % 128) == 0);
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_commit(&pending, &value));
    CHECK(((uintptr_t)value % 128) == 0);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes + 128 &&
        xrt_billing_owner_stats(owner).blocks == baseline.blocks + 1);
    xrt_managed_drop(value);
    CHECK(xrt_billing_owner_stats(owner).bytes == baseline.bytes &&
        xrt_billing_owner_stats(owner).blocks == baseline.blocks);
    /* A fundamental alignment keeps the plain allocation path and its billing. */
    XrtRuntimeTypeSpec plain = {.fixed_size = 64, .alignment = 8, .capacity_offset = SIZE_MAX};
    XrtRuntimeTypePlan *plain_plan = NULL;
    OK(xrt_runtime_type_plan_new(owner, &plain, &plain_plan));
    XrtManagedOps *plain_ops = NULL;
    OK(xrt_managed_ops_bind(owner, plain_plan, &plain_ops));
    XrtManagedPending plain_pending = {0};
    OK(xrt_managed_prepare(plain_ops, 64, &plain_pending));
    XrtManagedHeader *plain_value = NULL;
    OK(xrt_managed_commit(&plain_pending, &plain_value));
    xrt_managed_drop(plain_value);
    xrt_managed_ops_drop(plain_ops);
    xrt_runtime_type_plan_drop(plain_plan);
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner);
    puts("explicit alignment allocation passed");
}

static void signed_count_publication(void) {
    _Atomic(int32_t) count;
    xr_signed_rc_initialize(&count);
    CHECK(xr_signed_rc_retain(&count));
    CHECK(xr_signed_rc_promote(&count) && xr_signed_rc_read(&count) == -2);
    CHECK(xr_signed_rc_promote(&count) && xr_signed_rc_read(&count) == -2);
    CHECK(xr_signed_rc_release(&count) == XR_SIGNED_RC_ALIVE);
    CHECK(xr_signed_rc_unique(&count) && xr_signed_rc_read(&count) == 1);
    CHECK(xr_signed_rc_release(&count) == XR_SIGNED_RC_LAST);
    CHECK(!xr_signed_rc_promote(&count) && xr_signed_rc_read(&count) == 0);
    xr_signed_rc_make_immortal(&count);
    CHECK(xr_signed_rc_promote(&count) && xr_signed_rc_immortal(&count));
    CHECK(xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_retain(&count) && xr_signed_rc_immortal(&count));
    CHECK(xr_signed_rc_release(&count) == XR_SIGNED_RC_ALIVE && !xr_signed_rc_unique(&count));
    CHECK(xr_signed_rc_read(&count) == XR_SIGNED_RC_IMMORTAL);
    atomic_store(&count, INT32_MAX);
    CHECK(!xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_read(&count) == INT32_MAX);
    atomic_store(&count, 1);
    CHECK(xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_read(&count) == -2);
    CHECK(xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_read(&count) == -3);
    atomic_store(&count, 1 - INT32_MAX);
    CHECK(xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_read(&count) == -INT32_MAX);
    CHECK(!xr_signed_rc_retain_published_leaf(&count) && xr_signed_rc_read(&count) == -INT32_MAX);
}

static void managed_graph_publication(void) {
    enum { NODE_COUNT = 40 };
    typedef struct GraphNode {
        XrtManagedHeader header;
        XrtManagedHeader *next, *alias;
    } GraphNode;
    const size_t fields[] = {offsetof(GraphNode, next), offsetof(GraphNode, alias)};
    const XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(GraphNode),.alignment=alignof(GraphNode),
        .capacity_offset=SIZE_MAX,.child_offsets=fields,.child_count=2};
    XrtBillingOwner *billing = NULL;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_billing_owner_new(NULL,SIZE_MAX,&billing));
    XrtBillingStats empty = xrt_billing_owner_stats(billing);
    OK(xrt_runtime_type_plan_new(billing,&spec,&plan));
    OK(xrt_managed_ops_bind(billing,plan,&ops));
    GraphNode *nodes[NODE_COUNT];
    for (size_t index = 0; index < NODE_COUNT; ++index) {
        XrtManagedPending pending = {0};
        XrtManagedHeader *value = NULL;
        OK(xrt_managed_prepare(ops,sizeof(GraphNode),&pending));
        OK(xrt_managed_commit(&pending,&value));
        nodes[index] = (GraphNode *)value;
        if (index) nodes[index - 1]->next = value;
    }
    GraphNode *root = nodes[0], *last = nodes[NODE_COUNT - 1];
    CHECK(xrt_managed_retain(&root->header) && xrt_managed_retain(&last->header));
    last->next = &root->header;
    root->alias = &last->header;
    XrtBillingStats before = xrt_billing_owner_stats(billing);

    xrt_billing_owner_fail_after(billing,1);
    CHECK(xrt_managed_publish(billing,&root->header) == XRT_MANAGED_OOM);
    for (size_t index = 0; index < NODE_COUNT; ++index)
        CHECK(xr_signed_rc_read(&nodes[index]->header.references) ==
            (nodes[index] == root || nodes[index] == last ? 2 : 1));
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);

    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    OK(xrt_managed_publish(billing,&root->header));
    xrt_billing_owner_fail_after(billing,0);
    OK(xrt_managed_publish(billing,&root->header));
    for (size_t index = 0; index < NODE_COUNT; ++index)
        CHECK(xr_signed_rc_read(&nodes[index]->header.references) ==
            (nodes[index] == root || nodes[index] == last ? -2 : -1));

    last->next = NULL;
    xrt_managed_drop(&root->header);
    xrt_managed_drop(&root->header);
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.bytes == empty.bytes && retired.blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
}

static void check_live_values(const XrtBillingOwner *owner, size_t bytes, size_t objects) {
    XrtManagedLiveValues live = {0};
    CHECK(xrt_billing_live_values(owner, &live));
    CHECK(live.bytes == bytes && live.objects == objects);
}

static void published_value_counts(void) {
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &owner));
    xrt_billing_track_live_values(owner);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(owner, &root));
    void *metadata = NULL;
    OK(xrt_managed_metadata_allocate(owner, 91, &metadata));
    check_live_values(owner, 0, 0);

    XrtRuntimeTypeSpec leaf = payload_spec(NULL, NULL, 0);
    XrtRuntimeTypePlan *leaf_plan = NULL;
    XrtManagedOps *leaf_ops = NULL;
    OK(xrt_runtime_type_plan_new_value(owner, &leaf, SIZE_MAX, &leaf_plan));
    OK(xrt_managed_ops_bind(owner, leaf_plan, &leaf_ops));
    size_t original = sizeof(Payload) + 16, expanded = sizeof(Payload) + 128;
    XrtManagedPending pending = {0};
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_prepare(leaf_ops, original, &pending));
    check_live_values(owner, 0, 0);
    OK(xrt_managed_commit(&pending, &value));
    check_live_values(owner, original, 1);
    XrtManagedHeader *grown = NULL;
    xrt_billing_owner_fail_after(owner, 0);
    CHECK(xrt_managed_grow_unique_scalar_tail(&value, leaf_ops, expanded, &grown) == XRT_MANAGED_OOM);
    CHECK(!grown);
    check_live_values(owner, original, 1);
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    OK(xrt_managed_grow_unique_scalar_tail(&value, leaf_ops, expanded, &grown));
    CHECK(value == grown && grown);
    check_live_values(owner, expanded, 1);

    size_t child_offset = offsetof(Payload, child);
    XrtRuntimeTypeSpec parent = payload_spec(NULL, &child_offset, 1);
    XrtRuntimeTypePlan *parent_plan = NULL;
    XrtManagedOps *parent_ops = NULL;
    OK(xrt_runtime_type_plan_new(owner, &parent, &parent_plan));
    OK(xrt_managed_ops_bind(owner, parent_plan, &parent_ops));
    OK(xrt_managed_prepare(parent_ops, sizeof(Payload), &pending));
    ((Payload *)pending.value)->child = value;
    value = NULL;
    check_live_values(owner, expanded, 1);
    xrt_managed_abort(&pending);
    check_live_values(owner, 0, 0);
    xrt_managed_ops_drop(parent_ops);
    xrt_runtime_type_plan_drop(parent_plan);

    OK(xrt_managed_prepare(leaf_ops, original, &pending));
    OK(xrt_managed_commit(&pending, &value));
    XrtManagedImmortal marking = {.marked={.billing=owner},.shared={.billing=owner}};
    OK(xrt_managed_immortal_add(&marking, value));
    XrtManagedHeader *literals[1] = {NULL};
    OK(xrt_managed_immortal_commit(&marking, literals));
    CHECK(literals[0] == value && xr_signed_rc_immortal(&value->references));
    check_live_values(owner, original, 1);
    OK(xrt_managed_thaw(&value));
    CHECK(value != literals[0]);
    check_live_values(owner, 2 * original, 2);
    xrt_managed_immortal_release(literals, 1);
    check_live_values(owner, original, 1);
    xrt_managed_drop(value);
    check_live_values(owner, 0, 0);

    value = NULL;
    OK(xrt_managed_prepare(leaf_ops, original, &pending));
    xrt_managed_mark_literal_pending(pending.value);
    OK(xrt_managed_commit(&pending, &value));
    check_live_values(owner, 0, 0);
    marking = (XrtManagedImmortal){.marked={.billing=owner},.shared={.billing=owner}};
    OK(xrt_managed_immortal_add(&marking, value));
    OK(xrt_managed_immortal_commit(&marking, literals));
    OK(xrt_managed_thaw(&value));
    CHECK(value != literals[0]);
    check_live_values(owner, original, 1);
    xrt_managed_immortal_release(literals, 1);
    check_live_values(owner, original, 1);
    xrt_managed_drop(value);
    check_live_values(owner, 0, 0);

    xrt_managed_ops_drop(leaf_ops);
    xrt_runtime_type_plan_drop(leaf_plan);
    xrt_managed_metadata_free(owner, metadata, 91);
    OK(xrt_managed_frame_unwind(root, NULL));
    xrt_managed_drop((XrtManagedHeader *)root);
    xrt_billing_owner_drop(owner);
}

static void escaped_value_counts(void) {
    XrtBillingOwner *owner = NULL, *receiver = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &owner));
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &receiver));
    xrt_billing_track_live_values(owner);
    xrt_billing_track_live_values(receiver);

    XrtRuntimeTypeSpec leaf = payload_spec(NULL, NULL, 0);
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new_value(owner, &leaf, SIZE_MAX, &plan));
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    size_t extent = sizeof(Payload) + 16;
    XrtManagedPending pending = {0};
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_prepare(ops, extent, &pending));
    OK(xrt_managed_commit(&pending, &value));
    check_live_values(owner, extent, 1);
    check_live_values(receiver, 0, 0);

    /* The value keeps its owner, and so its counters, after the execution. */
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner);
    CHECK(xrt_managed_retain(value));
    check_live_values(value->ops->billing, extent, 1);
    xrt_managed_drop(value);
    xrt_managed_drop(value);
    check_live_values(receiver, 0, 0);
    xrt_billing_owner_drop(receiver);
}


typedef struct WeakBox { XrtManagedHeader header; XrtManagedHeader *target; } WeakBox;
typedef struct WeakWorld {
    XrtBillingOwner *owner;
    XrtRuntimeTypePlan *target_plan, *box_plan;
    XrtManagedOps *target_ops, *box_ops;
    XrtBillingStats empty;
    _Atomic(unsigned) contents;
} WeakWorld;
static void weak_target_contents(XrtManagedHeader *value, void *context) {
    (void)value;
    atomic_fetch_add(&((WeakWorld *)context)->contents, 1);
}
static bool weak_world_retain(void *context) { return context != NULL; }
static void weak_world_drop(void *context) { (void)context; }
static void weak_box_contents(XrtManagedHeader *value, void *context) {
    (void)context;
    xrt_managed_weak_drop(((WeakBox *)value)->target);
}
static void weak_world_new(WeakWorld *world) {
    memset(world, 0, sizeof(*world));
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &world->owner));
    xrt_billing_track_live_values(world->owner);
    world->empty = xrt_billing_owner_stats(world->owner);
    XrtRuntimeTypeSpec target = payload_spec(NULL, NULL, 0);
    target.drop_payload = weak_target_contents;
    target.code = (XrtManagedLease){world, weak_world_retain, weak_world_drop};
    OK(xrt_runtime_type_plan_new_handle(world->owner, &target, &world->target_plan));
    OK(xrt_managed_ops_bind(world->owner, world->target_plan, &world->target_ops));
    const XrtRuntimeTypeSpec box = {.fixed_size=sizeof(WeakBox), .alignment=alignof(WeakBox),
        .capacity_offset=SIZE_MAX, .drop_payload=weak_box_contents};
    OK(xrt_runtime_type_plan_new_weak(world->owner, &box, offsetof(WeakBox, target), &world->box_plan));
    OK(xrt_managed_ops_bind(world->owner, world->box_plan, &world->box_ops));
}
static void weak_world_end(WeakWorld *world) {
    check_live_values(world->owner, 0, 0);
    xrt_managed_ops_drop(world->box_ops);
    xrt_runtime_type_plan_drop(world->box_plan);
    xrt_managed_ops_drop(world->target_ops);
    xrt_runtime_type_plan_drop(world->target_plan);
    const XrtBillingStats stats = xrt_billing_owner_stats(world->owner);
    CHECK(stats.bytes == world->empty.bytes && stats.blocks == world->empty.blocks);
    xrt_billing_owner_drop(world->owner);
}
static XrtManagedHeader *weak_target_new(WeakWorld *world) {
    XrtManagedPending pending = {0};
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_prepare(world->target_ops, sizeof(Payload) + 16, &pending));
    OK(xrt_managed_commit(&pending, &value));
    return value;
}
static XrtManagedHeader *weak_box_new(WeakWorld *world, XrtManagedHeader *target) {
    XrtManagedPending pending = {0};
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_prepare(world->box_ops, sizeof(WeakBox), &pending));
    CHECK(xrt_managed_weak_retain(target));
    ((WeakBox *)pending.value)->target = target;
    OK(xrt_managed_commit(&pending, &value));
    return value;
}
static bool weak_alive(XrtManagedHeader *target) {
    bool alive = false;
    OK(xrt_managed_weak_upgrade(target, &alive));
    return alive;
}

/* The last owner drops the contents, the last weak reference the block. */
static void weak_reference_lifetime(void) {
    WeakWorld world;
    weak_world_new(&world);
    XrtManagedHeader *target = weak_target_new(&world);
    XrtManagedHeader *first = weak_box_new(&world, target), *second = weak_box_new(&world, target);
    CHECK(xr_signed_rc_read(&target->references) == 1);
    CHECK(weak_alive(target) && xr_signed_rc_read(&target->references) == 2);
    xrt_managed_drop(target);
    CHECK(!atomic_load(&world.contents));
    const XrtBillingStats held = xrt_billing_owner_stats(world.owner);
    xrt_managed_drop(target);
    CHECK(atomic_load(&world.contents) == 1 && xrt_billing_owner_stats(world.owner).bytes == held.bytes);
    check_live_values(world.owner, 2 * sizeof(WeakBox), 2);
    CHECK(!weak_alive(target) && !xr_signed_rc_read(&target->references));
    xrt_managed_drop(first);
    CHECK(!weak_alive(target));
    xrt_managed_drop(second);

    /* Without an owner left behind, the object ends as if it had no reference. */
    target = weak_target_new(&world);
    first = weak_box_new(&world, target);
    xrt_managed_drop(first);
    xrt_managed_drop(target);
    CHECK(atomic_load(&world.contents) == 2);
    weak_world_end(&world);
}

/* A task that receives a weak reference can become an owner of the object. */
static void weak_reference_publication(void) {
    WeakWorld world;
    weak_world_new(&world);
    XrtManagedHeader *target = weak_target_new(&world), *box = weak_box_new(&world, target);
    OK(xrt_managed_publish(world.owner, box));
    CHECK(xr_signed_rc_read(&target->references) == -1 && xr_signed_rc_read(&box->references) == -1);
    xrt_managed_drop(target);
    CHECK(atomic_load(&world.contents) == 1 && !weak_alive(target));
    OK(xrt_managed_publish(world.owner, box));
    xrt_managed_drop(box);

    target = weak_target_new(&world);
    box = weak_box_new(&world, target);
    xrt_managed_drop(target);
    OK(xrt_managed_publish(world.owner, box));
    CHECK(!xr_signed_rc_read(&target->references) && !weak_alive(target));
    xrt_managed_drop(box);
    CHECK(atomic_load(&world.contents) == 2);
    weak_world_end(&world);
}

typedef struct WeakRace { XrtManagedHeader *box; _Atomic(unsigned) *started; } WeakRace;
static void *weak_race_worker(void *opaque) {
    WeakRace *race = opaque;
    XrtManagedHeader *target = ((WeakBox *)race->box)->target;
    atomic_fetch_add(race->started, 1);
    while (weak_alive(target)) {
        /* An owner finds the contents, whatever the other threads drop. */
        CHECK(((Payload *)target)->capacity == 16);
        xrt_managed_drop(target);
    }
    CHECK(!weak_alive(target));
    xrt_managed_drop(race->box);
    return NULL;
}
/* The last owner leaves while other threads ask for the object, and the last
 * weak reference leaves while it does. */
static void concurrent_weak_references(void) {
    enum { ROUNDS = 200, WORKERS = 3 };
    WeakWorld world;
    weak_world_new(&world);
    for (unsigned round = 0; round < ROUNDS; ++round) {
        XrtManagedHeader *target = weak_target_new(&world);
        _Atomic(unsigned) started = 0;
        WeakRace races[WORKERS];
        xr_thread_t threads[WORKERS];
        for (unsigned i = 0; i < WORKERS; ++i) {
            races[i] = (WeakRace){weak_box_new(&world, target), &started};
            OK(xrt_managed_publish(world.owner, races[i].box));
        }
        for (unsigned i = 0; i < WORKERS; ++i) CHECK(xr_thread_create(&threads[i], weak_race_worker, &races[i]));
        while (atomic_load(&started) < round % (WORKERS + 1)) {}
        xrt_managed_drop(target);
        for (unsigned i = 0; i < WORKERS; ++i) CHECK(xr_thread_join(threads[i], NULL) == 0);
        CHECK(atomic_load(&world.contents) == round + 1);
    }
    weak_world_end(&world);
}

/* Two owners at fixed places and three that only the destructor finds. */
typedef struct HiddenNode {
    XrtManagedHeader header;
    XrtManagedHeader *first, *second, *hidden[3];
    size_t serial;
} HiddenNode;
enum { HIDDEN_ORDER = 400, HIDDEN_DEPTH = 100000 };
/* Every second node has a weak reference, which outlives its contents. */
static HiddenNode *hidden_weak[HIDDEN_DEPTH];
static size_t hidden_weak_count;
static size_t hidden_order[HIDDEN_ORDER], hidden_expected[HIDDEN_ORDER], hidden_callbacks, hidden_running;
static void hidden_callback(XrtManagedHeader *value, void *context) {
    (void)context;
    HiddenNode *node = (HiddenNode *)value;
    CHECK(xr_signed_rc_read(&value->references) == 0 && !node->first && !node->second);
    CHECK(value->flags == (node->serial % 2));
    CHECK(++hidden_running == 1);
    if (hidden_callbacks < HIDDEN_ORDER) hidden_order[hidden_callbacks] = node->serial;
    ++hidden_callbacks;
    for (size_t i = 0; i < 3; ++i) {
        XrtManagedHeader *owner = node->hidden[i];
        node->hidden[i] = NULL;
        xrt_managed_drop_within(value, owner);
    }
    --hidden_running;
}
static HiddenNode *hidden_node(XrtManagedOps *ops, size_t serial) {
    XrtManagedPending pending = {0};
    OK(xrt_managed_prepare(ops, sizeof(HiddenNode), &pending));
    ((HiddenNode *)pending.value)->serial = serial;
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_commit(&pending, &value));
    if (serial % 2) {
        CHECK(hidden_weak_count < HIDDEN_DEPTH && xrt_managed_weak_retain(value));
        hidden_weak[hidden_weak_count++] = (HiddenNode *)value;
    }
    return (HiddenNode *)value;
}
/* None of them has an owner left; then the blocks go. */
static void hidden_weak_end(void) {
    for (size_t i = 0; i < hidden_weak_count; ++i) {
        bool alive = true;
        OK(xrt_managed_weak_upgrade(&hidden_weak[i]->header, &alive));
        CHECK(!alive);
        xrt_managed_weak_drop(&hidden_weak[i]->header);
    }
    hidden_weak_count = 0;
}
/* Node N has up to five of the nodes 5N+1 to 5N+5; every third place is empty. */
static HiddenNode *hidden_tree(XrtManagedOps *ops, size_t serial) {
    HiddenNode *node = hidden_node(ops, serial);
    XrtManagedHeader **places[] = {&node->first, &node->second, &node->hidden[0], &node->hidden[1], &node->hidden[2]};
    for (size_t i = 0; i < 5; ++i) {
        size_t child = serial * 5 + i + 1;
        if (child < HIDDEN_ORDER && child % 3) *places[i] = &hidden_tree(ops, child)->header;
    }
    return node;
}
/* The fixed owners go before the destructor runs, the others behind it. */
static void hidden_expect(size_t serial, size_t *count) {
    for (size_t i = 0; i < 5; ++i) {
        size_t child = serial * 5 + i + 1;
        if (i == 2) hidden_expected[(*count)++] = serial;
        if (child < HIDDEN_ORDER && child % 3) hidden_expect(child, count);
    }
}
static void hidden_owner_retirement(void) {
    static const size_t fields[] = {offsetof(HiddenNode, first), offsetof(HiddenNode, second)};
    Audit audit = {0};
    Provider *provider = provider_new(&audit);
    XrtManagedAllocator allocator = allocator_for(provider);
    XrtBillingOwner *owner = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &owner));
    const XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(HiddenNode), .alignment=alignof(HiddenNode),
        .capacity_offset=SIZE_MAX, .child_offsets=fields, .child_count=2, .drop_payload=hidden_callback};
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new(owner, &spec, &plan));
    OK(xrt_managed_ops_bind(owner, plan, &ops));
    const XrtBillingStats empty = xrt_billing_owner_stats(owner);

    size_t expected = 0;
    hidden_expect(0, &expected);
    xrt_managed_drop(&hidden_tree(ops, 0)->header);
    CHECK(expected > 100 && hidden_callbacks == expected &&
        !memcmp(hidden_order, hidden_expected, expected * sizeof(*hidden_order)));
    hidden_weak_end();
    CHECK(xrt_billing_owner_stats(owner).bytes == empty.bytes);

    /* A chain through every place, and the same one below an aborted object. */
    for (size_t abort_pending = 0; abort_pending < 2; ++abort_pending) {
        XrtManagedHeader *head = NULL;
        for (size_t i = 0; i < HIDDEN_DEPTH; ++i) {
            HiddenNode *node = hidden_node(ops, i);
            XrtManagedHeader **places[] = {&node->first, &node->second, &node->hidden[0], &node->hidden[1],
                &node->hidden[2]};
            *places[i % 5] = head;
            head = &node->header;
        }
        hidden_callbacks = 0;
        if (abort_pending) {
            XrtManagedPending pending = {0};
            OK(xrt_managed_prepare(ops, sizeof(HiddenNode), &pending));
            ((HiddenNode *)pending.value)->hidden[1] = head;
            xrt_managed_abort(&pending);
        } else xrt_managed_drop(head);
        CHECK(hidden_callbacks == HIDDEN_DEPTH + abort_pending);
        hidden_weak_end();
        CHECK(xrt_billing_owner_stats(owner).bytes == empty.bytes);
    }
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner);
    provider_drop(provider);
    balanced(&audit);
    puts("owners that only a destructor finds passed");
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "deep-chain")) {
        deep_chain_retirement();
        return 0;
    }
    CHECK(argc == 1);
    published_value_counts();
    escaped_value_counts();
    signed_count_publication();
    managed_graph_publication();
    default_provider_retirement();
    dynamic_retirement();
    failure_atomicity();
    reentrant_binding();
    concurrent_final_free();
    weak_reference_lifetime();
    weak_reference_publication();
    concurrent_weak_references();
    deep_chain_retirement();
    sparse_dag_retirement();
    deep_branch_retirement(false);
    deep_branch_retirement(true);
    hidden_owner_retirement();
    repeated_tail_dag();
    tail_admission_and_oom();
    explicit_alignment_retirement();
    deep_tail_retirement(false);
    deep_tagged_tail_retirement();
    deep_tail_retirement(true);
    puts("managed kernel passed");
    return 0;
}
