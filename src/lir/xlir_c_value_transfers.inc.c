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
    /* Value homes name image types; the runtime resolves their plans when
     * the frame is entered, since a static spec cannot hold runtime plans. */
    if (homes->frame.value_home_count) {
        c_format(c, "static const XrtNativeValueHome xrl_value_homes_%" PRIu32 "[] = {\n", function);
        for (size_t i = 0; i < homes->frame.value_home_count && c_request_poll(c); ++i)
            c_format(c, "    {UINT64_C(%" PRIu64 "), UINT64_C(%" PRIu64 "), UINT32_C(%" PRIu32 ")},\n",
                (uint64_t)homes->frame.value_homes[i].offset, (uint64_t)homes->frame.value_homes[i].size,
                homes->value_home_types[i]);
        c_text(c, "};\n");
    }
    c_format(c, "static const XrtManagedFrameSpec xrl_frame_%" PRIu32 " = {.slot_count=%zu, .payload_size=%zu, "
        ".payload_alignment=%zu", function, homes->frame.slot_count, homes->frame.payload_size,
        homes->frame.payload_alignment);
    if (homes->frame.slot_count) c_format(c, ", .owned_offsets=xrl_owners_%" PRIu32, function);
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
static void c_value_header_move(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    /* locations is the private activation's actual constructor result, never
     * an external input or a self-authenticating descriptor. Every row's
     * source, destination and staging slot is distinct, so the rows publish
     * one after another exactly like the staged transaction would. */
    /* The frame was laid out from this function's static owner table, so
     * each slot's owner_offset is the table row checked here at emission. */
    c_text(c, "    if (!scalars && locations && locations->frame == frame && locations->payload == payload &&\n");
    c_format(c, "        locations->slots && locations->busy && locations->owned_offsets == xrl_owners_%" PRIu32
        " &&\n        locations->slot_count == %zu && !*locations->busy", homes->source_function, homes->frame.slot_count);
    for (size_t row = 0; row < edge->count && c_request_poll(c); ++row) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + row];
        const XrLirValueHome *from = &homes->values[transfer.source], *to = &homes->values[transfer.target];
        size_t slots[] = {from->first_owner, to->first_owner, to->temporary_first_owner};
        size_t offsets[] = {from->offset, to->offset, to->temporary_offset};
        for (size_t n = 0; n < 3; ++n) {
            if (!homes->frame.owned_offsets || slots[n] >= homes->frame.slot_count ||
                homes->frame.owned_offsets[slots[n]] != offsets[n]) {
                c_error(c, XR_LIR_C_INVALID_LIR, "direct Header edge row is not its frame table's owner"); return;
            }
            c_format(c, " &&\n        !locations->slots[%zu].pending.value && !locations->slots[%zu].pending.allocation_bytes",
                slots[n], slots[n]);
        }
        c_format(c, " &&\n        !*(XrtManagedHeader **)((unsigned char *)payload + %zu) &&\n"
            "        !*(XrtManagedHeader **)((unsigned char *)payload + %zu)", offsets[1], offsets[2]);
    }
    c_text(c, ") {\n");
    /* Actual pending/busy state is read on every entry. The following window
     * performs no call, retain, drop, allocation, callback or failure exit. */
    for (size_t row = 0; row < edge->count && c_request_poll(c); ++row) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + row];
        const XrLirValueHome *from = &homes->values[transfer.source], *to = &homes->values[transfer.target];
        char name[32];
        if (edge->count == 1) snprintf(name, sizeof(name), "incoming");
        else snprintf(name, sizeof(name), "incoming_%zu", row);
        c_format(c, "        XrtManagedHeader *%s = *(XrtManagedHeader **)((unsigned char *)payload + %zu);\n",
            name, from->offset);
        c_format(c, "        *(XrtManagedHeader **)((unsigned char *)payload + %zu) = NULL;\n", from->offset);
        c_format(c, "        *(XrtManagedHeader **)((unsigned char *)payload + %zu) = %s;\n", to->offset, name);
    }
    c_text(c, "        return XRT_MANAGED_OK;\n    }\n");
}
/* A transfer into a frame value home: its owners follow the sum tag. Both
 * moves and borrowed-formal copies stage through the target's temporary row,
 * so a swap or a self loop on one edge never reads a row it already wrote. */
static bool c_value_edge_dynamic(const XrLirValueHomes *homes, XrLirHomeTransfer transfer) {
    return homes->values[transfer.target].value_home != 0;
}
static size_t c_value_edge_dynamic_count(const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    size_t count = 0;
    for (size_t i = 0; i < edge->count; ++i) count += c_value_edge_dynamic(homes, homes->transfers[edge->first + i]);
    return count;
}
static bool c_value_edge_dynamic_copy(const XrLirValueHomes *homes, XrLirHomeTransfer transfer) {
    return c_value_edge_dynamic(homes, transfer) && transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY;
}
static void c_value_edge_dynamic_stage(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        if (!c_value_edge_dynamic(homes, transfer)) continue;
        const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
        if (!target->temporary_value_home || source->type != target->type ||
            (transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE ? !source->value_home :
                transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "value home edge lost its staging row or transfer mode"); return;
        }
        if (transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY)
            c_format(c, "    xrt_native_value_copy(&xrl_value_image, UINT32_C(%" PRIu32 "), borrowed_%zu, (unsigned char *)payload + %zu, 0);\n",
                target->type, i, target->temporary_offset);
        else c_format(c, "    memcpy((unsigned char *)payload + %zu, (unsigned char *)payload + %zu, %zu);\n"
            "    memset((unsigned char *)payload + %zu, 0, %zu);\n",
            target->temporary_offset, source->offset, target->size, source->offset, target->size);
    }
}
static void c_value_edge_dynamic_publish(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge,
    const char *payload) {
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        if (!c_value_edge_dynamic(homes, transfer)) continue;
        const XrLirValueHome *target = &homes->values[transfer.target];
        c_format(c, "    memcpy((unsigned char *)%s + %zu, (unsigned char *)%s + %zu, %zu);\n"
            "    memset((unsigned char *)%s + %zu, 0, %zu);\n",
            payload, target->offset, payload, target->temporary_offset, target->size,
            payload, target->temporary_offset, target->size);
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
    if (managed && edge->direct_header_rows) c_text(c, ", const XrtManagedFrameLocations *locations");
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        const XrLirValueHome *target = &homes->values[transfer.target];
        if (c_value_edge_dynamic(homes, transfer)) {
            if (c_value_edge_dynamic_copy(homes, transfer))
                c_format(c, ", const XrlValue_%" PRIu32 " *borrowed_%zu", target->type, i);
            continue;
        }
        if (transfer.borrowed_owner_workspace != SIZE_MAX && !target->view_workspace) {
            c_format(c,", const XrlValue_%" PRIu32 " *borrowed_%zu",target->type,i); continue;
        }
        if (target->owner_count) continue;
        c_format(c, "%sXrlValue_%" PRIu32 " *destination_%zu, const XrlValue_%" PRIu32 " *source_%zu",
            first ? "" : ", ", target->type, i, target->type, i);
        first = false;
    }
}
static void c_value_edge_hook(LirC *c, const XrLirValueHomes *homes, const XrLirHomeEdge *edge) {
    uint32_t f = homes->source_function, b = edge->block, e = edge->edge;
    c_format(c, "typedef struct XrlEdge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " { unsigned char *payload; const XrtPlacePublication *scalars;\n", f, b, e);
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        const XrLirValueHome *target = &homes->values[homes->transfers[edge->first + i].target];
        if (!target->owner_count && !target->value_home)
            c_format(c, "    void *destination_%zu; const void *source_%zu;\n", i, i);
    }
    c_format(c, "} XrlEdge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ";\n", f, b, e);
    c_format(c, "static void xrl_publish_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(void *context) {\n", f, b, e);
    c_format(c, "    XrlEdge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " *edge = context;\n    (void)edge;\n", f, b, e);
    /* Incoming owner fields are installed, while all non-owner source bytes still
     * contain their old values. Stage every scalar/tag before changing any
     * destination, then clear consumed owned sources before publishing all
     * destinations. Every pass runs in the Root's existing busy interval. */
    for (unsigned pass = 0; pass < 3; ++pass) {
        for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
            XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
            const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
            for (size_t j = 0; j < target->byte_count && c_request_poll(c); ++j) {
                XrLirHomeBytes bytes = homes->bytes[target->first_bytes + j];
                if (pass == 1) {
                    if ((source->owner_count && transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE) ||
                        (source->view_workspace && transfer.hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE))
                        c_format(c, "    memset(edge->payload + %zu, 0, %zu);\n", source->offset + bytes.offset, bytes.size);
                    continue;
                }
                c_text(c, "    memcpy(");
                if (!pass)
                    c_format(c, "edge->payload + %zu", target->temporary_offset + bytes.offset);
                else if (target->owner_count)
                    c_format(c, "edge->payload + %zu", target->offset + bytes.offset);
                else c_format(c, "(unsigned char *)edge->destination_%zu + %zu", i, bytes.offset);
                c_text(c, ", ");
                if (pass == 2) c_format(c, "edge->payload + %zu", target->temporary_offset + bytes.offset);
                else if (source->owner_count) c_format(c, "edge->payload + %zu", source->offset + bytes.offset);
                else c_format(c, "(const unsigned char *)edge->source_%zu + %zu", i, bytes.offset);
                c_format(c, ", %zu);\n", bytes.size);
            }
        }
    }
    c_value_edge_dynamic_publish(c, homes, edge, "edge->payload");
    c_text(c, "    if (edge->scalars) edge->scalars->publish(edge->scalars->context);\n}\n");
}
static void c_value_edge(LirC *c, const XrLirValueHomes *homes,
    const LirCEdgeEvents *events, const XrLirHomeEdge *edge) {
    size_t owners = c_value_edge_owners(c, homes, events, edge);
    size_t dynamic = c_value_edge_dynamic_count(homes, edge);
    bool managed = owners != 0 || dynamic != 0;
    uint32_t f = homes->source_function, b = edge->block, e = edge->edge;
    if (owners) c_value_edge_hook(c, homes, edge);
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
    c_text(c, "    if (!frame || !payload || (scalars && !scalars->publish)) return XRT_MANAGED_ARGUMENT;\n");
    c_value_edge_dynamic_stage(c, homes, edge);
    if (!owners) {
        /* Only value homes move: no owner slot takes part in a transaction. */
        c_value_edge_dynamic_publish(c, homes, edge, "payload");
        c_text(c, "    if (scalars) scalars->publish(scalars->context);\n    return XRT_MANAGED_OK;\n}\n");
        return;
    }
    if (edge->direct_header_rows) c_value_header_move(c, homes, edge);
    size_t borrowed = 0;
    for (size_t i = 0; i < edge->count; ++i) borrowed += homes->transfers[edge->first + i].borrowed_owner_workspace != SIZE_MAX;
    if (borrowed) {
        c_text(c,"    size_t staged = 0;\n    XrtManagedStatus status = XRT_MANAGED_OK;\n");
    }
    c_format(c, "    XrtPlaceEdge owners[%zu] = {\n", owners);
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
        const XrLirHomeWorkspace *stage = transfer.borrowed_owner_workspace != SIZE_MAX ?
            c_value_borrow_stage(c, homes, transfer, edge) : NULL;
        if (transfer.borrowed_owner_workspace != SIZE_MAX && !stage) return;
        if (transfer.target_workspace) {
            const XrLirHomeWorkspace *from = stage ? stage : c_view_workspace(c, homes, transfer.source_workspace);
            const XrLirHomeWorkspace *to = c_view_workspace(c, homes, transfer.target_workspace);
            if (!from || !to) return;
            c_format(c, "        {{frame, %zu, NULL, XRT_PLACE_NULLABLE}, {frame, %zu, NULL, XRT_PLACE_NONNULL}, {frame, %zu, NULL, XRT_PLACE_NULLABLE}, %s},\n",
                to->first_owner, from->first_owner, to->temporary_first_owner,
                !stage && transfer.hold_transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY ? "XRT_PLACE_TRANSFER_COPY" : "XRT_PLACE_TRANSFER_MOVE");
        }
        for (size_t leaf = 0; leaf < target->owner_count && c_request_poll(c); ++leaf)
            c_format(c, "        {{frame, %zu, NULL, XRT_PLACE_NULLABLE}, {frame, %zu, NULL, XRT_PLACE_NULLABLE}, {frame, %zu, NULL, XRT_PLACE_NULLABLE}, %s},\n",
                target->first_owner + leaf, stage ? stage->first_owner : source->first_owner + leaf, target->temporary_first_owner + leaf,
                !stage && transfer.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY ? "XRT_PLACE_TRANSFER_COPY" : "XRT_PLACE_TRANSFER_MOVE");
    }
    c_text(c, "    };\n");
    c_format(c, "    XrlEdge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " context = {payload, scalars", f, b, e);
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i)
        if (!homes->values[homes->transfers[edge->first + i].target].owner_count &&
            !homes->values[homes->transfers[edge->first + i].target].value_home)
            c_format(c, ", destination_%zu, source_%zu", i, i);
    c_text(c, "};\n");
    c_format(c, "    XrtPlacePublication publication = {xrl_publish_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ", &context};\n", f, b, e);
    for (size_t i = 0; i < edge->count && c_request_poll(c); ++i) {
        XrLirHomeTransfer transfer = homes->transfers[edge->first + i];
        if (transfer.borrowed_owner_workspace == SIZE_MAX) continue;
        const XrLirHomeWorkspace *stage = c_value_borrow_stage(c,homes,transfer,edge);
        if (!stage) return;
        if (transfer.source_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL)
            c_format(c, "    { XrtManagedHeader *incoming = source_%zu ? (XrtManagedHeader *)source_%zu->owner : NULL;\n", i, i);
        else c_format(c,"    { XrtManagedHeader *incoming = borrowed_%zu ? *borrowed_%zu : NULL;\n",i,i);
        c_text(c,"      if (!incoming) { status = XRT_MANAGED_ARGUMENT; goto xrl_borrow_failed; }\n"
            "      if (!xrt_managed_retain(incoming)) { status = XRT_MANAGED_REFCOUNT; goto xrl_borrow_failed; }\n");
        c_format(c,"      status = xrt_managed_slot_adopt(frame, %zu, &incoming);\n",stage->first_owner);
        c_text(c,"      if (status != XRT_MANAGED_OK) { xrt_managed_drop(incoming); goto xrl_borrow_failed; }\n      ++staged;\n    }\n");
    }
    if (!borrowed) c_format(c, "    return xrt_place_edge_transfer(owners, %zu, &publication);\n}\n", owners);
    else {
        c_format(c,"    status = xrt_place_edge_transfer(owners, %zu, &publication);\n",owners);
        c_text(c,"    if (status == XRT_MANAGED_OK) return status;\nxrl_borrow_failed:\n");
        size_t ordinal = borrowed;
        for (size_t n = edge->count; n && c_request_poll(c); --n) {
            XrLirHomeTransfer transfer = homes->transfers[edge->first + n - 1];
            if (transfer.borrowed_owner_workspace == SIZE_MAX) continue;
            const XrLirHomeWorkspace *stage = c_value_borrow_stage(c,homes,transfer,edge);
            if (!stage) return;
            c_format(c,"    if (staged > %zu) { XrtManagedStatus cleanup = xrt_managed_slot_drop(frame, %zu);\n",--ordinal,stage->first_owner);
            c_text(c,"        if (cleanup != XRT_MANAGED_OK) status = cleanup;\n    }\n");
        }
        c_text(c,"    return status;\n}\n");
    }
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
        uint32_t f = homes->source_function, b = event->block, n = event->instruction;
        if (!declared) {
            c_value_landing(c, homes);
            declared = true;
        }
        c_format(c, "typedef struct XrlReturn_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " {\n", f, b, n);
        c_format(c, "    XrlValue_%" PRIu32 " *source;\n", source->type);
        c_format(c, "    XrlValue_%" PRIu32 " *destination, *temporary;\n} XrlReturn_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ";\n", source->type, f, b, n);
        c_format(c, "static void xrl_return_publish_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(void *context) {\n", f, b, n);
        c_format(c, "    XrlReturn_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " *value = context;\n    (void)value;\n", f, b, n);
        for (unsigned pass = 0; pass < 3; ++pass)
            for (size_t j = 0; j < source->byte_count && c_request_poll(c); ++j) {
                XrLirHomeBytes bytes = homes->bytes[source->first_bytes + j];
                if (pass == 1) {
                    c_format(c, "    memset((unsigned char *)value->source + %zu, 0, %zu);\n", bytes.offset, bytes.size);
                    continue;
                }
                c_format(c, "    memcpy((unsigned char *)value->%s + %zu, (const unsigned char *)value->%s + %zu, %zu);\n",
                    pass ? "destination" : "temporary", bytes.offset, pass ? "temporary" : "source", bytes.offset, bytes.size);
            }
        c_text(c, "}\n");
        c_format(c, "static XrtManagedStatus xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(XrtManagedRoot *root, XrtManagedFrame *frame, void *payload, XrlLanding_%" PRIu32 " landing) {\n", f, b, n, f);
        c_text(c, "    if (!root || !frame || !payload || !landing.frame || !landing.destination || !landing.temporary)\n"
            "        return XRT_MANAGED_ARGUMENT;\n");
        /* One Header and no inline bytes: an empty landing slot takes the
         * owner directly; anything else publishes through the edge. */
        if (source->owner_count == 1 && !source->byte_count)
            c_format(c, "    if (xrt_managed_slot_move(landing.frame, landing.first_owner, frame, %zu) == XRT_MANAGED_OK)\n"
                "        return xrt_managed_frame_leave(root, frame);\n", source->first_owner);
        c_format(c, "    XrtPlaceEdge owners[%zu] = {\n", source->owner_count);
        for (size_t leaf = 0; leaf < source->owner_count && c_request_poll(c); ++leaf)
            c_format(c, "        {{landing.frame, landing.first_owner + %zu, NULL, XRT_PLACE_NULLABLE}, {frame, %zu, NULL, XRT_PLACE_NULLABLE}, {landing.frame, landing.temporary_first_owner + %zu, NULL, XRT_PLACE_NULLABLE}, XRT_PLACE_TRANSFER_MOVE},\n",
                leaf, source->first_owner + leaf, leaf);
        c_text(c, "    };\n");
        c_format(c, "    XrlReturn_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " context = {(void *)((unsigned char *)payload + %zu), landing.destination, landing.temporary};\n",
            f, b, n, source->offset);
        c_format(c, "    XrtPlacePublication publication = {xrl_return_publish_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ", &context};\n", f, b, n);
        c_format(c, "    XrtManagedStatus status = xrt_place_edge_transfer(owners, %zu, &publication);\n", source->owner_count);
        c_text(c, "    if (status != XRT_MANAGED_OK) return status;\n"
            "    return xrt_managed_frame_leave(root, frame);\n}\n");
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
