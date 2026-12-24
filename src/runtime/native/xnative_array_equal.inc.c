/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_equal.inc.c - Element equality for borrowed Array values
 *
 * KEY CONCEPT:
 *   Traverse only live rows, using the admitted image to bound scratch space.
 *   Even identical backings may contain NaN. Never shortcut by owner identity.
 */
typedef struct ArrayEqualFrame {
    const XrtArrayBacking *left, *right;
    uint32_t type;
    size_t next;
} ArrayEqualFrame;

static bool array_equal_atom(XrtValueKind kind, const unsigned char *left, const unsigned char *right) {
    if (kind == XRT_VALUE_F32) {
        float a, b;
        memcpy(&a, left, sizeof a);
        memcpy(&b, right, sizeof b);
        return a == b;
    }
    if (kind == XRT_VALUE_F64) {
        double a, b;
        memcpy(&a, left, sizeof a);
        memcpy(&b, right, sizeof b);
        return a == b;
    }
    if (kind == XRT_VALUE_STRING) {
        const XrtStringBacking *a, *b;
        memcpy(&a, left, sizeof a);
        memcpy(&b, right, sizeof b);
        return a->length == b->length && !memcmp(a->bytes, b->bytes, a->length);
    }
    return !memcmp(left, right, xrt_value_scalar_size(kind));
}

static bool array_equal_row_matches(const XrtValueImage *image, const XrtValueImageType *row,
    const XrtValuePlan *plan) {
    XrtValuePlanSpec spec;
    if (!plan || xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK ||
        spec.kind != row->kind || spec.size != row->size) return false;
    if (row->kind != XRT_VALUE_NULLABLE) return spec.size == sizeof(XrtManagedHeader *);
    return xrt_value_plan_nullable_array_payload(&spec) == image->types[row->nullable_element - 1].kind &&
        spec.nullable.tag_offset == row->nullable_tag && spec.nullable.payload_offset == row->nullable_payload;
}

static XrtManagedStatus array_equal_walk(const XrtValueImage *image, ArrayEqualFrame *stack, bool *equal) {
    size_t count = 1;
    *equal = false;
    while (count) {
        ArrayEqualFrame *frame = &stack[count - 1];
        const XrtArrayBacking *a = frame->left, *b = frame->right;
        const XrtValueImageType *type = &image->types[frame->type - 1];
        if (xrt_value_kind_is_scalar_array(type->kind)) {
            XrtBackingArrayKind kind = xrt_backing_array_kind_from_value(type->kind);
            if (!xrt_backing_array_matches(&a->managed, kind) || !xrt_backing_array_matches(&b->managed, kind))
                return XRT_MANAGED_ARGUMENT;
            if (a->length != b->length) return XRT_MANAGED_OK;
            size_t stride = xrt_backing_array_stride(kind);
            if (kind == XRT_BACKING_ARRAY_F64 || kind == XRT_BACKING_ARRAY_F32 || kind == XRT_BACKING_ARRAY_STRING) {
                XrtValueKind atom = kind == XRT_BACKING_ARRAY_F64 ? XRT_VALUE_F64 :
                    kind == XRT_BACKING_ARRAY_F32 ? XRT_VALUE_F32 : XRT_VALUE_STRING;
                for (size_t i = 0; i < a->length; ++i)
                    if (!array_equal_atom(atom, a->elements + i * stride, b->elements + i * stride))
                        return XRT_MANAGED_OK;
            } else if (a->length && memcmp(a->elements, b->elements, a->length * stride)) {
                return XRT_MANAGED_OK;
            }
            --count;
            continue;
        }
        const XrtValueImageType *row = &image->types[type->element - 1];
        const XrtValuePlan *pa = xrt_array_backing_inline_element(&a->managed);
        const XrtValuePlan *pb = xrt_array_backing_inline_element(&b->managed);
        if (!frame->next) {
            if (!array_equal_row_matches(image, row, pa) || !array_equal_row_matches(image, row, pb))
                return XRT_MANAGED_ARGUMENT;
            if (a->length != b->length) return XRT_MANAGED_OK;
        }
        if (frame->next == a->length) {
            --count;
            continue;
        }
        int64_t index = (int64_t)frame->next++;
        const void *left = NULL, *right = NULL;
        XrtManagedStatus status = xrt_array_backing_inline_at(a, pa, index, &left);
        if (status == XRT_MANAGED_OK) status = xrt_array_backing_inline_at(b, pb, index, &right);
        if (status != XRT_MANAGED_OK) return status;
        if (row->kind == XRT_VALUE_NULLABLE) {
            const unsigned char *x = left, *y = right;
            if (x[row->nullable_tag] != y[row->nullable_tag]) return XRT_MANAGED_OK;
            if (x[row->nullable_tag] && !array_equal_atom(image->types[row->nullable_element - 1].kind,
                x + row->nullable_payload, y + row->nullable_payload)) return XRT_MANAGED_OK;
        } else {
            const XrtArrayBacking *x, *y;
            memcpy(&x, left, sizeof x);
            memcpy(&y, right, sizeof y);
            if (!x || !y) return XRT_MANAGED_ARGUMENT;
            stack[count++] = (ArrayEqualFrame){x, y, type->element, 0};
        }
    }
    *equal = true;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_array_equal(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *left, const XrtManagedHeader *right, bool *equal, uint32_t source_id) {
    size_t depth = xrt_array_equal_depth(image, type);
    if (!depth || !left || !right || !equal) return XRT_MANAGED_ARGUMENT;
    ArrayEqualFrame local[8], *stack = local;
    void *heap = NULL;
    XrtBillingOwner *billing = NULL;
    if (depth > sizeof local / sizeof local[0]) {
        if (depth > SIZE_MAX / sizeof *stack) return XRT_MANAGED_LIMIT;
        XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_current(source_id), &billing);
        if (status == XRT_MANAGED_OK)
            status = xrt_managed_metadata_allocate(billing, depth * sizeof *stack, &heap);
        if (status != XRT_MANAGED_OK) return status;
        stack = heap;
    }
    stack[0] = (ArrayEqualFrame){(const XrtArrayBacking *)left, (const XrtArrayBacking *)right, type, 0};
    bool result = false;
    XrtManagedStatus status = array_equal_walk(image, stack, &result);
    if (heap) xrt_managed_metadata_free(billing, heap, depth * sizeof *stack);
    if (status == XRT_MANAGED_OK) *equal = result;
    return status;
}
