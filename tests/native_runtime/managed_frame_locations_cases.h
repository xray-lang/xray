/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * managed_frame_locations_cases.h - Actual active metadata and atomic cold publication
 */
#include "xray_native_place.h"

static bool locations_empty(XrtManagedFrameLocations value) {
    return !value.frame && !value.payload && !value.slots && !value.slot_count;
}
static bool locations_same(XrtManagedFrameLocations left, XrtManagedFrameLocations right) {
    return left.frame==right.frame && left.payload==right.payload && left.slots==right.slots &&
        left.slot_count==right.slot_count;
}
/* Allocation and retirement callbacks observe the watched view unchanged; they
 * never reenter the Root. */
static void locations_callback(Audit *audit) {
    CHECK(audit->locations_watch && audit->locations_root && audit->locations_watch->frame);
    ++audit->locations_callbacks;
}
static void canonical_locations_live(void) {
    Fixture fixture; fixture_init(&fixture); XrtManagedRoot *root=NULL;
    OK(xrt_managed_root_new(fixture.billing,&root));
    XrtBillingStats baseline=xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrameLocations view={0};
    {
        size_t offsets[]={offsetof(InlineHomes,first),offsetof(InlineHomes,second),SIZE_MAX};
        XrtManagedFrameSpec spec={.slot_count=3,.payload_size=sizeof(InlineHomes),
            .payload_alignment=alignof(XrMaxAlignment),.owned_offsets=offsets};
        OK(xrt_managed_frame_enter_locations(root,&spec,&view));
        memset(offsets,0xff,sizeof(offsets)); spec=(XrtManagedFrameSpec){0};
    }
    CHECK(view.frame && view.payload && view.slots && view.slot_count==3);
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations==baseline.allocations+1);
    CHECK(view.slots[0].owner_offset==offsetof(InlineHomes,first) &&
        view.slots[1].owner_offset==offsetof(InlineHomes,second) && view.slots[2].owner_offset==SIZE_MAX);
    InlineHomes *homes=view.payload; homes->tag=73; homes->scalar=2.5;
    void *payload=NULL; size_t bytes=0; OK(xrt_managed_frame_payload(view.frame,&payload,&bytes));
    CHECK(payload==view.payload && bytes==sizeof(*homes));
    for (size_t n=0;n<view.slot_count;++n) {
        XrtManagedSlotLocation location;
        OK(xrt_managed_slot_location(view.frame,n,&location));
        CHECK(!location.busy && !location.cell_domain && !view.slots[n].committed);
        const void *owner=n==2 ? (const void *)&view.slots[n].committed :
            (const unsigned char *)view.payload+view.slots[n].owner_offset;
        CHECK((const void *)location.owner==owner && !*location.owner);
    }
    XrtManagedHeader *owned=make_value(&fixture,60),*original=owned;
    OK(xrt_managed_slot_adopt(view.frame,0,&owned));
    CHECK(!owned && homes->first==original && !view.slots[0].committed);
    fixture.audit.locations_watch=&view; fixture.audit.locations_root=root;
    XrtManagedFrameLocations saved=view,child={0};
    XrtManagedFrameSpec child_spec={.slot_count=1,.payload_alignment=1};
    fixture.audit.locations_allocate=true;
    OK(xrt_managed_frame_enter_locations(root,&child_spec,&child));
    fixture.audit.locations_allocate=false;
    CHECK(fixture.audit.locations_callbacks==1 && locations_same(view,saved));
    CHECK(child.frame && child.frame!=view.frame && child.slots && child.slots!=view.slots &&
        !child.payload && child.slot_count==1);
    CHECK(homes->tag==73 && homes->scalar==2.5 && homes->first==original &&
        view.slots[0].owner_offset==offsetof(InlineHomes,first));
    XrtManagedSlotLocation parent_location;
    OK(xrt_managed_slot_location(view.frame,0,&parent_location));
    CHECK(parent_location.owner==&homes->first && !parent_location.busy);
    OK(xrt_managed_frame_leave(root,child.frame));
    XrtPlaceEdge edge={.destination={.frame=view.frame,.slot=1,.nulls=XRT_PLACE_NULLABLE},
        .source={.frame=view.frame,.slot=0,.nulls=XRT_PLACE_NONNULL},.transfer=XRT_PLACE_TRANSFER_MOVE};
    owned=make_value(&fixture,64); original=homes->first;
    OK(xrt_managed_slot_adopt(view.frame,2,&owned));
    CHECK(!owned && view.slots[2].committed && ((Payload *)view.slots[2].committed)->id==64);
    fixture.audit.locations_drop=true;
    OK(xrt_managed_slot_drop(view.frame,2));
    fixture.audit.locations_drop=false;
    CHECK(!view.slots[2].committed);
    OK(xrt_place_edge_transfer(&edge,1,NULL));
    CHECK(!homes->first && homes->second==original && !view.slots[2].committed);
    fixture.audit.locations_watch=NULL; fixture.audit.locations_root=NULL;
    OK(xrt_managed_frame_leave(root,view.frame));
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root)); fixture_finish(&fixture);
}
static void canonical_locations_limits(void) {
    Fixture fixture; fixture_init(&fixture); XrtManagedRoot *root=NULL;
    OK(xrt_managed_root_new(fixture.billing,&root));
    size_t offset=offsetof(InlineHomes,first);
    XrtManagedFrameSpec spec={.slot_count=1,.payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(XrMaxAlignment),.owned_offsets=&offset};
    XrtManagedFrameLocations parent={0},output={0};
    OK(xrt_managed_frame_enter_locations(root,&spec,&parent));
    XrtBillingStats baseline=xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrameSpec invalid={.slot_count=SIZE_MAX,.payload_alignment=1};
    CHECK(xrt_managed_frame_enter_locations(root,&invalid,&output)==XRT_MANAGED_OVERFLOW && locations_empty(output));
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations==baseline.allocations);
    xrt_billing_owner_fail_after(fixture.billing,0);
    CHECK(xrt_managed_frame_enter_locations(root,&spec,&output)==XRT_MANAGED_OOM && locations_empty(output));
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    CHECK(parent.slots[0].owner_offset==offset);
    xrt_billing_owner_fail_after(fixture.billing,SIZE_MAX);
    invalid=(XrtManagedFrameSpec){.slot_count=0,.payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(InlineHomes)};
    OK(xrt_managed_frame_enter_locations(root,&invalid,&output));
    CHECK(output.frame && output.payload && !output.slots && !output.slot_count);
    OK(xrt_managed_frame_leave(root,output.frame)); output=(XrtManagedFrameLocations){0};
    invalid=(XrtManagedFrameSpec){.slot_count=1,.payload_alignment=1};
    OK(xrt_managed_frame_enter_locations(root,&invalid,&output));
    CHECK(output.frame && !output.payload && output.slots && output.slot_count==1 &&
        output.slots[0].owner_offset==SIZE_MAX);
    OK(xrt_managed_frame_leave(root,output.frame));
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_frame_leave(root,parent.frame));
    OK(xrt_managed_root_destroy(&root)); fixture_finish(&fixture);
}
static void suspend_frame_locations(void) {
    Fixture fixture; fixture_init(&fixture);
    XrtBillingStats baseline=xrt_billing_owner_stats(fixture.billing);
    XrtManagedRoot *first=NULL,*second=NULL;
    OK(xrt_managed_root_new(fixture.billing,&first));
    OK(xrt_managed_root_new(fixture.billing,&second));
    XrtManagedFrameSpec spec={.slot_count=2,.payload_size=sizeof(uint64_t),.payload_alignment=alignof(uint64_t)};
    XrtManagedFrameLocations view={0},resumed={0};
    OK(xrt_managed_frame_enter_locations(first,&spec,&view));
    *(uint64_t *)view.payload=42;
    XrtManagedHeader *value=make_value(&fixture,70), *original=value, *borrow=NULL;
    OK(xrt_managed_slot_adopt(view.frame,0,&value));
    XrtManagedFrame *owned=NULL,*above=NULL;
    OK(xrt_managed_frame_enter(first,1,&above));
    OK(xrt_managed_frame_leave(first,above));
    CHECK(!owned && !fixture.audit.count);
    xrt_billing_owner_fail_after(fixture.billing,0);
    OK(xrt_managed_frame_suspend(first,view.frame,&owned));
    CHECK(owned==view.frame);
    OK(xrt_managed_root_drain(first));
    xrt_managed_frame_resume(second,&owned,&resumed);
    CHECK(!owned && resumed.frame==view.frame && resumed.payload==view.payload &&
        resumed.slots==view.slots && *(uint64_t *)resumed.payload==42);
    OK(xrt_managed_slot_borrow(resumed.frame,0,&borrow));
    CHECK(borrow==original);
    OK(xrt_managed_frame_suspend(second,resumed.frame,&owned));
    OK(xrt_managed_root_destroy(&first));
    OK(xrt_managed_root_destroy(&second));
    CHECK(!fixture.audit.count);
    OK(xrt_managed_frame_discard(&owned));
    CHECK(!owned && fixture.audit.count==1 && fixture.audit.events[0]==70);
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
}
/* Park is the leaf-wait detach: the same ownership transfer as suspend. */
static void park_frame_locations(void) {
    Fixture fixture; fixture_init(&fixture);
    XrtBillingStats baseline=xrt_billing_owner_stats(fixture.billing);
    XrtManagedRoot *root=NULL;
    OK(xrt_managed_root_new(fixture.billing,&root));
    XrtManagedFrameSpec spec={.slot_count=2,.payload_size=sizeof(uint64_t),.payload_alignment=alignof(uint64_t)};
    XrtManagedFrameLocations view={0},resumed={0};
    OK(xrt_managed_frame_enter_locations(root,&spec,&view));
    *(uint64_t *)view.payload=43;
    XrtManagedHeader *value=make_value(&fixture,72), *original=value, *borrow=NULL;
    OK(xrt_managed_slot_adopt(view.frame,0,&value));
    XrtManagedFrame *owned=NULL,*above=NULL;
    OK(xrt_managed_frame_enter(root,1,&above));
    CHECK(!owned);
    OK(xrt_managed_frame_leave(root,above));
    xrt_billing_owner_fail_after(fixture.billing,0);
    OK(xrt_managed_frame_park(root,view.frame,&owned));
    CHECK(owned==view.frame);
    xrt_managed_frame_resume(root,&owned,&resumed);
    CHECK(!owned && resumed.frame==view.frame && resumed.payload==view.payload &&
        *(uint64_t *)resumed.payload==43);
    OK(xrt_managed_slot_borrow(resumed.frame,0,&borrow));
    CHECK(borrow==original);
    OK(xrt_managed_frame_park(root,resumed.frame,&owned));
    OK(xrt_managed_root_destroy(&root));
    CHECK(fixture.audit.count==0);
    OK(xrt_managed_frame_discard(&owned));
    CHECK(!owned && fixture.audit.count==1 && fixture.audit.events[0]==72);
    xrt_billing_owner_fail_after(fixture.billing,SIZE_MAX);
    same_storage(baseline,xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
}
/* A caller keeps its captures across a resume. Replacing two aliases must
 * acquire both new references before retiring either old reference. */
static void park_capture_rollback(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtManagedFrameSpec spec = {.slot_count=1, .payload_size=sizeof(uint64_t), .payload_alignment=alignof(uint64_t)};
    XrtManagedFrameLocations view = {0}, resumed = {0};
    OK(xrt_managed_frame_enter_locations(root, &spec, &view));
    *(uint64_t *)view.payload = 44;
    XrtManagedHeader *value = make_value(&fixture, 73), *original = value;
    OK(xrt_managed_slot_adopt(view.frame, 0, &value));
    XrtManagedHeader *replacement = make_value(&fixture, 74);
    XrtManagedFrame *parked = NULL;
    const XrtManagedFrameCapture initial[] = {{NULL, original}, {NULL, original}, {NULL, original}};
    OK(xrt_managed_frame_park_captures(root, view.frame, &parked, initial, 3));
    CHECK(parked == view.frame && xr_signed_rc_read(&original->references) == 4);
    xrt_managed_frame_resume(root, &parked, &resumed);
    CHECK(!parked && resumed.frame == view.frame);

    const XrtManagedFrameCapture changes[] = {
        {original, original}, {original, replacement}, {original, replacement}
    };
    /* The first retain succeeds and the second hits the local count limit. */
    CHECK(xr_signed_rc_read(&replacement->references) == 1);
    atomic_store(&replacement->references, INT32_MAX - 1);
    XrtManagedStatus status = xrt_managed_frame_park_captures(root, resumed.frame, &parked, changes, 3);
    int32_t after = atomic_exchange(&replacement->references, 1);
    CHECK(status == XRT_MANAGED_REFCOUNT && !parked && after == INT32_MAX - 1);
    CHECK(xr_signed_rc_read(&original->references) == 4 && !fixture.audit.count);
    XrtManagedHeader *borrow = NULL;
    OK(xrt_managed_slot_borrow(resumed.frame, 0, &borrow));
    CHECK(borrow == original && resumed.payload == view.payload && *(uint64_t *)resumed.payload == 44);

    OK(xrt_managed_frame_park_captures(root, resumed.frame, &parked, changes, 3));
    CHECK(parked == view.frame && xr_signed_rc_read(&original->references) == 2);
    CHECK(xr_signed_rc_read(&replacement->references) == 3);
    resumed = (XrtManagedFrameLocations){0};
    xrt_managed_frame_resume(root, &parked, &resumed);
    CHECK(!parked && resumed.frame == view.frame);
    for (size_t i = 0; i < 3; ++i) xrt_managed_drop(changes[i].next);
    CHECK(!fixture.audit.count && xr_signed_rc_read(&replacement->references) == 1);
    xrt_managed_drop(replacement);
    OK(xrt_managed_frame_leave(root, resumed.frame));
    CHECK(fixture.audit.count == 2 && fixture.audit.events[0] == 74 && fixture.audit.events[1] == 73);
    OK(xrt_managed_root_destroy(&root));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
}
static void canonical_frame_locations(void) {
    suspend_frame_locations();
    park_frame_locations();
    park_capture_rollback();
    canonical_locations_live();
    canonical_locations_limits();
    puts("canonical Frame locations: actual bindings, callbacks and atomic failure PASS");
}
