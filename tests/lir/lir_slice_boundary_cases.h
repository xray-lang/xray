/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_slice_boundary_cases.h - Slotless formals and atomic receiving geometry
 */
#include "lir_slice_boundary_fixture.h"
#include "lir_module_fixture.h"
static void slice_boundary_projection(SliceBoundaryFixture *c) {
    XrtBillingOwner *billing = NULL; MANAGED(xrt_billing_owner_new(NULL,SIZE_MAX,&billing));
    XrLirValueLayoutKey roots[] = {{c->slice,0,0},{XR_LIR_I64,0,0}};
    XrLirValueLayouts *set = NULL; HOME(xr_lir_value_layouts_create(c->module,roots,2,billing,&set));
    XrLirOwnershipPlan *plan = NULL; OK(lir_ownership_plan(&(XrLirOwnershipRequest){.module=c->module},&plan,NULL));
    XrLirFunction functions[] = {c->read,c->fanout,c->relay};
    for (size_t f = 0; f < 3; ++f) {
        XrLirValueHomesRequest request = {c->module,functions[f],set,plan}; XrLirValueHomes *homes = NULL;
        attempts = 0; HOME(xr_lir_value_homes_create(&request,&homes)); size_t sites = attempts;
        CHECK(homes); uint32_t formal = f == 2 ? 2u : 1u;
        const XrLirValueHome *borrow = &homes->values[formal];
        CHECK(borrow->view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL &&
            borrow->view_parameter == formal - 1 && !borrow->view_workspace && !borrow->owner_count &&
            borrow->offset == SIZE_MAX && borrow->first_owner == SIZE_MAX);
        bool cleanup = false, returned = false;
        for (size_t e = 0; e < homes->event_count; ++e) {
            const XrLirHomeEvent *event = &homes->events[e];
            if (event->view_operation == XR_LIR_SLICE_OP_CLEANUP && event->source == formal) {
                CHECK(event->view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL && !event->view_workspace &&
                    !event->transfer_mode && !event->hold_transfer_mode && event->source == formal); cleanup = true;
            }
            if (event->view_operation == XR_LIR_SLICE_OP_RETURN) {
                CHECK(event->kind == XR_LIR_OWNERSHIP_RETURN_TRANSFER && event->view_parameter == 1 &&
                    event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_BORROW &&
                    event->hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY && event->view_workspace); returned = true;
            }
        }
        CHECK(cleanup);
        if (!f) CHECK(!homes->owned_frame_needed && !homes->frame.slot_count && !homes->frame.payload_size &&
            !homes->workspace_count && homes->view_result_parameter == UINT32_MAX);
        else {
            CHECK(homes->call_count == 1 && homes->calls[0].view_result_workspace &&
                homes->calls[0].view_result_source_argument == formal &&
                homes->calls[0].view_result_parameter == (f == 1 ? 1u : 0u));
            if (f == 2) CHECK(returned && homes->view_result_parameter == 1);
        }
        if (f == 1) {
            CHECK(homes->transfer_count == 2 && homes->frame.slot_count == 8);
            for (size_t t = 0; t < homes->transfer_count; ++t) {
                const XrLirHomeTransfer *transfer = &homes->transfers[t];
                CHECK(transfer->source == formal && !transfer->source_workspace && transfer->target_workspace &&
                    transfer->source_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL &&
                    transfer->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_BORROW &&
                    transfer->hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY &&
                    transfer->borrowed_owner_workspace < homes->workspace_count);
                const XrLirHomeWorkspace *stage = &homes->workspaces[transfer->borrowed_owner_workspace];
                const XrLirHomeWorkspace *target = &homes->workspaces[transfer->target_workspace - 1];
                CHECK(stage->kind == XR_LIR_HOME_WORKSPACE_VIEW_BORROW_STAGE && stage->value == formal &&
                    stage->first_owner != target->first_owner &&
                    homes->frame.owned_offsets[stage->first_owner] == stage->offset);
            }
            CHECK(homes->transfers[0].borrowed_owner_workspace != homes->transfers[1].borrowed_owner_workspace);
        }
        xr_lir_value_homes_destroy(homes); homes = NULL; CHECK(!live);
        for (size_t n = 1; n <= sites; ++n) {
            attempts = 0; fail_at = n;
            CHECK(xr_lir_value_homes_create(&request,&homes) == XR_LIR_VALUE_LAYOUT_OOM && !homes && !live);
        }
        fail_at = SIZE_MAX;
    }
    xr_lir_ownership_plan_destroy(plan); xr_lir_value_layouts_destroy(set);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1); xrt_billing_owner_drop(billing);
}
static void slice_boundary_rejections(XrLirType element) {
    SliceBoundaryFixture c = slice_boundary_fixture(element,true); XrLirDiagnostic diagnostic = {0};
    CHECK(xr_lir_module_finish(c.module,&diagnostic) == XR_LIR_VERIFY_ERROR &&
        strcmp(diagnostic.message,"Slice use is outside its live loan") == 0);
    xr_lir_module_destroy(c.module);
    c = slice_boundary_fixture(element,false); OK(xr_lir_module_finish(c.module,NULL));
    XrLirInstructionView *cleanup = &c.module->functions[c.leaf.id - 1].blocks[0].instructions[1].view;
    CHECK(cleanup->op == XR_LIR_SLICE_CLEANUP); cleanup->edge_count = 1;
    CHECK(xr_lir_verify(c.module,NULL) == XR_LIR_VERIFY_ERROR); cleanup->edge_count = 0;
    uint64_t target = cleanup->bits; cleanup->bits = 2;
    CHECK(xr_lir_verify(c.module,NULL) == XR_LIR_VERIFY_ERROR); cleanup->bits = target;
    /* A function names a lender exactly when it returns a Slice. */
    const struct { XrLirFunction function; uint32_t lender; } wrong[] = {{c.leaf,0},{c.leaf,2},{c.read,1}};
    for (size_t n = 0; n < sizeof(wrong) / sizeof(*wrong); ++n) {
        uint32_t *lender = &c.module->functions[wrong[n].function.id - 1].result_lender, declared = *lender;
        *lender = wrong[n].lender; CHECK(xr_lir_verify(c.module,NULL) == XR_LIR_VERIFY_ERROR); *lender = declared;
    }
    OK(xr_lir_verify(c.module,NULL)); xr_lir_module_destroy(c.module);
}
static void slice_boundaries(void) {
    for (unsigned family = 0; family < 2; ++family) {
        XrLirType element = family ? XR_LIR_U8 : XR_LIR_I64;
        SliceBoundaryFixture c = slice_boundary_fixture(element,false); OK(xr_lir_module_finish(c.module,NULL));
        slice_boundary_projection(&c);
        XrLirModule *copy = NULL; OK(xr_lir_internal_copy(c.module, &copy, NULL));
        xr_lir_module_destroy(c.module); c.module = copy;
        copy = NULL; OK(xr_lir_inline(c.module,&copy)); xr_lir_module_destroy(c.module); c.module = copy;
        /* Both actual CALLs keep their independent formal death boundary. */
        size_t calls = 0;
        for (uint32_t f = 0; f < c.module->function_count; ++f)
            for (uint32_t b = 0; b < c.module->functions[f].block_count; ++b)
                for (uint32_t i = 0; i < c.module->functions[f].blocks[b].instruction_count; ++i)
                    calls += c.module->functions[f].blocks[b].instructions[i].view.op == XR_LIR_CALL;
        CHECK(calls == 2); OK(xr_lir_verify(c.module,NULL));
        CHECK(c.module->functions[c.leaf.id - 1].result_lender == 1 && c.module->functions[c.relay.id - 1].result_lender == 2);
        xr_lir_module_destroy(c.module);
        slice_boundary_rejections(element);
    }
}
