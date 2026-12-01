#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include <intrin.h>
#include "xray_native_runtime.h"

#include <string.h>
#include "xray_native_values.h"
#include "xray_native_place.h"

#include "xray_native_value_image.h"

#include "xray_native_state.h"

#undef memcpy

typedef void XrlValue_1;
typedef _Bool XrlValue_2;
_Static_assert(sizeof(XrlValue_2) == UINT64_C(1), "value size");
_Static_assert(_Alignof(XrlValue_2) == UINT64_C(1), "value alignment");
typedef int64_t XrlValue_3;
_Static_assert(sizeof(XrlValue_3) == UINT64_C(8), "value size");
_Static_assert(_Alignof(XrlValue_3) == UINT64_C(8), "value alignment");
typedef XrtManagedHeader * XrlValue_4;
_Static_assert(sizeof(XrlValue_4) == UINT64_C(8), "value size");
_Static_assert(_Alignof(XrlValue_4) == UINT64_C(8), "value alignment");
static const size_t xrl_owners_3[] = {
    UINT64_C(0),
    UINT64_C(8),
};
static const XrtManagedFrameSpec xrl_frame_3 = {.slot_count=2, .payload_size=16, .payload_alignment=8, .owned_offsets=xrl_owners_3};
static const XrtSourceLocation xrl_locations[] = {
    { "stdlib/time/time.xr", 83, UINT32_C(13), UINT32_C(7), UINT32_C(13), UINT32_C(22) },
    { "stdlib/time/time.xr", 83, UINT32_C(14), UINT32_C(7), UINT32_C(14), UINT32_C(22) },
    { "stdlib/time/time.xr", 83, UINT32_C(15), UINT32_C(7), UINT32_C(15), UINT32_C(24) },
    { "plain_4000000.xr", 136, UINT32_C(8), UINT32_C(5), UINT32_C(8), UINT32_C(10) },
    { "plain_4000000.xr", 136, UINT32_C(8), UINT32_C(5), UINT32_C(8), UINT32_C(10) },
    { "plain_4000000.xr", 136, UINT32_C(9), UINT32_C(1), UINT32_C(16), UINT32_C(2) },
    { "plain_4000000.xr", 136, UINT32_C(9), UINT32_C(1), UINT32_C(16), UINT32_C(2) },
    { "stdlib/time/time.xr", 83, UINT32_C(40), UINT32_C(5), UINT32_C(40), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(3), UINT32_C(9), UINT32_C(3), UINT32_C(13) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(5), UINT32_C(5), UINT32_C(35) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(20), UINT32_C(5), UINT32_C(20) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(5), UINT32_C(5), UINT32_C(35) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(5), UINT32_C(5), UINT32_C(35) },
    { "plain_4000000.xr", 136, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(5), UINT32_C(5), UINT32_C(35) },
    { "plain_4000000.xr", 136, UINT32_C(5), UINT32_C(5), UINT32_C(5), UINT32_C(35) },
    { "plain_4000000.xr", 136, UINT32_C(13), UINT32_C(5), UINT32_C(13), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(14), UINT32_C(5), UINT32_C(14), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(15), UINT32_C(5), UINT32_C(15), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(15), UINT32_C(5), UINT32_C(15), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(15), UINT32_C(5), UINT32_C(15), UINT32_C(5) },
    { "plain_4000000.xr", 136, UINT32_C(15), UINT32_C(5), UINT32_C(15), UINT32_C(5) },
    { "stdlib/time/time.xr", 83, UINT32_C(40), UINT32_C(5), UINT32_C(40), UINT32_C(5) },
};
const XrtSourceMap xrt_standalone_source_map = { xrl_locations, UINT32_C(24) };

_Static_assert((uint64_t)(size_t)UINT64_C(0) == UINT64_C(0), "literal length fits size_t");
static const unsigned char xrl_literal1[] = {0};
_Static_assert((uint64_t)(size_t)UINT64_C(1) == UINT64_C(1), "literal length fits size_t");
static const unsigned char xrl_literal2[] = {0x78,0};
static const XrtLiteralSet xrl_literal_set = {UINT32_C(2)};
static const XrtValueImageType xrl_value_types[] = {
    {.kind=(XrtValueKind)0,
     .size=UINT64_C(0),
     .alignment=UINT64_C(1),
     .count=UINT64_C(0),
     .first_owned=UINT32_C(0),
     .owned_count=UINT32_C(0),
     .first_field=UINT32_C(0),
     .field_count=UINT32_C(0),
     .first_capture=UINT32_C(0),
     .capture_count=UINT32_C(0),
     .first_parameter=UINT32_C(0),
     .parameter_count=UINT32_C(0),
     .nullable_element=UINT32_C(0),
     .result=UINT32_C(0),
     .flags=UINT32_C(0),
     .throws=UINT32_C(0),
     .nullable_tag=UINT64_C(0),
     .nullable_payload=UINT64_C(0),
     .sum_tag=UINT64_C(0),
     .sum_tag_size=UINT64_C(0),
     .sum_payload=UINT64_C(0),
     .first_variant=UINT32_C(0),
     .variant_count=UINT32_C(0),
     .entry_ordinal=UINT32_C(0),
     .entry_signature=UINT32_C(0),
     .element=UINT32_C(0),
    },
    {.kind=(XrtValueKind)1,
     .size=UINT64_C(1),
     .alignment=UINT64_C(1),
     .count=UINT64_C(0),
     .first_owned=UINT32_C(0),
     .owned_count=UINT32_C(0),
     .first_field=UINT32_C(0),
     .field_count=UINT32_C(0),
     .first_capture=UINT32_C(0),
     .capture_count=UINT32_C(0),
     .first_parameter=UINT32_C(0),
     .parameter_count=UINT32_C(0),
     .nullable_element=UINT32_C(0),
     .result=UINT32_C(0),
     .flags=UINT32_C(0),
     .throws=UINT32_C(0),
     .nullable_tag=UINT64_C(0),
     .nullable_payload=UINT64_C(0),
     .sum_tag=UINT64_C(0),
     .sum_tag_size=UINT64_C(0),
     .sum_payload=UINT64_C(0),
     .first_variant=UINT32_C(0),
     .variant_count=UINT32_C(0),
     .entry_ordinal=UINT32_C(0),
     .entry_signature=UINT32_C(0),
     .element=UINT32_C(0),
    },
    {.kind=(XrtValueKind)6,
     .size=UINT64_C(8),
     .alignment=UINT64_C(8),
     .count=UINT64_C(0),
     .first_owned=UINT32_C(0),
     .owned_count=UINT32_C(0),
     .first_field=UINT32_C(0),
     .field_count=UINT32_C(0),
     .first_capture=UINT32_C(0),
     .capture_count=UINT32_C(0),
     .first_parameter=UINT32_C(0),
     .parameter_count=UINT32_C(0),
     .nullable_element=UINT32_C(0),
     .result=UINT32_C(0),
     .flags=UINT32_C(0),
     .throws=UINT32_C(0),
     .nullable_tag=UINT64_C(0),
     .nullable_payload=UINT64_C(0),
     .sum_tag=UINT64_C(0),
     .sum_tag_size=UINT64_C(0),
     .sum_payload=UINT64_C(0),
     .first_variant=UINT32_C(0),
     .variant_count=UINT32_C(0),
     .entry_ordinal=UINT32_C(0),
     .entry_signature=UINT32_C(0),
     .element=UINT32_C(0),
    },
    {.kind=(XrtValueKind)13,
     .size=UINT64_C(8),
     .alignment=UINT64_C(8),
     .count=UINT64_C(0),
     .first_owned=UINT32_C(0),
     .owned_count=UINT32_C(1),
     .first_field=UINT32_C(0),
     .field_count=UINT32_C(0),
     .first_capture=UINT32_C(0),
     .capture_count=UINT32_C(0),
     .first_parameter=UINT32_C(0),
     .parameter_count=UINT32_C(0),
     .nullable_element=UINT32_C(0),
     .result=UINT32_C(0),
     .flags=UINT32_C(0),
     .throws=UINT32_C(0),
     .nullable_tag=UINT64_C(0),
     .nullable_payload=UINT64_C(0),
     .sum_tag=UINT64_C(0),
     .sum_tag_size=UINT64_C(0),
     .sum_payload=UINT64_C(0),
     .first_variant=UINT32_C(0),
     .variant_count=UINT32_C(0),
     .entry_ordinal=UINT32_C(0),
     .entry_signature=UINT32_C(0),
     .element=UINT32_C(0),
    },
};
static const size_t xrl_value_owned[] = {
    UINT64_C(0),
};
static const XrtValueImage xrl_value_image = {
    xrl_value_types, UINT32_C(4), NULL, UINT32_C(0),
    NULL, UINT32_C(0), xrl_value_owned, UINT32_C(1),
    NULL, UINT64_C(0),
    NULL, UINT32_C(0)
};
static const XrtModuleSpec xrl_state_modules[] = {
    {UINT32_C(0), UINT32_C(1)},
    {UINT32_C(1), UINT32_C(0)},
};
static const uint32_t xrl_state_dependencies[] = {
    UINT32_C(1),
};
static const XrtModuleSlotSpec xrl_state_slots[] = {
    {UINT32_C(0), UINT32_C(3), UINT32_C(1),
     UINT64_C(0), UINT64_C(8), UINT64_C(8)},
    {UINT32_C(1), UINT32_C(3), UINT32_C(0),
     UINT64_C(8), UINT64_C(8), UINT64_C(8)},
    {UINT32_C(1), UINT32_C(3), UINT32_C(0),
     UINT64_C(16), UINT64_C(8), UINT64_C(8)},
    {UINT32_C(1), UINT32_C(3), UINT32_C(0),
     UINT64_C(24), UINT64_C(8), UINT64_C(8)},
};
static const XrtModuleLayoutSpec xrl_state_spec = {
    &xrl_value_image,
    xrl_state_modules, UINT32_C(2), xrl_state_dependencies, UINT32_C(1),
    xrl_state_slots, UINT32_C(4), UINT64_C(32), UINT64_C(8)
};

static int64_t xrl_f8(XrtModuleState * p0);
static void xrl_f4(XrtModuleState * p0);
static void xrl_f3(XrtModuleState * p0);
static int64_t xrl_f7(void);
static int64_t xrl_f8(XrtModuleState * p0) {
    int64_t v2;
    (void)&v2;
    uint64_t v3;
    (void)&v3;
    (void)p0;
    goto bb1;
bb1: ;
    xrt_module_require(xrt_module_begin(p0, UINT32_C(1)), UINT32_C(0));
    xrl_f4(p0);
    xrt_module_require(xrt_module_ready(p0, UINT32_C(1)), UINT32_C(0));
    xrt_module_require(xrt_module_begin(p0, UINT32_C(0)), UINT32_C(0));
    xrl_f3(p0);
    xrt_module_require(xrt_module_ready(p0, UINT32_C(0)), UINT32_C(0));
    v2 = xrl_f7();
    return v2;
}

static void xrl_f4(XrtModuleState * p0) {
    int64_t v2;
    (void)&v2;
    int64_t v3;
    (void)&v3;
    int64_t v4;
    (void)&v4;
    uint64_t v5;
    (void)&v5;
    (void)p0;
    goto bb1;
bb1: ;
    v2 = (int64_t)UINT64_C(1000000);
    xrt_module_require(xrt_module_initialize(p0, UINT32_C(1), &v2), UINT32_C(1));
    v3 = (int64_t)UINT64_C(1000);
    xrt_module_require(xrt_module_initialize(p0, UINT32_C(2), &v3), UINT32_C(2));
    v4 = (int64_t)UINT64_C(1000);
    xrt_module_require(xrt_module_initialize(p0, UINT32_C(3), &v4), UINT32_C(3));
    return;
}

typedef struct XrlHeldText { unsigned char *bytes; size_t length, capacity, continuing; } XrlHeldText;
static __declspec(noinline) XrlHeldText xrl_held_text_append(XrtManagedFrame *frame, void *payload,
    XrtManagedHeader **literal, XrlHeldText view, bool dirty) {
    if (!*literal) *literal = xrt_native_literal_borrow(&xrl_literal_set, UINT32_C(2), (const char *)xrl_literal2, 1, UINT32_C(0));
    XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)payload + 0));
    if (dirty) {
        text->length = view.length; text->runes = view.length - view.continuing; text->bytes[view.length] = 0;
        atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed);
    }
    xrt_native_string_append_place((XrtPlace){.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL}, frame, 1, (const XrtStringBacking *)*literal, UINT32_C(0));
    text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)payload + 0));
    return (XrlHeldText){(unsigned char *)text->bytes, text->length, text->capacity, text->length - text->runes};
}
static void xrl_f3(XrtModuleState * p0) {
    @PADCODE@
    XrtManagedRoot *xrl_root = NULL;
    XrtManagedFrame *xrl_frame = NULL;
    void *xrl_payload = NULL;
    (void)xrl_payload;
    (void)&xrl_frame_3;
    unsigned char *xrl_he4 = NULL; size_t xrl_hn4 = 0, xrl_hc4 = 0, xrl_hr4 = 0; bool xrl_hu4 = false, xrl_hd4 = false;
    (void)xrl_he4; (void)xrl_hn4; (void)xrl_hc4; (void)xrl_hr4; (void)xrl_hu4; (void)xrl_hd4;
    (void)&xrl_literal_set;
    XrtManagedHeader *xrl_lit2 = NULL;
    (void)&xrl_lit2;
    int64_t v5;
    (void)&v5;
    int64_t v12;
    (void)&v12;
    XrtModuleRef * v13;
    (void)&v13;
    XrtModuleAccess xrl_access13;
    (void)&xrl_access13;
    XrtModuleRef * v14;
    (void)&v14;
    XrtModuleAccess xrl_access14;
    (void)&xrl_access14;
    int64_t v15;
    (void)&v15;
    int64_t v16;
    (void)&v16;
    int64_t v18;
    (void)&v18;
    int64_t v19;
    (void)&v19;
    int64_t v22;
    (void)&v22;
    int64_t v25;
    (void)&v25;
    int64_t v26;
    (void)&v26;
    int64_t v27;
    (void)&v27;
    int64_t v29;
    (void)&v29;
    int64_t v30;
    (void)&v30;
    XrtModuleRef * v31;
    (void)&v31;
    XrtModuleAccess xrl_access31;
    (void)&xrl_access31;
    int64_t v32;
    (void)&v32;
    int64_t v33;
    (void)&v33;
    int64_t v34;
    (void)&v34;
    XrtModuleRef * v35;
    (void)&v35;
    XrtModuleAccess xrl_access35;
    (void)&xrl_access35;
    uint64_t v36;
    (void)&v36;
    (void)p0;
    goto bb1;
bb1: ;
    v12 = (int64_t)UINT64_C(0);
    v13 = NULL;
    xrt_module_require(xrt_module_construct(p0, UINT32_C(0), &v12, &v13), UINT32_C(4));
    xrt_module_require(xrt_module_reference_cache(v13, &xrl_access13), UINT32_C(4));
    xrt_module_require(xrt_module_publish(v13), UINT32_C(5));
    {
        goto bb2;
    }
bb2: ;
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access14), UINT32_C(6));
    v14 = xrl_access14.reference;
    if ((*xrl_access14.flags & xrl_access14.required_flags) != xrl_access14.required_flags)
        xrt_module_uninitialized(UINT32_C(7));
    memcpy(&v15, xrl_access14.payload, sizeof(v15));
    v16 = (int64_t)UINT64_C(16);
    if (v15 < v16) {
    {
        goto bb3;
    }
    } else {
    {
        goto bb4;
    }
    }
bb3: ;
    {
        goto bb6;
    }
bb6: ;
    v18 = xrt_clock_monotonic_nanos(UINT32_C(8));
    {
        goto bb5;
    }
bb5: ;
    v19 = (int64_t)UINT64_C(4000000);
    {
        goto bb8;
    }
bb8: ;
    if (!xrl_frame) {
        xrl_root = xrt_native_managed_root(UINT32_C(9));
        XrtManagedStatus status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_3, &xrl_frame, &xrl_payload);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(9));
    }
    xrt_native_literal_keep(xrl_frame, 0, &xrl_literal_set, UINT32_C(1), (const char *)xrl_literal1, 0, UINT32_C(9));
    if (!xrl_frame) {
        xrl_root = xrt_native_managed_root(UINT32_C(0));
        XrtManagedStatus status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_3, &xrl_frame, &xrl_payload);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(0));
    }
    { XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0));
      xrl_he4 = (unsigned char *)text->bytes; xrl_hn4 = text->length; xrl_hc4 = text->capacity; xrl_hr4 = text->length - text->runes; }
    xrl_hd4 = false;
    xrl_hu4 = atomic_load_explicit(&((XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0)))->managed.references, memory_order_relaxed) == 1;
    v22 = (int64_t)UINT64_C(0);
    {
        int64_t v38 = v22;
        v5 = v38;
        goto bb9;
    }
bb9: ;
    if (v5 < v19) {
    {
        goto bb12;
    }
    } else {
    {
        goto bb13;
    }
    }
bb12: ;
    {
        goto bb10;
    }
bb10: ;
    if (!(xrl_hu4 && UINT64_C(1) < xrl_hc4 - xrl_hn4)) goto xrl_cold1;
    memcpy(xrl_he4 + xrl_hn4, xrl_literal2, 1);
    xrl_hn4 += 1;
xrl_warm1: ;
    xrl_hd4 = true;
    xrl_hu4 = true;
    v25 = (int64_t)UINT64_C(1);
    v36 = ((uint64_t)v5 + (uint64_t)v25) & UINT64_C(18446744073709551615);
    memcpy(&v26, &v36, sizeof(v26));
    {
        int64_t v38 = v26;
        v5 = v38;
        goto bb9;
    }
bb13: ;
    {
        goto bb11;
    }
bb11: ;
    v27 = (int64_t)(xrl_hn4 - xrl_hr4);
    if (!xrl_frame) {
        xrl_root = xrt_native_managed_root(UINT32_C(0));
        XrtManagedStatus status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_3, &xrl_frame, &xrl_payload);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(0));
    }
    if (xrl_hd4) { XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0));
      text->length = xrl_hn4; text->runes = xrl_hn4 - xrl_hr4; text->bytes[xrl_hn4] = 0;
      atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed); xrl_hd4 = false; }
    { XrtManagedStatus status = xrt_managed_slot_drop(xrl_frame, 0);
      if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(15)); }
    {
        goto bb7;
    }
bb7: ;
    {
        goto bb15;
    }
bb15: ;
    v29 = xrt_clock_monotonic_nanos(UINT32_C(24));
    {
        goto bb14;
    }
bb14: ;
    xrt_print_i64(v27, UINT32_C(18));
    v36 = ((uint64_t)v29 - (uint64_t)v18) & UINT64_C(18446744073709551615);
    memcpy(&v30, &v36, sizeof(v30));
    xrt_print_i64(v30, UINT32_C(19));
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access31), UINT32_C(20));
    v31 = xrl_access31.reference;
    if ((*xrl_access31.flags & xrl_access31.required_flags) != xrl_access31.required_flags)
        xrt_module_uninitialized(UINT32_C(21));
    memcpy(&v32, xrl_access31.payload, sizeof(v32));
    v33 = (int64_t)UINT64_C(1);
    v36 = ((uint64_t)v32 + (uint64_t)v33) & UINT64_C(18446744073709551615);
    memcpy(&v34, &v36, sizeof(v34));
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access35), UINT32_C(22));
    v35 = xrl_access35.reference;
    if ((*xrl_access35.flags & xrl_access35.required_flags) != xrl_access35.required_flags)
        xrt_module_uninitialized(UINT32_C(23));
    *(int64_t *)xrl_access35.payload = v34;
    {
        goto bb2;
    }
bb4: ;
    if (xrl_frame) { XrtManagedStatus status = xrt_managed_frame_leave(xrl_root, xrl_frame);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(0)); }
    return;
xrl_cold1: ;
    { XrlHeldText xrl_view = xrl_held_text_append(xrl_frame, xrl_payload, &xrl_lit2,
        (XrlHeldText){xrl_he4, xrl_hn4, xrl_hc4, xrl_hr4}, xrl_hd4);
      xrl_he4 = xrl_view.bytes; xrl_hn4 = xrl_view.length; xrl_hc4 = xrl_view.capacity; xrl_hr4 = xrl_view.continuing; }
    xrl_hd4 = false;
    goto xrl_warm1;
}

static int64_t xrl_f7(void) {
    int64_t v1;
    (void)&v1;
    uint64_t v2;
    (void)&v2;
    goto bb1;
bb1: ;
    v1 = (int64_t)UINT64_C(0);
    return v1;
}

static void xrl_invoke(void *context, XrtModuleState *state) {
    *(int64_t *)context = xrl_f8(state);
}

int64_t xray_lir_entry(void) {
    int64_t result = {0};
    xrt_run_standalone_state(&xrt_standalone_source_map, xrl_invoke, &result, &xrl_state_spec);
    return result;
}


static int xrl_reject_options(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) break;
        if (strncmp(argv[i], "--", 2) != 0) continue;
        if (strncmp(argv[i], "--sandbox", 9) == 0
                && (argv[i][9] == '\0' || argv[i][9] == '=')) {
            fputs("error: --sandbox is not available in a generated program\n",
                stderr);
            fprintf(stderr, "Usage: %s\n", argv[0]);
            return 3;
        }
        fprintf(stderr, "error: unknown option %s\n", argv[i]);
        fprintf(stderr, "Usage: %s\n", argv[0]);
        return 2;
    }
    return 0;
}
int main(int argc, char **argv) {
    int rejected = xrl_reject_options(argc, argv);
    if (rejected) return rejected;
    (void)xray_lir_entry();
    return 0;
}
