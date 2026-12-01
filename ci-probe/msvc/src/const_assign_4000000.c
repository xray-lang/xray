#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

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
    UINT64_C(16),
    UINT64_C(24),
};
static const XrtManagedFrameSpec xrl_frame_3 = {.slot_count=4, .payload_size=32, .payload_alignment=8, .owned_offsets=xrl_owners_3};
static const XrtSourceLocation xrl_locations[] = {
    { "stdlib/time/time.xr", 83, UINT32_C(13), UINT32_C(7), UINT32_C(13), UINT32_C(22) },
    { "stdlib/time/time.xr", 83, UINT32_C(14), UINT32_C(7), UINT32_C(14), UINT32_C(22) },
    { "stdlib/time/time.xr", 83, UINT32_C(15), UINT32_C(7), UINT32_C(15), UINT32_C(24) },
    { "const_assign_4000000.xr", 143, UINT32_C(9), UINT32_C(5), UINT32_C(9), UINT32_C(10) },
    { "const_assign_4000000.xr", 143, UINT32_C(9), UINT32_C(5), UINT32_C(9), UINT32_C(10) },
    { "const_assign_4000000.xr", 143, UINT32_C(10), UINT32_C(1), UINT32_C(17), UINT32_C(2) },
    { "const_assign_4000000.xr", 143, UINT32_C(10), UINT32_C(1), UINT32_C(17), UINT32_C(2) },
    { "stdlib/time/time.xr", 83, UINT32_C(40), UINT32_C(5), UINT32_C(40), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(3), UINT32_C(9), UINT32_C(3), UINT32_C(13) },
    { "const_assign_4000000.xr", 143, UINT32_C(4), UINT32_C(11), UINT32_C(4), UINT32_C(17) },
    { "const_assign_4000000.xr", 143, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(42) },
    { "const_assign_4000000.xr", 143, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(42) },
    { "const_assign_4000000.xr", 143, UINT32_C(7), UINT32_C(5), UINT32_C(7), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(7), UINT32_C(5), UINT32_C(7), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(42) },
    { "const_assign_4000000.xr", 143, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(42) },
    { "const_assign_4000000.xr", 143, UINT32_C(6), UINT32_C(5), UINT32_C(6), UINT32_C(42) },
    { "const_assign_4000000.xr", 143, UINT32_C(14), UINT32_C(5), UINT32_C(14), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(15), UINT32_C(5), UINT32_C(15), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(16), UINT32_C(5), UINT32_C(16), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(16), UINT32_C(5), UINT32_C(16), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(16), UINT32_C(5), UINT32_C(16), UINT32_C(5) },
    { "const_assign_4000000.xr", 143, UINT32_C(16), UINT32_C(5), UINT32_C(16), UINT32_C(5) },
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

static void xrl_f3(XrtModuleState * p0) {
    XrtManagedRoot *xrl_root = NULL;
    XrtManagedFrame *xrl_frame = NULL;
    void *xrl_payload = NULL;
    (void)xrl_payload;
    (void)&xrl_frame_3;
    unsigned char *xrl_he4 = NULL; size_t xrl_hn4 = 0, xrl_hc4 = 0, xrl_hr4 = 0; bool xrl_hu4 = false, xrl_hd4 = false;
    (void)xrl_he4; (void)xrl_hn4; (void)xrl_hc4; (void)xrl_hr4; (void)xrl_hu4; (void)xrl_hd4;
    bool xrl_mm0 = false; const unsigned char *xrl_sb0 = NULL; size_t xrl_sn0 = 0, xrl_sr0 = 0; uint64_t xrl_sw0[2] = {0, 0}; (void)xrl_mm0; (void)xrl_sb0; (void)xrl_sn0; (void)xrl_sr0; (void)xrl_sw0;
    (void)&xrl_literal_set;
    int64_t v5;
    (void)&v5;
    int64_t v16;
    (void)&v16;
    XrtModuleRef * v17;
    (void)&v17;
    XrtModuleAccess xrl_access17;
    (void)&xrl_access17;
    XrtModuleRef * v18;
    (void)&v18;
    XrtModuleAccess xrl_access18;
    (void)&xrl_access18;
    int64_t v19;
    (void)&v19;
    int64_t v20;
    (void)&v20;
    int64_t v22;
    (void)&v22;
    int64_t v23;
    (void)&v23;
    int64_t v27;
    (void)&v27;
    int64_t v29;
    (void)&v29;
    int64_t v30;
    (void)&v30;
    int64_t v31;
    (void)&v31;
    int64_t v33;
    (void)&v33;
    int64_t v34;
    (void)&v34;
    XrtModuleRef * v35;
    (void)&v35;
    XrtModuleAccess xrl_access35;
    (void)&xrl_access35;
    int64_t v36;
    (void)&v36;
    int64_t v37;
    (void)&v37;
    int64_t v38;
    (void)&v38;
    XrtModuleRef * v39;
    (void)&v39;
    XrtModuleAccess xrl_access39;
    (void)&xrl_access39;
    uint64_t v40;
    (void)&v40;
    (void)p0;
    goto bb1;
bb1: ;
    v16 = (int64_t)UINT64_C(0);
    v17 = NULL;
    xrt_module_require(xrt_module_construct(p0, UINT32_C(0), &v16, &v17), UINT32_C(4));
    xrt_module_require(xrt_module_reference_cache(v17, &xrl_access17), UINT32_C(4));
    xrt_module_require(xrt_module_publish(v17), UINT32_C(5));
    {
        goto bb2;
    }
bb2: ;
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access18), UINT32_C(6));
    v18 = xrl_access18.reference;
    if ((*xrl_access18.flags & xrl_access18.required_flags) != xrl_access18.required_flags)
        xrt_module_uninitialized(UINT32_C(7));
    memcpy(&v19, xrl_access18.payload, sizeof(v19));
    v20 = (int64_t)UINT64_C(16);
    if (v19 < v20) {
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
    v22 = xrt_clock_monotonic_nanos(UINT32_C(8));
    {
        goto bb5;
    }
bb5: ;
    v23 = (int64_t)UINT64_C(4000000);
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
    if (!xrl_frame) {
        xrl_root = xrt_native_managed_root(UINT32_C(10));
        XrtManagedStatus status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_3, &xrl_frame, &xrl_payload);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(10));
    }
    xrt_native_literal_keep(xrl_frame, 1, &xrl_literal_set, UINT32_C(2), (const char *)xrl_literal2, 1, UINT32_C(10));
    v27 = (int64_t)UINT64_C(0);
    {
        int64_t v42 = v27;
        v5 = v42;
    xrl_mm0 = false;
        goto bb9;
    }
bb9: ;
    if (v5 < v23) {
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
    v29 = (int64_t)UINT64_C(1);
    v40 = ((uint64_t)v5 + (uint64_t)v29) & UINT64_C(18446744073709551615);
    memcpy(&v30, &v40, sizeof(v30));
    {
        int64_t v42 = v30;
        v5 = v42;
        goto bb9;
    }
bb13: ;
    { XrtManagedStatus status = xrt_managed_slot_drop(xrl_frame, 1);
      if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(16)); }
    {
        goto bb11;
    }
bb11: ;
    v31 = (int64_t)(xrl_hn4 - xrl_hr4);
    if (!xrl_frame) {
        xrl_root = xrt_native_managed_root(UINT32_C(0));
        XrtManagedStatus status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_3, &xrl_frame, &xrl_payload);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(0));
    }
    if (xrl_hd4) { XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0));
      text->length = xrl_hn4; text->runes = xrl_hn4 - xrl_hr4; text->bytes[xrl_hn4] = 0;
      atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed); xrl_hd4 = false; }
    { XrtManagedStatus status = xrt_managed_slot_drop(xrl_frame, 0);
      if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(14)); }
    {
        goto bb7;
    }
bb7: ;
    {
        goto bb15;
    }
bb15: ;
    v33 = xrt_clock_monotonic_nanos(UINT32_C(24));
    {
        goto bb14;
    }
bb14: ;
    xrt_print_i64(v31, UINT32_C(18));
    v40 = ((uint64_t)v33 - (uint64_t)v22) & UINT64_C(18446744073709551615);
    memcpy(&v34, &v40, sizeof(v34));
    xrt_print_i64(v34, UINT32_C(19));
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access35), UINT32_C(20));
    v35 = xrl_access35.reference;
    if ((*xrl_access35.flags & xrl_access35.required_flags) != xrl_access35.required_flags)
        xrt_module_uninitialized(UINT32_C(21));
    memcpy(&v36, xrl_access35.payload, sizeof(v36));
    v37 = (int64_t)UINT64_C(1);
    v40 = ((uint64_t)v36 + (uint64_t)v37) & UINT64_C(18446744073709551615);
    memcpy(&v38, &v40, sizeof(v38));
    xrt_module_require(xrt_module_cache(p0, UINT32_C(0), &xrl_access39), UINT32_C(22));
    v39 = xrl_access39.reference;
    if ((*xrl_access39.flags & xrl_access39.required_flags) != xrl_access39.required_flags)
        xrt_module_uninitialized(UINT32_C(23));
    *(int64_t *)xrl_access39.payload = v38;
    {
        goto bb2;
    }
bb4: ;
    if (xrl_frame) { XrtManagedStatus status = xrt_managed_frame_leave(xrl_root, xrl_frame);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(0)); }
    return;
xrl_cold1: ;
    if (xrl_hd4) { XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0));
      text->length = xrl_hn4; text->runes = xrl_hn4 - xrl_hr4; text->bytes[xrl_hn4] = 0;
      atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed); xrl_hd4 = false; }
    xrt_native_string_append_place((XrtPlace){.frame=xrl_frame, .slot=0, .nulls=XRT_PLACE_NONNULL}, xrl_frame, 2, (const XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 8)), UINT32_C(0));
    { XrtStringBacking *text = (XrtStringBacking *)(*(XrlValue_4 *)((unsigned char *)xrl_payload + 0));
      xrl_he4 = (unsigned char *)text->bytes; xrl_hn4 = text->length; xrl_hc4 = text->capacity; xrl_hr4 = text->length - text->runes; }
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
