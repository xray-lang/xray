"""Observe real generated Slice transfers without changing their ABI."""


def slice_observer():
    """What comes before the generated program, and the client that comes after it."""
    before = r'''#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_managed_root.h"
#include "xray_native_window.h"
#include "xray_native_values.h"
#include "xray_native_place.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"Slice observer line %d: %s\n",__LINE__,#c); abort(); } } while (0)
enum Fault {
    NO_FAULT, ROOT_ALLOCATE, FIRST_FRAME_ALLOCATE, LATE_FRAME_ALLOCATE, ARRAY_ALLOCATE,
    RETURN_RETAIN, EDGE_RETAIN, FAULT_COUNT
};
typedef struct Probe {
    enum Fault fault;
    XrtBillingOwner *billing;
    XrtManagedFrame *frames[16], *edge_frame;
    size_t depth, enters, leaves, layout_calls, retain_calls;
    size_t returns, injected, checked, payload_bytes;
    XrtManagedHeader *edge_header;
    int32_t edge_references;
    unsigned char payload_before[8192];
    bool edge_failed, returned, completed;
} Probe;
static Probe probe;
static bool fatal_probe;
static void checked(void) {
    REQUIRE(probe.injected == 1 && !probe.checked && !probe.returned && !probe.completed);
    ++probe.checked;
    if (fatal_probe) {
        printf("checked %u\n", (unsigned)probe.fault);
        REQUIRE(fflush(stdout)==0);
    }
}
static void same_storage(XrtBillingStats before) {
    XrtBillingStats after=xrt_billing_owner_stats(probe.billing);
    REQUIRE(after.bytes==before.bytes && after.blocks==before.blocks);
}
static void no_allocation(XrtBillingStats before) {
    same_storage(before);
    REQUIRE(xrt_billing_owner_stats(probe.billing).allocations==before.allocations);
}
static XrtManagedRoot *observed_root(uint32_t source) {
    if (probe.fault==ROOT_ALLOCATE && !probe.injected) {
        ++probe.injected; xrt_billing_owner_fail_after(probe.billing,0);
        XrtManagedRoot *empty=NULL;
        REQUIRE(xrt_native_managed_root_checked(&empty)==XRT_MANAGED_OOM && !empty);
        checked();
        xrt_billing_owner_fail_after(probe.billing,fatal_probe ? 0 : SIZE_MAX);
    }
    return xrt_native_managed_root(source);
}
static XrtManagedStatus observed_payload(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
    XrtManagedFrame **output, void **payload) {
    ++probe.layout_calls;
    bool fail=(probe.fault==FIRST_FRAME_ALLOCATE && probe.layout_calls==1) ||
        (probe.fault==LATE_FRAME_ALLOCATE && probe.layout_calls==3);
    XrtBillingStats before=xrt_billing_owner_stats(probe.billing);
    if (fail) { ++probe.injected; xrt_billing_owner_fail_after(probe.billing,0); }
    XrtManagedStatus status=xrt_managed_frame_enter_payload(root,spec,output,payload);
    if (fail) {
        xrt_billing_owner_fail_after(probe.billing,SIZE_MAX);
        REQUIRE(status==XRT_MANAGED_OOM && !*output && !*payload); same_storage(before); checked();
        if (!fatal_probe) status=xrt_managed_frame_enter_payload(root,spec,output,payload);
    }
    if (status==XRT_MANAGED_OK) {
        void *actual=NULL; size_t bytes=0;
        REQUIRE(*output && xrt_managed_frame_payload(*output,&actual,&bytes)==XRT_MANAGED_OK && actual==*payload);
        REQUIRE(probe.depth<sizeof(probe.frames)/sizeof(*probe.frames));
        probe.frames[probe.depth++]=*output; ++probe.enters;
    }
    return status;
}
static XrtManagedStatus observed_leave(XrtManagedRoot *root, XrtManagedFrame *frame) {
    REQUIRE(probe.depth && probe.frames[probe.depth-1]==frame);
    XrtManagedStatus status=xrt_managed_frame_leave(root,frame);
    if (status==XRT_MANAGED_OK) { --probe.depth; ++probe.leaves; }
    return status;
}
static XrtManagedStatus observed_locations(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
    XrtManagedFrameLocations *output) {
    ++probe.layout_calls;
    bool fail=(probe.fault==FIRST_FRAME_ALLOCATE && probe.layout_calls==1) ||
        (probe.fault==LATE_FRAME_ALLOCATE && probe.layout_calls==3);
    XrtBillingStats before=xrt_billing_owner_stats(probe.billing);
    if (fail) { ++probe.injected; xrt_billing_owner_fail_after(probe.billing,0); }
    XrtManagedStatus status=xrt_managed_frame_enter_locations(root,spec,output);
    if (fail) {
        xrt_billing_owner_fail_after(probe.billing,SIZE_MAX);
        REQUIRE(status==XRT_MANAGED_OOM && !output->frame && !output->payload &&
            !output->slots && !output->slot_count);
        same_storage(before); checked();
        if (!fatal_probe) status=xrt_managed_frame_enter_locations(root,spec,output);
    }
    if (status==XRT_MANAGED_OK) {
        void *actual=NULL; size_t bytes=0;
        REQUIRE(output->frame && xrt_managed_frame_payload(output->frame,&actual,&bytes)==XRT_MANAGED_OK && actual==output->payload);
        REQUIRE(probe.depth<sizeof(probe.frames)/sizeof(*probe.frames));
        probe.frames[probe.depth++]=output->frame; ++probe.enters;
    }
    return status;
}
static XrtManagedHeader *observed_array(const XrtArrayInput *input, uint32_t source) {
    if (probe.fault==ARRAY_ALLOCATE && !probe.injected) {
        /* Warm only real immutable type setup; the next actual Array backing
         * allocation fails, rather than an unrelated type-plan reservation. */
        const XrtBackingTypes *types=NULL;
        REQUIRE(xrt_native_values_backings(xrt_value_root_active(),&types)==XRT_MANAGED_OK && types);
        ++probe.injected; xrt_billing_owner_fail_after(probe.billing,0);
        XrtManagedHeader *empty=NULL;
        XrtBillingStats before=xrt_billing_owner_stats(probe.billing);
        REQUIRE(input->kind==XRT_BACKING_ARRAY_I64 || input->kind==XRT_BACKING_ARRAY_U8);
        XrtManagedStatus status=input->kind==XRT_BACKING_ARRAY_I64 ?
            xrt_array_backing_i64_create(types,input->values,input->count,input->count,&empty) :
            xrt_array_backing_u8_create(types,input->values,input->count,input->count,&empty);
        REQUIRE(status==XRT_MANAGED_OOM && !empty);
        same_storage(before); checked();
        xrt_billing_owner_fail_after(probe.billing,fatal_probe ? 0 : SIZE_MAX);
    }
    return xrt_native_array_create(input,source);
}
static XrtManagedStatus observed_replace(const XrtInlineValueHome *home,
    const XrtInlineValueSpec *spec, const void *source) {
    bool returning=probe.depth && home->frame!=probe.frames[probe.depth-1] &&
        spec->size==sizeof(XrtReadonlyWindowBundle);
    if (returning) ++probe.returns;
    if (returning && !probe.injected && probe.fault==RETURN_RETAIN) {
        /* Seed this actual caller landing through the existing transaction.
         * A distinct valid old window makes failed replacement observable. */
        const XrtReadonlyWindowBundle *incoming=source;
        REQUIRE(incoming && incoming->hold && incoming->value.count>1);
        XrtReadonlyWindowBundle old=*incoming; old.value.count=1;
        REQUIRE(xrt_inline_value_replace(home,spec,&old)==XRT_MANAGED_OK);
        XrtReadonlyWindowBundle saved; memcpy(&saved,home->value,sizeof(saved));
        XrtBillingStats before=xrt_billing_owner_stats(probe.billing);
        int32_t references=atomic_load(&incoming->hold->references);
        atomic_store(&incoming->hold->references,-INT32_MAX);
        XrtManagedStatus status=xrt_inline_value_replace(home,spec,source);
        atomic_store(&incoming->hold->references,references);
        REQUIRE(status==XRT_MANAGED_REFCOUNT);
        REQUIRE(!memcmp(&saved,home->value,sizeof(saved)));
        no_allocation(before); ++probe.injected; checked();
        if (fatal_probe) return status;
    }
    /* Landing/BIND transport is allocation-free. A real zero-allocation
     * budget must therefore preserve success, not manufacture an OOM. */
    XrtBillingStats before=xrt_billing_owner_stats(probe.billing);
    xrt_billing_owner_fail_after(probe.billing,0);
    XrtManagedStatus status=xrt_inline_value_replace(home,spec,source);
    xrt_billing_owner_fail_after(probe.billing,SIZE_MAX);
    no_allocation(before); return status;
}
static void edge_snapshot(XrtManagedHeader *header) {
    REQUIRE(probe.depth);
    probe.edge_frame=probe.frames[probe.depth-1];
    void *payload=NULL; size_t bytes=0;
    REQUIRE(xrt_managed_frame_payload(probe.edge_frame,&payload,&bytes)==XRT_MANAGED_OK);
    REQUIRE(bytes<=sizeof(probe.payload_before));
    memcpy(probe.payload_before,payload,bytes); probe.payload_bytes=bytes;
    probe.edge_header=header; probe.edge_references=atomic_load(&header->references);
}
/* A borrowed Slice edge retains each keeper into a local before it writes
 * any slot. When the second retain fails, the edge releases the first copy
 * and returns; the frame then still holds exactly what it held before. */
static void observed_release(XrtManagedHeader *header);
static bool observed_retain(XrtManagedHeader *header) {
    ++probe.retain_calls;
    if (probe.fault==EDGE_RETAIN && probe.retain_calls==1) edge_snapshot(header);
    if (probe.fault==EDGE_RETAIN && probe.retain_calls==2 && !probe.injected) {
        int32_t references=atomic_load(&header->references);
        atomic_store(&header->references,-INT32_MAX);
        bool retained=xrt_managed_retain(header);
        atomic_store(&header->references,references);
        REQUIRE(!retained); ++probe.injected; probe.edge_failed=true;
        if (fatal_probe) return false;
        /* The independent ownership run checks the same rollback and
         * restages the borrowed reference so all frames drain normally. */
        observed_release(probe.edge_header);
        REQUIRE(xrt_managed_retain(probe.edge_header));
    }
    return xrt_managed_retain(header);
}
static void observed_release(XrtManagedHeader *header) {
    xrt_managed_drop(header);
    if (probe.fault!=EDGE_RETAIN || !probe.edge_failed || probe.checked) return;
    void *payload=NULL; size_t bytes=0;
    REQUIRE(xrt_managed_frame_payload(probe.edge_frame,&payload,&bytes)==XRT_MANAGED_OK && bytes==probe.payload_bytes);
    REQUIRE(!memcmp(probe.payload_before,payload,bytes) &&
        atomic_load(&probe.edge_header->references)==probe.edge_references);
    checked();
}
#define xrt_native_managed_root observed_root
#define xrt_managed_frame_enter_payload(root,spec,out,payload) observed_payload((root),(spec),(out),(payload))
#define xrt_managed_frame_enter_locations(root,spec,out) observed_locations((root),(spec),(out))
#define xrt_managed_frame_leave observed_leave
#define xrt_native_array_create observed_array
#define xrt_inline_value_replace observed_replace
#define xrt_managed_retain observed_retain
#define xrt_managed_drop observed_release
'''
    client = r'''#undef xrt_native_managed_root
#undef xrt_managed_frame_enter_payload
#undef xrt_managed_frame_enter_locations
#undef xrt_managed_frame_leave
#undef xrt_native_array_create
#undef xrt_inline_value_replace
#undef xrt_managed_retain
#undef xrt_managed_drop
typedef struct Observation { XrtValueRoot values; } Observation;
static void observe(void *data) {
    (void)data;
    int64_t answer=0; xrl_invoke(&answer);
    REQUIRE(!probe.depth && probe.enters==probe.leaves);
    probe.returned=true;
    REQUIRE(!fatal_probe && xrt_exec_current()->status==XRT_STATUS_OK);
    REQUIRE(answer==68 && probe.returns && probe.retain_calls);
    probe.completed=true;
}
int main(int argc, char **argv) {
    REQUIRE(argc==1 || argc==2);
    fatal_probe=argc==2;
    (void)&observed_payload; (void)&observed_locations;
    XrtLocationOwner *locations=NULL;
    REQUIRE(xrt_locations_create(xrt_standalone_source_map.locations,xrt_standalone_source_map.count,&locations)==XRT_LOCATION_OK);
    XrtBillingOwner *control=NULL;
    REQUIRE(xrt_billing_owner_new(NULL,SIZE_MAX,&control)==XRT_MANAGED_OK);
    XrtBillingStats empty=xrt_billing_owner_stats(control);
    REQUIRE(empty.bytes && empty.blocks==1);
    for (enum Fault fault=NO_FAULT; fault<FAULT_COUNT; fault=(enum Fault)(fault+1)) {
        if (fatal_probe && (fault==NO_FAULT || (unsigned)fault!=strtoul(argv[1],NULL,10))) continue;
        memset(&probe,0,sizeof(probe)); probe.fault=fault;
        Observation observation={0}; XrtExecutionFailure failure={0};
        REQUIRE(xrt_native_values_prepare(&observation.values,&probe.billing)==XRT_MANAGED_OK);
        REQUIRE(xrt_billing_owner_retain(probe.billing));
        XrtExecutionStatus status=xrt_run_embedded_owned_controlled(locations,&failure,observe,&observation,
            &observation.values, NULL);
        REQUIRE(probe.returned && xrt_value_root_empty(&observation.values));
        xrt_billing_owner_fail_after(probe.billing,SIZE_MAX);
        XrtBillingStats final=xrt_billing_owner_stats(probe.billing);
        /* The observer still owns the billing handle. Its actual control
         * allocation remains charged until that final handle is dropped. */
        if (final.bytes!=empty.bytes || final.blocks!=empty.blocks)
            fprintf(stderr,"Slice refund mode %u: final %zu/%zu, control %zu/%zu\n",
                (unsigned)fault,final.bytes,final.blocks,empty.bytes,empty.blocks);
        REQUIRE(final.bytes==empty.bytes && final.blocks==empty.blocks);
        REQUIRE(status==XRT_EXECUTION_COMPLETED && probe.completed && !failure.kind);
        REQUIRE(probe.injected==(fault!=NO_FAULT) && probe.checked==probe.injected);
        printf("{\"mode\":%u,\"execution\":%u,\"injected\":%zu,\"checked\":%zu,\"returns\":%zu,\"retains\":%zu,\"bytes\":%zu,\"blocks\":%zu,\"controlBytes\":%zu,\"controlBlocks\":%zu}\n",
            (unsigned)fault,(unsigned)status,probe.injected,probe.checked,probe.returns,probe.retain_calls,
            final.bytes,final.blocks,empty.bytes,empty.blocks);
        REQUIRE(fflush(stdout)==0);
        xrt_billing_owner_drop(probe.billing);
        probe.billing=NULL;
    }
    xrt_billing_owner_drop(control);
    xrt_locations_release(locations);
    return 0;
}
'''
    return before, client
