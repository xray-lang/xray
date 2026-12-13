/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * execution_assertions.inc.c - Independent assertion-message failure ownership
 */
typedef struct AssertionCall {
    XrtBillingOwner *billing;
    const char *bytes;
    size_t length, allocations;
    uint8_t condition;
    bool overflow, ready, after;
} AssertionCall;
static void assertion_root(void *context) {
    AssertionCall *call=context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame=NULL;
    if (!managed_ok(xrt_managed_frame_enter(root,1,&frame))) return;
    if (!slot_text(frame, 0, call->bytes,call->length)) return;
    XrtManagedHeader *message=NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame,0,&message))) return;
    call->ready=true;
    call->allocations=xrt_billing_owner_stats(call->billing).allocations;
    xrt_billing_owner_fail_after(call->billing,0);
    if (call->overflow) {
        CHECK(xr_signed_rc_read(&message->references) == 1);
        atomic_store_explicit(&message->references,INT32_MAX,memory_order_relaxed);
    }
    if (xrt_assert_check(xrt_exec_current(),call->condition,(const XrtStringBacking *)message,1)) return;
    call->after=true;
}
static void managed_assertion_owner(void) {
    static const char binary[]="a\0\xe4\xb8\xad";
    const char *messages[]={"",binary,"ordinary assertion message"};
    size_t lengths[]={0,sizeof(binary)-1,sizeof("ordinary assertion message")-1};
    XrtLocationOwner *map=locations("assertion-owner.xr");
    for (uint32_t sample=0;sample<3;++sample) for (uint8_t condition=0;condition<=1;++condition) {
        const char prefix[] = "[Uncaught Panic] E0445: ";
        const char suffix[] = "\n    at assertion-owner.xr:7:9\n";
        char expected[128];
        size_t length = sizeof(prefix)-1 + lengths[sample] + sizeof(suffix)-1;
        CHECK(length < sizeof(expected));
        memcpy(expected, prefix, sizeof(prefix)-1);
        memcpy(expected+sizeof(prefix)-1, messages[sample], lengths[sample]);
        memcpy(expected+sizeof(prefix)-1+lengths[sample], suffix, sizeof(suffix)-1);
        bool completed=false;
        for (size_t allowance=0;allowance<64;++allowance) {
            BudgetTrial trial = budget_trial(__func__, __LINE__, 2 * sample + condition, allowance,
                VALUE_AT(3,"assertion-owner.xr"), condition ? NULL : expected, length);
            if (trial == TRIAL_DONE) { completed=true; break; }
            if (trial == TRIAL_SKIP) continue;
            XrtValueRoot owner={0}; XrtBillingOwner *billing=NULL; XrtExecutionFailure failure={0};
            CHECK(xrt_native_values_prepare(&owner,&billing)==XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
            xrt_billing_owner_fail_after(billing,allowance);
#else
            (void)allowance;
#endif
            AssertionCall call={.billing=billing,.bytes=messages[sample],.length=lengths[sample],.condition=condition};
            XrtExecutionStatus status=xrt_run_embedded_owned(map,&failure,assertion_root,&call,&owner);
            CHECK(xrt_value_root_empty(&owner) && !xrt_value_root_active());
            CHECK(call.ready && condition && status==XRT_EXECUTION_COMPLETED && call.after);
            CHECK(xrt_billing_owner_stats(billing).allocations==call.allocations);
            xrt_execution_failure_drop(&failure); xrt_execution_failure_drop(&failure);
            CHECK(xrt_billing_owner_stats(billing).blocks==1);
            xrt_billing_owner_drop(billing);
            exit(0);
        }
        CHECK(vm_death_name || completed);
    }
    XrtValueRoot owner={0}; XrtBillingOwner *billing=NULL; XrtExecutionFailure failure={0};
    CHECK(xrt_native_values_prepare(&owner,&billing)==XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    AssertionCall overflow={.billing=billing,.bytes=binary,.length=sizeof(binary)-1,.overflow=true};
    VM_FATAL(xrt_run_embedded_owned(map,&failure,assertion_root,&overflow,&owner),
        VALUE_AT(5,"assertion-owner.xr"));
    CHECK(xrt_value_root_drain(&owner) == XR_OS_IO_OK);
    CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks==1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(map);
}
