/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * header_values.c - A C client of the installed headers that makes managed values
 */
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "xray_native_map.h"
#include "xray_native_place.h"
#include <string.h>
#define REQUIRE(call) do { if ((call) != XRT_MANAGED_OK) return 0; } while (0)
/* A producer's owner lands in its home field of the Frame payload. */
#define KEEP(slot, call) do { XrtManagedHeader *made = (call); if (!made) return 0; \
    xrt_managed_home_store(&homes[slot], made); } while (0)
#define OWNER(slot) ((slot) * sizeof(XrtManagedHeader *))
int xray_header_values(void) {
    static const size_t offsets[8] = {OWNER(0), OWNER(1), OWNER(2), OWNER(3), OWNER(4), OWNER(5), OWNER(6), OWNER(7)};
    static const XrtManagedFrameSpec spec = {.slot_count=8, .payload_size=OWNER(8),
        .payload_alignment=_Alignof(XrtManagedHeader *), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    REQUIRE(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    XrtManagedHeader **homes = payload;
    KEEP(0, xrt_native_string_create("head", 4, 0));
    KEEP(1, xrt_native_string_i64_create(xrt_exec_boundary(), 7, 0));
    KEEP(2, xrt_native_string_concat_create(xrt_exec_boundary(), homes[0], homes[1], 0));
    XrtPlace source = {frame, 2, NULL, XRT_PLACE_NONNULL};
    XrtPlace copied = {frame, 3, NULL, XRT_PLACE_NULLABLE};
    XrtPlace moved = {frame, 4, NULL, XRT_PLACE_NULLABLE};
    REQUIRE(xrt_place_copy_replace(copied, source, NULL));
    REQUIRE(xrt_place_move_replace(moved, copied, NULL));
    const XrtStringBacking *text = (const XrtStringBacking *)homes[4];
    if (homes[3] || !text || text->length != 5 || memcmp(text->bytes, "head7", 5)) return 0;
    xrt_managed_home_clear(&homes[4]);
    const XrtMapInput input = {NULL, NULL, 0};
    KEEP(5, xrt_native_map_create(&input, 0));
    KEEP(6, xrt_native_string_create("key", 3, 0));
    const XrtStringBacking *key_value = (const XrtStringBacking *)homes[6];
    XrtPlace binding = {frame, 5, NULL, XRT_PLACE_NONNULL};
    const XrtMapUpdate update = {XRT_MAP_UPDATE_SET, key_value, 42};
    bool removed = false;
    xrt_native_map_update_place(binding, &update, &removed, 0);
    const XrtManagedHeader *map = homes[5];
    int64_t value = 0;
    if (removed || ((const XrtMapBacking *)map)->length != 1 ||
        !xrt_native_map_get(map, key_value, &value, 0) || value != 42 ||
        xrt_native_map_index(map, key_value, 0) != 42) return 0;
    REQUIRE(xrt_managed_frame_leave(root, frame));
    return 1;
}
