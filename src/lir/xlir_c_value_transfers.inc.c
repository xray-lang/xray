/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_value_transfers.inc.c - Ordinary C around shared stable ownership homes
 *
 * KEY CONCEPT:
 *   Copied final ownership events select copies or moves. Common homes supply real
 *   owner and temporary positions; publication changes only non-owner bytes.
 */
typedef struct LirCEdgeEvents {
    const XrLirValueHomes *homes;
    size_t *index, capacity;
} LirCEdgeEvents;
static size_t c_edge_event_hash(uint32_t block, uint32_t edge, uint32_t target) {
    uint64_t key = ((uint64_t)block << 32) | edge;
    key ^= (uint64_t)target * UINT64_C(0x9e3779b97f4a7c15);
    return (size_t)(key ^ (key >> 29));
}
static void c_edge_events_prepare(LirC *c, const XrLirValueHomes *homes, LirCEdgeEvents *events) {
    if (!c_request_poll(c)) return;
    events->homes = homes;
    size_t count = 0;
    for (size_t i = 0; i < homes->event_count && c_request_poll(c); ++i)
        count += homes->events[i].kind == XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER;
    size_t capacity = 2;
    while (capacity / 2 < count) {
        if (capacity > SIZE_MAX / 2) {
            c_error(c, XR_LIR_C_OVERFLOW, "C edge event inventory exceeds machine capacity");
            return;
        }
        capacity *= 2;
    }
    void *index = NULL;
    if (!c_request_poll(c)) return;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, capacity, sizeof(size_t), &index))) return;
    events->index = index; events->capacity = capacity;
    for (size_t i = 0; i < homes->event_count && c_request_poll(c); ++i) {
        const XrLirHomeEvent *event = &homes->events[i];
        if (event->kind != XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER) continue;
        size_t at = c_edge_event_hash(event->block, event->edge, event->target) & (capacity - 1);
        while (events->index[at]) at = (at + 1) & (capacity - 1);
        events->index[at] = i + 1;
    }
}
static bool c_edge_event(const LirCEdgeEvents *events, const XrLirHomeEdge *edge,
    XrLirHomeTransfer transfer) {
    size_t at = c_edge_event_hash(edge->block, edge->edge, transfer.target) & (events->capacity - 1);
    while (events->index[at]) {
        const XrLirHomeEvent *event = &events->homes->events[events->index[at] - 1];
        if (event->block == edge->block && event->edge == edge->edge && event->target == transfer.target)
            return event->source == transfer.source && event->target_block == edge->target_block &&
                event->transfer_mode == transfer.transfer_mode && event->hold_transfer_mode == transfer.hold_transfer_mode;
        at = (at + 1) & (events->capacity - 1);
    }
    return false;
}
static void c_value_frame(LirC *c, const XrLirValueHomes *homes) {
    if (!homes->owned_frame_needed) return;
    uint32_t function = homes->source_function;
    if (homes->frame.slot_count) {
        c_format(c, "static const size_t xrl_owners_%" PRIu32 "[] = {\n", function);
        for (size_t i = 0; i < homes->frame.slot_count && c_request_poll(c); ++i) {
            if (homes->frame.owned_offsets[i] == SIZE_MAX) c_text(c, "    SIZE_MAX,\n");
            else c_format(c, "    UINT64_C(%" PRIu64 "),\n", (uint64_t)homes->frame.owned_offsets[i]);
        }
        c_text(c, "};\n");
    }
    /* Each value home names the generated drop of its type, so the spec is
     * a static constant and entering the frame resolves no plan. */
    if (homes->frame.value_home_count) {
        c_format(c, "static const XrtManagedValueHome xrl_value_homes_%" PRIu32 "[] = {\n", function);
        for (size_t i = 0; i < homes->frame.value_home_count && c_request_poll(c); ++i)
            c_value_home_row(c, homes->value_home_types[i], homes->frame.value_homes[i].offset,
                homes->frame.value_homes[i].size);
        c_text(c, "};\n");
    }
    c_format(c, "static const XrtManagedFrameSpec xrl_frame_%" PRIu32 " = {.slot_count=%zu, .payload_size=%zu, "
        ".payload_alignment=%zu", function, homes->frame.slot_count, homes->frame.payload_size,
        homes->frame.payload_alignment);
    if (homes->frame.slot_count) c_format(c, ", .owned_offsets=xrl_owners_%" PRIu32, function);
    if (homes->frame.value_home_count)
        c_format(c, ", .value_homes=xrl_value_homes_%" PRIu32 ", .value_home_count=%zu, "
            ".value_drop=xrl_value_home_drop", function, homes->frame.value_home_count);
    c_text(c, "};\n");

}
static const XrLirHomeWorkspace *c_value_borrow_stage(LirC *c, const XrLirValueHomes *homes,
    XrLirHomeTransfer transfer, const XrLirHomeEdge *edge) {
    const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
    if (source->view_storage) return c_view_borrow_stage(c, homes, transfer, edge);
    if (transfer.borrowed_owner_workspace < homes->workspace_count && source->type &&
        source->type <= c->value_types->count && c->value_types->rows[source->type - 1].spec.kind == XRT_VALUE_SET_I64) {
        const XrLirHomeWorkspace *stage = &homes->workspaces[transfer.borrowed_owner_workspace];
        if (!source->parameter || source->cell_transport || source->transport || source->owner_count != 1 ||
            source->offset != SIZE_MAX || source->first_owner != SIZE_MAX ||
            source->temporary_offset != SIZE_MAX || source->temporary_first_owner != SIZE_MAX ||
            target->parameter || target->cell_transport || target->transport || target->view_storage ||
            target->owner_count != 1 || source->type != target->type ||
            target->offset == SIZE_MAX || target->temporary_offset == SIZE_MAX ||
            transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY ||
            transfer.hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE ||
            transfer.source_storage != XR_LIR_SLICE_STORAGE_NONE || transfer.source_workspace || transfer.target_workspace ||
            stage->kind != XR_LIR_HOME_WORKSPACE_HEADER_BORROW_STAGE || stage->type != target->type ||
            stage->value != transfer.source || stage->block != edge->block || !stage->instruction ||
            !homes->frame.owned_offsets || stage->first_owner >= homes->frame.slot_count ||
            target->first_owner >= homes->frame.slot_count || target->temporary_first_owner >= homes->frame.slot_count ||
            stage->first_owner == target->first_owner || stage->first_owner == target->temporary_first_owner ||
            stage->offset % _Alignof(XrtManagedHeader *) || stage->offset > homes->frame.payload_size ||
            sizeof(XrtManagedHeader *) > homes->frame.payload_size - stage->offset ||
            homes->frame.owned_offsets[stage->first_owner] != stage->offset ||
            stage->temporary_offset != SIZE_MAX || stage->temporary_first_owner != SIZE_MAX) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Set edge lost its actual borrowed Header staging contract"); return NULL;
        }
        return stage;
    }
    if (transfer.borrowed_owner_workspace >= homes->workspace_count || source->cell_transport != XR_LIR_CELL_TRANSPORT_BORROW ||
        !source->parameter || source->owner_count || target->cell_transport != XR_LIR_CELL_TRANSPORT_OWNED ||
        target->owner_count != 1 || source->type != target->type || transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Cell edge lost its borrowed-source staging contract"); return NULL;
    }
    const XrLirHomeWorkspace *stage = &homes->workspaces[transfer.borrowed_owner_workspace];
    if (!target->type || target->type > c->value_types->count ||
        c->value_types->rows[target->type - 1].spec.kind != XRT_VALUE_CELL ||
        !source->cell_payload_type || source->cell_payload_type != target->cell_payload_type) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Cell edge stage lost its same-image identity plan"); return NULL;
    }
    if (stage->kind != XR_LIR_HOME_WORKSPACE_CELL_BORROW_STAGE || stage->type != target->type || stage->value != transfer.source ||
        stage->block != edge->block || !stage->instruction ||
        stage->first_owner >= homes->frame.slot_count || stage->first_owner == target->first_owner ||
        stage->first_owner == target->temporary_first_owner || homes->frame.owned_offsets[stage->first_owner] != stage->offset ||
        stage->temporary_offset != SIZE_MAX || stage->temporary_first_owner != SIZE_MAX) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Cell edge stage is not a distinct real owner"); return NULL;
    }
    return stage;
}
/* A transfer into a frame value home: its owners follow the sum tag. The
 * ownership plan only moves such values along edges (no borrowed formal of a
 * sum type is ever copied there). */
static bool c_value_edge_dynamic(const XrLirValueHomes *homes, XrLirHomeTransfer transfer) {
    return homes->values[transfer.target].value_home != 0;
}
static size_t c_value_edge_dynamic_count(const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    size_t count = 0;
    for (size_t i = 0; i < edge->count; ++i) count += c_value_edge_dynamic(homes, homes->transfers[edge->first + i]);
    return count;
}
/* One owner pointer an edge row carries into a frame slot: a Header leaf of
 * a framed owner value, or the keeper of a Slice view. A borrowed formal's
 * owner is read through its parameter and always copied. */
typedef struct LirCEdgeLeaf {
    size_t target, source;
    bool copy, borrowed, view;
} LirCEdgeLeaf;
static bool c_value_edge_slot(LirC *c, const XrLirValueHomes *homes, size_t slot, size_t *offset) {
    if (!homes->frame.owned_offsets || slot >= homes->frame.slot_count || homes->frame.owned_offsets[slot] == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "edge owner row is not a frame slot"); return false;
    }
    *offset = homes->frame.owned_offsets[slot];
    return true;
}
static bool c_value_edge_view(const XrLirValueHomes *homes, XrLirHomeTransfer transfer) {
    const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
    return target->view_workspace || source->view_workspace || transfer.source_workspace || transfer.target_workspace;
}
/* Leaf n of row i, or false once the row has no more leaves (or on error). */
static bool c_value_edge_leaf(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge,
    size_t i, size_t n, LirCEdgeLeaf *leaf) {
    XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
    const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
    bool borrowed = transfer.borrowed_owner_workspace != SIZE_MAX;
    *leaf = (LirCEdgeLeaf){.borrowed=borrowed};
    if (c_value_edge_view(homes, transfer)) {
        if (n || !transfer.target_workspace) return false;
        if (target->owner_count || target->value_home) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Slice edge row also names owner leaves"); return false;
        }
        const XrLirHomeWorkspace *to = c_view_workspace(c, homes, transfer.target_workspace);
        if (!to || !c_value_edge_slot(c, homes, to->first_owner, &leaf->target)) return false;
        leaf->view = true;
        if (borrowed) {
            if (!c_value_borrow_stage(c, homes, transfer, edge)) return false;
            leaf->copy = true;
            return true;
        }
        const XrLirHomeWorkspace *from = c_view_workspace(c, homes, transfer.source_workspace);
        if (!from || !c_value_edge_slot(c, homes, from->first_owner, &leaf->source)) return false;
        leaf->copy = transfer.hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY;
        return true;
    }
    if (target->value_home || n >= target->owner_count) return false;
    if (!c_value_edge_slot(c, homes, target->first_owner + n, &leaf->target)) return false;
    if (borrowed) {
        if (target->owner_count != 1 || target->byte_count || !c_value_borrow_stage(c, homes, transfer, edge)) {
            if (c_request_poll(c)) c_error(c, XR_LIR_C_INVALID_LIR, "borrowed edge row lost its one Header owner");
            return false;
        }
        leaf->copy = true;
        return true;
    }
    if (!c_value_edge_slot(c, homes, source->first_owner + n, &leaf->source)) return false;
    leaf->copy = transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY;
    return true;
}
static void c_value_edge_leaf_source(LirC *c, const LirCEdgeLeaf *leaf, size_t row) {
    if (!leaf->borrowed) c_format(c, "*(XrtManagedHeader **)(xrl_bytes + %zu)", leaf->source);
    else if (leaf->view) c_format(c, "(source_%zu ? (XrtManagedHeader *)source_%zu->owner : NULL)", row, row);
    else c_format(c, "(borrowed_%zu ? *borrowed_%zu : NULL)", row, row);
}
static void c_value_edge_release(LirC *c, size_t copies) {
    for (size_t k = copies; k && c_request_poll(c); --k)
        c_format(c, " if (xrl_copy_%zu) xrt_managed_drop(xrl_copy_%zu);", k - 1, k - 1);
}
/* The bytes a row publishes outside its owner pointers: the non-owner spans
 * of an owner value or a view, or a whole sum value home. Phase 0 reads them,
 * 1 clears a moved source and 3 writes the target. */
static void c_value_edge_bytes(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge, size_t i, int phase) {
    XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
    const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
    if (target->value_home) {
        if (phase == 0)
            c_format(c, "    unsigned char xrl_row_%zu[%zu];\n    memcpy(xrl_row_%zu, xrl_bytes + %zu, %zu);\n",
                i, target->size, i, source->offset, target->size);
        else if (phase == 1) c_format(c, "    memset(xrl_bytes + %zu, 0, %zu);\n", source->offset, target->size);
        else if (phase == 3) c_format(c, "    memcpy(xrl_bytes + %zu, xrl_row_%zu, %zu);\n", target->offset, i, target->size);
        return;
    }
    if (!target->byte_count) return;
    bool clear = (source->owner_count && transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE) ||
        (source->view_workspace && transfer.hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE);
    if (phase == 0) c_format(c, "    unsigned char xrl_row_%zu[%zu];\n", i, target->size);
    for (size_t j = 0; j < target->byte_count && c_request_poll(c); ++j) {
        XrLirHomeBytes bytes = homes->bytes[target->first_bytes + j];
        if (phase == 0) {
            c_format(c, "    memcpy(xrl_row_%zu + %zu, ", i, bytes.offset);
            if (source->owner_count) c_format(c, "xrl_bytes + %zu", source->offset + bytes.offset);
            else c_format(c, "(const unsigned char *)source_%zu + %zu", i, bytes.offset);
            c_format(c, ", %zu);\n", bytes.size);
        } else if (phase == 1 && clear) {
            c_format(c, "    memset(xrl_bytes + %zu, 0, %zu);\n", source->offset + bytes.offset, bytes.size);
        } else if (phase == 3) {
            c_text(c, "    memcpy(");
            if (target->owner_count) c_format(c, "xrl_bytes + %zu", target->offset + bytes.offset);
            else c_format(c, "(unsigned char *)destination_%zu + %zu", i, bytes.offset);
            c_format(c, ", xrl_row_%zu + %zu, %zu);\n", i, bytes.offset, bytes.size);
        }
    }
}
static size_t c_value_edge_owners(LirC *c, const XrLirValueHomes *homes,
    const LirCEdgeEvents *events, const XrLirHomeEdge *edge) {
    size_t count = 0;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        const XrLirValueHome *target = &homes->values[transfer.target];
        const XrLirValueHome *source = &homes->values[transfer.source];
        if (target->view_workspace || source->view_workspace || transfer.source_workspace || transfer.target_workspace) {
            if (source->type != target->type || transfer.source_workspace != source->view_workspace ||
                transfer.target_workspace != target->view_workspace ||
                transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
                (transfer.hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY &&
                 transfer.hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) ||
                !c_edge_event(events, edge, transfer) ||
                transfer.source_storage != source->view_storage ||
                !c_view_value_valid(c, homes, transfer.source) || !c_view_value_workspace(c, homes, transfer.target) ||
                (source->view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL &&
                    !c_value_borrow_stage(c, homes, transfer, edge))) {
                c_error(c, XR_LIR_C_INVALID_LIR, "Slice edge lost its separate keeper transfer event"); return 0;
            }
            if (count == SIZE_MAX) {
                c_error(c, XR_LIR_C_OVERFLOW, "C edge keeper inventory exceeds machine capacity"); return 0;
            }
            ++count;
            continue;
        }
        if (!target->owner_count) continue;
        if (!c_edge_event(events, edge, transfer)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "owned C edge has no matching final ownership event");
            return 0;
        }
        bool staged = transfer.borrowed_owner_workspace != SIZE_MAX;
        if (staged && !c_value_borrow_stage(c,homes,transfer,edge)) return 0;
        if ((!staged && source->owner_count != target->owner_count) ||
            (transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY &&
             transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "owned C edge requires exact source leaves and a final transfer mode");
            return 0;
        }
        if (target->owner_count > SIZE_MAX - count) {
            c_error(c, XR_LIR_C_OVERFLOW, "C edge owner inventory exceeds machine capacity");
            return 0;
        }
        count += target->owner_count;
    }
    return count;
}
static void c_value_edge_parameters(LirC *c, const XrLirValueHomes *homes,
    const XrLirHomeEdge *edge, bool managed) {
    bool first = !managed;
    if (managed) c_text(c, "XrtManagedFrame *frame, void *payload, const XrtPlacePublication *scalars");
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        const XrLirValueHome *target = &homes->values[transfer.target];
        if (c_value_edge_dynamic(homes, transfer)) continue;
        if (transfer.borrowed_owner_workspace != SIZE_MAX && !target->view_workspace) {
            c_format(c,", const XrlValue_%" PRIu32 " *borrowed_%zu",target->type,i); continue;
        }
        if (target->owner_count) continue;
        c_format(c, "%sXrlValue_%" PRIu32 " *destination_%zu, const XrlValue_%" PRIu32 " *source_%zu",
            first ? "" : ", ", target->type, i, target->type, i);
        first = false;
    }
}
/* Whether this edge itself empties the owner slot at offset, because it
 * moves the slot's owner out, or the value home starting there. */
static bool c_value_edge_vacates(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge,
    size_t offset, bool value_home) {
    LirCEdgeLeaf leaf;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        if (value_home) {
            if (homes->values[transfer.target].value_home && homes->values[transfer.source].offset == offset) return true;
            continue;
        }
        for (size_t n = 0; c_value_edge_leaf(c, homes, edge, i, n, &leaf); ++n)
            if (!leaf.copy && leaf.source == offset) return true;
    }
    return false;
}
/* Paranoid builds check the plan before anything changes: every target this
 * edge does not empty itself must already be empty, so a refused edge leaves
 * the frame exactly as it found it. */
static void c_value_edge_check(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    c_text(c, "    if (!frame || !payload || (scalars && !scalars->publish)) return XRT_MANAGED_ARGUMENT;\n");
    LirCEdgeLeaf leaf;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        const XrLirValueHome *target = &homes->values[homes->transfers[edge->first + i].target];
        if (target->value_home && !c_value_edge_vacates(c, homes, edge, target->offset, true))
            c_format(c, "    for (size_t xrl_n = 0; xrl_n < %zu; ++xrl_n) if (xrl_bytes[%zu + xrl_n]) return XRT_MANAGED_ARGUMENT;\n",
                target->size, target->offset);
        for (size_t n = 0; c_value_edge_leaf(c, homes, edge, i, n, &leaf); ++n)
            if (!c_value_edge_vacates(c, homes, edge, leaf.target, false))
                c_format(c, "    if (*(XrtManagedHeader **)(xrl_bytes + %zu)) return XRT_MANAGED_ARGUMENT;\n", leaf.target);
    }
}
/* A verified plan selects every row: targets are empty, sources are owned and
 * no runtime operation is in flight, so the edge is one parallel move in
 * ordinary C. Copies retain first, the only step that can fail, and release
 * what they took before returning the failure. Every source is read into a
 * local before any source is cleared or any target written, so swaps and self
 * loops need no staging. */
static void c_value_edge_trusted(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    c_text(c, "    unsigned char *xrl_bytes = payload;\n    (void)frame; (void)xrl_bytes;\n");
    if (LIR_C_VALUE_PARANOID) c_value_edge_check(c, homes, edge);
    LirCEdgeLeaf leaf;
    size_t copies = 0;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i)
        for (size_t n = 0; c_value_edge_leaf(c, homes, edge, i, n, &leaf); ++n) {
            if (!leaf.copy) continue;
            c_format(c, "    XrtManagedHeader *xrl_copy_%zu = ", copies);
            c_value_edge_leaf_source(c, &leaf, i);
            c_text(c, ";\n");
            if (leaf.borrowed) {
                c_format(c, "    if (!xrl_copy_%zu) {", copies);
                c_value_edge_release(c, copies);
                c_text(c, " return XRT_MANAGED_ARGUMENT; }\n");
            }
            c_format(c, "    if (xrl_copy_%zu && !xrt_managed_retain(xrl_copy_%zu)) {", copies, copies);
            c_value_edge_release(c, copies);
            c_text(c, " return XRT_MANAGED_REFCOUNT; }\n");
            ++copies;
        }
    size_t moves = 0;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        c_value_edge_bytes(c, homes, edge, i, 0);
        for (size_t n = 0; c_value_edge_leaf(c, homes, edge, i, n, &leaf); ++n) {
            if (leaf.copy) continue;
            c_format(c, "    XrtManagedHeader *xrl_move_%zu = *(XrtManagedHeader **)(xrl_bytes + %zu);\n"
                "    *(XrtManagedHeader **)(xrl_bytes + %zu) = NULL;\n", moves++, leaf.source, leaf.source);
        }
    }
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) c_value_edge_bytes(c, homes, edge, i, 1);
    copies = moves = 0;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        c_value_edge_bytes(c, homes, edge, i, 3);
        for (size_t n = 0; c_value_edge_leaf(c, homes, edge, i, n, &leaf); ++n) {
            if (leaf.copy) c_format(c, "    *(XrtManagedHeader **)(xrl_bytes + %zu) = xrl_copy_%zu;\n", leaf.target, copies++);
            else c_format(c, "    *(XrtManagedHeader **)(xrl_bytes + %zu) = xrl_move_%zu;\n", leaf.target, moves++);
        }
    }
    c_text(c, "    if (scalars) scalars->publish(scalars->context);\n    return XRT_MANAGED_OK;\n}\n");
}
static void c_value_edge(LirC *c, const XrLirValueHomes *homes,
    const LirCEdgeEvents *events, const XrLirHomeEdge *edge) {
    size_t owners = c_value_edge_owners(c, homes, events, edge);
    size_t dynamic = c_value_edge_dynamic_count(homes, edge);
    bool managed = owners != 0 || dynamic != 0;
    uint32_t f = homes->source_function, b = edge->block, e = edge->edge;
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        if (!c_value_edge_dynamic(homes, transfer)) continue;
        const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
        if (source->type != target->type || !source->value_home || target->byte_count ||
            transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
            c_error(c, XR_LIR_C_INVALID_LIR, "value home edge lost its value home source or MOVE"); return;
        }
    }
    c_format(c, "static %s xrl_edge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(", managed ? "XrtManagedStatus" : "void", f, b, e);
    c_value_edge_parameters(c, homes, edge, managed);
    c_text(c, ") {\n");
    if (!managed) {
        for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
            const XrLirValueHome *target = &homes->values[homes->transfers[edge->first + i].target];
            c_format(c, "    XrlValue_%" PRIu32 " temporary_%zu = *source_%zu;\n", target->type, i, i);
        }
        for (size_t i = 0; i < edge->count && c_request_poll(c); ++i)
            c_format(c, "    *destination_%zu = temporary_%zu;\n", i, i);
        c_text(c, "}\n");
        return;
    }
    c_value_edge_trusted(c, homes, edge);
}

static void c_value_landing_type(LirC *c, LirCValueTypes *types, uint32_t type) {
    XR_CHECK(type && type <= types->count, "a managed landing has its common result type");
    if (types->rows[type - 1].landing_declared) return;
    types->rows[type - 1].landing_declared = true;
    c_format(c, "typedef struct XrlLandingValue_%" PRIu32 " {\n", type);
    c_text(c, "    XrtManagedFrame *frame;\n    size_t first_owner, temporary_first_owner;\n");
    c_format(c, "    XrlValue_%" PRIu32 " *destination, *temporary;\n} XrlLandingValue_%" PRIu32 ";\n", type, type);
}
static void c_value_landing(LirC *c, const XrLirValueHomes *homes) {
    c_value_landing_type(c,c->value_types,homes->result_type);
    c_format(c,"typedef XrlLandingValue_%" PRIu32 " XrlLanding_%" PRIu32 ";\n",
        homes->result_type,homes->source_function);
}
static void c_value_returns(LirC *c, const XrLirValueHomes *homes) {
    bool declared = false;
    for (size_t i = 0; i < homes->event_count && c_request_poll(c); ++i) {
        const XrLirHomeEvent *event = &homes->events[i];
        if (event->kind != XR_LIR_OWNERSHIP_RETURN_TRANSFER) continue;
        const XrLirValueHome *source = &homes->values[event->source];
        if (source->view_storage) {
            /* The final return fact proves the loan's actual input origin.
             * Header transport below only preserves that admitted resource. */
            if (source->type != homes->result_type || event->view_operation != XR_LIR_SLICE_OP_RETURN ||
                event->view_storage != source->view_storage || homes->view_result_parameter == UINT32_MAX ||
                event->view_parameter != homes->view_result_parameter ||
                event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
                event->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY ||
                !c_view_value_valid(c, homes, event->source)) {
                c_error(c, XR_LIR_C_INVALID_LIR, "Slice return lost its proven input origin and COPY landing"); return;
            }
            if (!declared) { c_value_landing(c, homes); declared = true; }
            c_format(c, "static XrtManagedStatus xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32,
                homes->source_function, event->block, event->instruction);
            c_format(c, "(XrtManagedRoot *root, XrtManagedFrame *frame, const void *source, XrlLanding_%" PRIu32 " landing) {\n",
                homes->source_function);
            c_text(c, "    const XrtReadonlyWindow *value = source;\n"
                "    if (!value || !value->owner || !landing.frame || !landing.destination || !landing.temporary || (frame && !root))\n"
                "        return XRT_MANAGED_ARGUMENT;\n"
                "    XrtReadonlyWindowBundle incoming = {*value, (XrtManagedHeader *)value->owner};\n"
                "    XrtInlineValueSpec spec = xrt_array_slice_bundle_spec();\n"
                "    XrtManagedStatus status = xrt_inline_value_replace(&(XrtInlineValueHome){landing.frame, landing.destination, landing.temporary, landing.first_owner, landing.temporary_first_owner}, &spec, &incoming);\n"
                "    if (status != XRT_MANAGED_OK) return status;\n"
                "    return frame ? xrt_managed_frame_leave(root, frame) : XRT_MANAGED_OK;\n}\n");
            continue;
        }
        if (source->landing) {
            /* The landing chain returns where it already is; no helper. */
            if (source->type != homes->result_type || event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
                c_error(c, XR_LIR_C_INVALID_LIR, "landing return lost its exact result home"); return;
            }
            if (!declared) { c_value_landing(c, homes); declared = true; }
            continue;
        }
        bool borrowed = event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY &&
            source->type == homes->result_type && !source->owner_count &&
            source->transport == XR_LIR_CALLABLE_TRANSPORT_BORROW;
        if (borrowed) {
            const XrtValuePlanSpec *spec = &c->value_types->rows[source->type - 1].spec;
            if (spec->kind != XRT_VALUE_FUNCTION || spec->owned_count != 1) {
                c_error(c,XR_LIR_C_INVALID_LIR,"borrowed callable return lost its receiving signature"); return;
            }
            if (!declared) { c_value_landing(c,homes); declared = true; }
            c_format(c,"static XrtManagedStatus xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32,
                homes->source_function,event->block,event->instruction);
            c_format(c,"(XrtManagedRoot *root, XrtManagedFrame *frame, void *source, XrlLanding_%" PRIu32 " landing) {\n",homes->source_function);
            c_text(c,"    if (!source || !landing.frame || !landing.destination || !landing.temporary || (frame && !root)) return XRT_MANAGED_ARGUMENT;\n");
            c_text(c,"    XrtManagedStatus status = xrt_inline_value_replace(&(XrtInlineValueHome){landing.frame, landing.destination, landing.temporary, landing.first_owner, landing.temporary_first_owner},\n");
            c_format(c,"        &(XrtInlineValueSpec){%zu, %zu, (const size_t[]){%zu}, 1}, source);\n",spec->size,spec->alignment,spec->owned_offsets[0]);
            c_text(c,"    if (status != XRT_MANAGED_OK) return status;\n    return frame ? xrt_managed_frame_leave(root,frame) : XRT_MANAGED_OK;\n}\n");
            continue;
        }
        if (source->value_home) {
            /* The result moves its bytes into the caller's empty value home
             * before this frame leaves, so leaving releases nothing of it. */
            if (source->type != homes->result_type || event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
                c_error(c, XR_LIR_C_INVALID_LIR, "C return lost its exact value home"); return;
            }
            if (!declared) { c_value_landing(c, homes); declared = true; }
            c_format(c, "static XrtManagedStatus xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32,
                homes->source_function, event->block, event->instruction);
            c_format(c, "(XrtManagedRoot *root, XrtManagedFrame *frame, void *payload, XrlLanding_%" PRIu32 " landing) {\n",
                homes->source_function);
            c_text(c, "    if (!payload || !landing.destination || (frame && !root)) return XRT_MANAGED_ARGUMENT;\n");
            c_format(c, "    unsigned char *value = (unsigned char *)payload + %zu;\n", source->offset);
            c_format(c, "    memcpy(landing.destination, value, %zu);\n    memset(value, 0, %zu);\n", source->size, source->size);
            c_text(c, "    return frame ? xrt_managed_frame_leave(root, frame) : XRT_MANAGED_OK;\n}\n");
            continue;
        }
        if (source->type != homes->result_type || !source->owner_count || source->parameter ||
            event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
            c_error(c, XR_LIR_C_INVALID_LIR, "C return transfer lost its exact owned receiving home");
            return;
        }
        const XrtValuePlanSpec *spec = &c->value_types->rows[source->type - 1].spec;
        if (spec->owned_count != source->owner_count || spec->size != source->size || !homes->frame.owned_offsets) {
            c_error(c, XR_LIR_C_INVALID_LIR, "C return lost its value plan"); return;
        }
        for (size_t leaf = 0; leaf < source->owner_count; ++leaf)
            if (source->first_owner + leaf >= homes->frame.slot_count ||
                homes->frame.owned_offsets[source->first_owner + leaf] != source->offset + spec->owned_offsets[leaf]) {
                c_error(c, XR_LIR_C_INVALID_LIR, "C return owner leaf is not its value's frame slot"); return;
            }
        if (!declared) { c_value_landing(c, homes); declared = true; }
        /* The verified plan leaves the caller's landing empty and this frame
         * owns the result, so the value moves as plain bytes before the frame
         * leaves; leaving then releases nothing of it. */
        c_format(c, "static XrtManagedStatus xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(XrtManagedRoot *root, "
            "XrtManagedFrame *frame, void *payload, XrlLanding_%" PRIu32 " landing) {\n",
            homes->source_function, event->block, event->instruction, homes->source_function);
        if (LIR_C_VALUE_PARANOID) {
            c_text(c, "    if (!root || !frame || !payload || !landing.frame || !landing.destination) return XRT_MANAGED_ARGUMENT;\n");
            for (size_t leaf = 0; leaf < source->owner_count && c_request_poll(c); ++leaf)
                c_format(c, "    if (*(XrtManagedHeader **)((unsigned char *)landing.destination + %zu)) return XRT_MANAGED_ARGUMENT;\n",
                    spec->owned_offsets[leaf]);
        }
        c_format(c, "    unsigned char *value = (unsigned char *)payload + %zu;\n", source->offset);
        c_format(c, "    memcpy(landing.destination, value, %zu);\n    memset(value, 0, %zu);\n", source->size, source->size);
        c_text(c, "    return xrt_managed_frame_leave(root, frame);\n}\n");
    }
}

XR_FUNC XrLirCStatus xr_lir_emit_c_value_transfers(const XrLirCValueTransfersRequest *request,
    XrLirCOutput *output, XrLirCDiagnostic *diagnostic) {
    if (diagnostic) *diagnostic = (XrLirCDiagnostic){0};
    XrLirCRequest common = {0};
    LirC c = {.request=&common, .diagnostic=diagnostic};
    if (!request || !request->layouts || !request->homes || !request->resources || !request->translation_unit ||
        !output || output->bytes || output->length || output->entry_result || output->entry_shape.kind ||
        output->entry_shape.element || output->entry_shape.count || output->entry_layout.size ||
        output->entry_layout.alignment || output->entry_layout.scalar_count || output->entry_layout.managed) {
        c_error(&c, XR_LIR_C_BAD_ARGUMENT, "C value transfers require common homes, plans, resources and empty output");
        return c.status;
    }
    common.resources = request->resources; common.translation_unit = request->translation_unit;
    common.control = request->control;
    const XrLirValueHomes *homes = request->homes;
    c.function.id = homes->source_function;
    if (homes->unmodeled) {
        c_error(&c, XR_LIR_C_UNSUPPORTED, "C value transfers require modeled ownership without capabilities or callable lifetimes");
        return c.status;
    }
    LirCValueTypes types = {0}; LirCEdgeEvents events = {0};
    if (c_request_poll(&c)) c_value_types_prepare(&c, request->layouts, &types);
    c.value_types = &types;
    if (c_request_poll(&c)) c_edge_events_prepare(&c, homes, &events);
    c_text(&c, "#include <stddef.h>\n#include <stdint.h>\n");
    for (size_t i = 0; i < types.count && c_request_poll(&c); ++i)
        if (types.rows[i].spec.kind == XRT_VALUE_FUNCTION) {
            c_text(&c, "#include \"xray_native_function.h\"\n");
            break;
        }
    for (size_t i = 0; i < types.count && c_request_poll(&c); ++i)
        if (types.rows[i].spec.kind == XRT_VALUE_SLICE_I64 || types.rows[i].spec.kind == XRT_VALUE_SLICE_U8) {
            c_text(&c, "#include \"xray_native_window.h\"\n");
            break;
        }
    if (homes->owned_frame_needed) c_text(&c, "#include <string.h>\n#include \"xray_native_place.h\"\n");
    else c_text(&c, "typedef struct XrtManagedHeader XrtManagedHeader;\n");
    for (size_t i = 0; i < types.count && c_request_poll(&c); ++i)
        c_value_type_declaration(&c, &types, i);
    c_value_frame(&c, homes);
    for (size_t i = 0; i < homes->edge_count && c_request_poll(&c); ++i) {
        c.block = homes->edges[i].block;
        c_value_edge(&c, homes, &events, &homes->edges[i]);
    }
    c_value_returns(&c, homes);
    c_verify_text(&c);
    if (c_request_poll(&c)) {
        *output = (XrLirCOutput){.bytes=c.text, .length=c.length};
        c.text = NULL;
    }
    xr_compile_resources_free(c.text);
    xr_compile_resources_free(events.index);
    xr_compile_resources_free(types.index);
    xr_compile_resources_free(types.rows);
    return c.status;
}
