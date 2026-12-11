/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_scalar_reduce.inc.c - Exact native callbacks for range and Plan reduction
 */

static void native_reduce_check(bool callbacks_valid, int64_t start, int64_t count, uint32_t source) {
    XRT_PROVEN(callbacks_valid && count >= 0, "a reduction has its callbacks and a counted range");
    (void)callbacks_valid;
    if (count && start > INT64_MAX - (count - 1)) xrt_native_managed_failure(XRT_MANAGED_OVERFLOW, source);
}

static int64_t native_reduce_words(const XrtBatchWordReduce *request, uint32_t source) {
    XrtExecutionFailure failure = {0};
    int64_t result = 0;
    XrtManagedStatus status = xrt_sched_reduce_word(xrt_execution_tasks(), request, &result, &failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    return result;
}

static int64_t native_plan_reduce_words(const XrtPlanWordReduce *request, uint32_t source) {
    XrtExecutionFailure failure = {0};
    int64_t disposition = 0, result = 0;
    XrtManagedStatus status = xrt_sched_plan_reduce_word(xrt_execution_tasks(), request, &disposition, &result, &failure);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
    /* The library checks the Plan is ready before it reduces through it. */
    XRT_PROVEN(status != XRT_MANAGED_OK || !disposition, "a reduced Plan dispatch finds its Plan ready");
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return result;
}

/* Only a completed lane partial crosses the word boundary. Both mapper
 * signatures remain exact, and the fold inside a lane stays in scalar code. */
#define XRT_REDUCE_PARTIAL(tag, scalar, item) \
    uint64_t index = begin; \
    scalar result = (item); \
    for (++index; index < end; ++index) { \
        const scalar value = (item); \
        result = reduce->combine(reduce->combine_environment, result, value); \
    } \
    return native_reduce_pack_##tag(result)

#define XRT_DEFINE_SCALAR_REDUCE(tag, scalar) \
typedef struct XrtNativeReduce_##tag { \
    int64_t start; \
    union { \
        scalar (*range)(uintptr_t, int64_t); \
        scalar (*plan)(uintptr_t, int64_t, int64_t); \
    } mapper; \
    scalar (*combine)(uintptr_t, scalar, scalar); \
    uintptr_t body_environment, combine_environment; \
} XrtNativeReduce_##tag; \
static int64_t native_reduce_pack_##tag(scalar value) { \
    int64_t word = 0; \
    memcpy(&word, &value, sizeof(value)); \
    return word; \
} \
static scalar native_reduce_unpack_##tag(int64_t word) { \
    scalar value; \
    memcpy(&value, &word, sizeof(value)); \
    return value; \
} \
static int64_t native_reduce_lane_##tag(void *context, uint32_t lane, uint64_t begin, uint64_t end) { \
    (void)lane; \
    const XrtNativeReduce_##tag *reduce = context; \
    XRT_REDUCE_PARTIAL(tag, scalar, reduce->mapper.range(reduce->body_environment, reduce->start + (int64_t)index)); \
} \
static int64_t native_plan_reduce_lane_##tag(void *context, uint32_t lane, int64_t state, uint64_t begin, uint64_t end) { \
    (void)lane; \
    const XrtNativeReduce_##tag *reduce = context; \
    XRT_REDUCE_PARTIAL(tag, scalar, \
        reduce->mapper.plan(reduce->body_environment, state, reduce->start + (int64_t)index)); \
} \
static int64_t native_reduce_combine_##tag(void *context, int64_t left, int64_t right) { \
    const XrtNativeReduce_##tag *reduce = context; \
    return native_reduce_pack_##tag(reduce->combine(reduce->combine_environment, \
        native_reduce_unpack_##tag(left), native_reduce_unpack_##tag(right))); \
} \
XRAY_API scalar xrt_native_parallel_reduce_##tag(int64_t start, int64_t count, int64_t workers, \
    scalar initial, scalar (*body)(uintptr_t, int64_t), uintptr_t body_environment, \
    scalar (*combine)(uintptr_t, scalar, scalar), uintptr_t combine_environment, uint32_t source) { \
    native_reduce_check(body && combine, start, count, source); \
    XrtNativeReduce_##tag native = {start, {.range=body}, combine, body_environment, combine_environment}; \
    const XrtBatchWordReduce request = {.count=(uint64_t)count, .grain=128, .requested=workers, \
        .initial=native_reduce_pack_##tag(initial), .lane=native_reduce_lane_##tag, \
        .combine=native_reduce_combine_##tag, .context=&native}; \
    return native_reduce_unpack_##tag(native_reduce_words(&request, source)); \
} \
XRAY_API scalar xrt_native_parallel_plan_reduce_##tag(const XrtNativeClassField *lifecycle, \
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers, scalar initial, \
    scalar (*body)(uintptr_t, int64_t, int64_t), uintptr_t body_environment, \
    scalar (*combine)(uintptr_t, scalar, scalar), uintptr_t combine_environment, uint32_t source) { \
    native_reduce_check(body && combine, start, count, source); \
    const XrtClassFieldAccess field = native_class_field(lifecycle, source); \
    XrtNativeReduce_##tag native = {start, {.plan=body}, combine, body_environment, combine_environment}; \
    const XrtPlanWordReduce request = { \
        .dispatch={.instance=field.instance, .plan=field.plan, .lifecycle_field=lifecycle->field, \
            .lanes_field=lanes_field, .empty_field=empty_field, .count=count, .workers=workers}, \
        .initial=native_reduce_pack_##tag(initial), .lane=native_plan_reduce_lane_##tag, \
        .combine=native_reduce_combine_##tag, .context=&native}; \
    return native_reduce_unpack_##tag(native_plan_reduce_words(&request, source)); \
}
XRT_DEFINE_SCALAR_REDUCE(i64, int64_t)
XRT_DEFINE_SCALAR_REDUCE(u8, uint8_t)
XRT_DEFINE_SCALAR_REDUCE(u64, uint64_t)
XRT_DEFINE_SCALAR_REDUCE(f64, double)
#undef XRT_DEFINE_SCALAR_REDUCE
#undef XRT_REDUCE_PARTIAL
