/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_value_drop.inc.c - Per-type drop and copy of inline value homes
 *
 * KEY CONCEPT:
 *   An inline value whose owners a tag selects is released and copied by
 *   functions generated from its sealed plan: straight-line owner visits
 *   under the same tag switches the runtime walk would take, with no plan
 *   lookup at run time. Frames name the generated drop for each value home,
 *   so a frame spec is a static constant. Only the functions an output uses
 *   are emitted; they are spliced in ahead of the frame specs at the end.
 */
typedef enum LirCValueWalk {
    LIR_C_WALK_DROP,
    LIR_C_WALK_RETAIN,
    LIR_C_WALK_UNDO,
    LIR_C_WALK_CHECK,
    LIR_C_WALK_EMPTY,
} LirCValueWalk;

/* Compilers built for revalidation also make the generated helpers check the
 * tags and the empty destination the verified plan already guarantees. A
 * function rather than a constant keeps every test of it an ordinary
 * condition: MSVC rejects constant controlling expressions under /WX. */
static bool c_value_paranoid(void) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    return true;
#else
    return false;
#endif
}

static bool c_value_helper_use(LirC *c, uint32_t type, uint8_t uses) {
    if (c->status != XR_LIR_C_OK) return false;
    if (!c->value_types || !type || type > c->value_types->count ||
        xrt_value_spec_owner_free(&c->value_types->rows[type - 1].spec)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a value home helper names an owning receiving type");
        return false;
    }
    c->value_types->rows[type - 1].helper_uses |= uses;
    return true;
}
/* Retires the owners of the value home at payload + offset and leaves its
 * bytes zero, the empty value. */
static void c_value_drop_home(LirC *c, uint32_t type, const char *payload, size_t offset) {
    if (!c_value_helper_use(c, type, LIR_C_VALUE_DROP)) return;
    c_format(c, "    xrl_drop_%" PRIu32 "((unsigned char *)%s + %zu);\n", type, payload, offset);
}
/* Opens a copy into an empty value home. The caller prints the source address,
 * a comma and the destination address, then closes it. A refused retain
 * leaves the destination empty and fails at the given source location. */
static void c_value_copy_open(LirC *c, uint32_t type) {
    if (!c_value_helper_use(c, type, LIR_C_VALUE_COPY)) return;
    c_format(c, "    { XrtManagedStatus xrl_copy_status = xrl_copy_%" PRIu32 "(", type);
}
static void c_value_copy_close(LirC *c, uint32_t source) {
    /* A copy that is itself a failure point leaves its failure in the status. */
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    const XrLirInstructionView *copy = c->instruction ? &block->instructions[c->instruction - 1].view : NULL;
    uint32_t status = copy && (copy->op == XR_LIR_VALUE_RETAIN || copy->op == XR_LIR_CLASS_ADOPT ||
        copy->op == XR_LIR_FUNCTION_BIND || copy->op == XR_LIR_TASK_LOCAL_LOOKUP) ?
        c_failure_status(c) : 0;
    if (status) {
        c_format(c, ");\n      v%" PRIu32 " = 0;\n      if (xrl_copy_status != XRT_MANAGED_OK)", status);
        c_format(c, " v%" PRIu32 " = (uint8_t)xrt_fail_managed(%s, ", status, c_exec(c));
        c_format(c, "xrl_copy_status, UINT32_C(%" PRIu32 ")); }\n", source);
        return;
    }
    c_text(c, ");\n      if (xrl_copy_status != XRT_MANAGED_OK)");
    c_managed_leave(c, "xrl_copy_status", source);
    c_text(c, "    }\n");
}
/* A frame spec names the drop row of each of its value homes. */
static void c_value_home_row(LirC *c, uint32_t type, size_t offset, size_t size) {
    if (!c_value_helper_use(c, type, LIR_C_VALUE_HOME | LIR_C_VALUE_DROP)) return;
    c_format(c, "    {UINT64_C(%" PRIu64 "), UINT64_C(%" PRIu64 "), &xrl_home_drop_%" PRIu32 "},\n",
        (uint64_t)offset, (uint64_t)size, type);
}

/* A tag outside the plan only reaches here when the plan was not followed. */
static const char *c_value_walk_reject(LirCValueWalk walk) {
    switch (walk) {
    /* A corrupt drop tag violates the sealed plan. No owner walk or
     * guest failure publication can proceed with such a tag. */
    case LIR_C_WALK_DROP: return "abort()";
    case LIR_C_WALK_CHECK: case LIR_C_WALK_EMPTY: return "return XRT_MANAGED_ARGUMENT";
    default: return NULL;
    }
}
static void c_value_walk_leaf(LirC *c, LirCValueWalk walk, const char *bytes, size_t offset) {
    if (walk == LIR_C_WALK_CHECK) return;
    c_format(c, "    { XrtManagedHeader *xrl_owner; memcpy(&xrl_owner, %s + %zu, sizeof(xrl_owner));\n",
        bytes, offset);
    switch (walk) {
    case LIR_C_WALK_DROP: c_text(c, "      if (xrl_owner) xrt_managed_drop(xrl_owner); }\n"); break;
    case LIR_C_WALK_RETAIN:
        c_text(c, "      if (xrl_owner) { if (!xrt_managed_retain(xrl_owner)) goto xrl_undo; ++xrl_done; } }\n");
        break;
    case LIR_C_WALK_UNDO:
        c_text(c, "      if (xrl_owner) { if (!xrl_done) goto xrl_empty; --xrl_done; xrt_managed_drop(xrl_owner); } }\n");
        break;
    default: c_text(c, "      if (xrl_owner) return XRT_MANAGED_ARGUMENT; }\n"); break;
    }
}
static XrtValuePlanSpec c_value_field_spec(const XrtValuePlanSpec *spec, size_t field) {
    XrtValuePlanSpec child;
    XR_CHECK(xrt_value_plan_view(spec->fields[field].type, &child) == XRT_MANAGED_OK,
        "a sealed sum plan names every field type");
    return child;
}
static bool c_value_variant_owns(const XrtValuePlanSpec *spec, size_t v) {
    XrtValueSumVariantSpec variant = spec->sum.variants[v];
    for (size_t f = 0; f < variant.field_count; ++f) {
        XrtValuePlanSpec child = c_value_field_spec(spec, variant.field_begin + f);
        if (!xrt_value_spec_owner_free(&child)) return true;
    }
    return false;
}
static void c_value_walk(LirC *, const XrtValuePlanSpec *, LirCValueWalk, const char *, size_t, unsigned);
static void c_value_walk_variant(LirC *c, const XrtValuePlanSpec *spec, size_t v, LirCValueWalk walk,
    const char *bytes, size_t base, unsigned depth) {
    XrtValueSumVariantSpec variant = spec->sum.variants[v];
    for (size_t f = 0; f < variant.field_count && c_request_poll(c); ++f) {
        size_t at = variant.field_begin + f;
        XrtValuePlanSpec child = c_value_field_spec(spec, at);
        if (!xrt_value_spec_owner_free(&child))
            c_value_walk(c, &child, walk, bytes, base + spec->fields[at].offset, depth + 1);
    }
}
/* Visits owners in the runtime walk's order: fixed offsets, or the present
 * Nullable payload, or the fields of the variant the sum tag selects. Plan
 * validation bounds the nesting. */
static void c_value_walk(LirC *c, const XrtValuePlanSpec *spec, LirCValueWalk walk, const char *bytes,
    size_t base, unsigned depth) {
    if (!c_request_poll(c)) return;
    if (depth > XRT_VALUE_OWNER_DEPTH_LIMIT) {
        c_error(c, XR_LIR_C_BUDGET, "value home owners nest beyond the plan limit");
        return;
    }
    if (!spec->dynamic_owners) {
        for (size_t i = 0; i < spec->owned_count && c_request_poll(c); ++i)
            c_value_walk_leaf(c, walk, bytes, base + spec->owned_offsets[i]);
        return;
    }
    if (xrt_value_kind_has_fields(spec->kind)) {
        for (size_t f = 0; f < spec->field_count && c_request_poll(c); ++f) {
            XrtValuePlanSpec child = c_value_field_spec(spec, f);
            if (!xrt_value_spec_owner_free(&child))
                c_value_walk(c, &child, walk, bytes, base + spec->fields[f].offset, depth + 1);
        }
        return;
    }
    const char *reject = c_value_paranoid() ? c_value_walk_reject(walk) : NULL;
    if (spec->kind == XRT_VALUE_NULLABLE) {
        XrtValuePlanSpec element;
        XR_CHECK(xrt_value_plan_view(spec->nullable.element, &element) == XRT_MANAGED_OK,
            "a sealed Nullable plan names its element");
        size_t tag = base + spec->nullable.tag_offset;
        if (reject) c_format(c, "    if (%s[%zu] > 1) %s;\n", bytes, tag, reject);
        c_format(c, "    if (%s[%zu]) {\n", bytes, tag);
        c_value_walk(c, &element, walk, bytes, base + spec->nullable.payload_offset, depth + 1);
        c_text(c, "    }\n");
        return;
    }
    if (spec->kind != XRT_VALUE_SUM) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "only a Nullable or a sum selects its owners by tag");
        return;
    }
    size_t tag = base + spec->sum.tag_offset, width = spec->sum.tag_size;
    if (!width) {
        /* A sum without a tag has exactly one variant. */
        if (spec->sum.variant_count != 1) {
            c_error(c, XR_LIR_C_INVALID_LIR, "an untagged sum has one variant");
            return;
        }
        c_value_walk_variant(c, spec, 0, walk, bytes, base, depth);
        return;
    }
    if (width == 1) {
        c_format(c, "    switch (%s[%zu]) {\n", bytes, tag);
    } else if (width == 2 || width == 4) {
        c_format(c, "    { uint%zu_t xrl_tag%u; memcpy(&xrl_tag%u, %s + %zu, %zu);\n    switch (xrl_tag%u) {\n",
            width * 8, depth, depth, bytes, tag, width, depth);
    } else {
        c_error(c, XR_LIR_C_INVALID_LIR, "a sum tag is one, two or four bytes");
        return;
    }
    bool silent = false;
    for (size_t v = 0; v < spec->sum.variant_count && c_request_poll(c); ++v) {
        if (!c_value_variant_owns(spec, v)) { silent = true; continue; }
        c_format(c, "    case %zu:\n", v);
        c_value_walk_variant(c, spec, v, walk, bytes, base, depth);
        c_text(c, "        break;\n");
    }
    if (reject && silent) {
        /* A variant without owners is still a valid tag. */
        for (size_t v = 0; v < spec->sum.variant_count && c_request_poll(c); ++v)
            if (!c_value_variant_owns(spec, v)) c_format(c, "    case %zu:\n", v);
        c_text(c, "        break;\n");
    }
    if (reject) c_format(c, "    default: %s;\n", reject);
    else c_text(c, "    default: break;\n");
    c_text(c, width == 2 || width == 4 ? "    } }\n" : "    }\n");
}
static void c_value_drop_helper(LirC *c, size_t ordinal) {
    const XrtValuePlanSpec *spec = &c->value_types->rows[ordinal].spec;
    uint32_t type = (uint32_t)(ordinal + 1);
    c_format(c, "static void xrl_drop_%" PRIu32 "(void *home) {\n    unsigned char *xrl_bytes = home;\n", type);
    if (!spec->dynamic_owners && spec->owned_count == 1) {
        /* Publish the entire empty row, including a possible Nullable
         * tag, before dropping a reference that may run a finalizer. */
        c_format(c, "    XrtManagedHeader *owner; memcpy(&owner, xrl_bytes + %zu, sizeof(owner));\n"
            "    memset(home, 0, %zu);\n    xrt_managed_drop(owner);\n}\n", spec->owned_offsets[0], spec->size);
        return;
    }
    c_value_walk(c, spec, LIR_C_WALK_DROP, "xrl_bytes", 0, 0);
    c_format(c, "    memset(home, 0, %zu);\n}\n", spec->size);
}
/* Retains every owner first, then copies the bytes; a refused retain releases
 * exactly the owners already retained, in the same order. */
static void c_value_copy_helper(LirC *c, size_t ordinal) {
    const XrtValuePlanSpec *spec = &c->value_types->rows[ordinal].spec;
    uint32_t type = (uint32_t)(ordinal + 1);
    c_format(c, "static XrtManagedStatus xrl_copy_%" PRIu32 "(const void *source, void *empty) {\n"
        "    const unsigned char *xrl_bytes = source;\n    size_t xrl_done = 0;\n", type);
    if (c_value_paranoid()) {
        c_text(c, "    if (!source || !empty) return XRT_MANAGED_ARGUMENT;\n");
        c_format(c, "    { uintptr_t xrl_left = (uintptr_t)source, xrl_right = (uintptr_t)empty;\n"
            "      if ((xrl_left < xrl_right ? xrl_right - xrl_left : xrl_left - xrl_right) < %zu) return XRT_MANAGED_ARGUMENT; }\n",
            spec->size);
        c_value_walk(c, spec, LIR_C_WALK_CHECK, "xrl_bytes", 0, 0);
        c_text(c, "    { const unsigned char *xrl_target = empty;\n");
        c_value_walk(c, spec, LIR_C_WALK_EMPTY, "xrl_target", 0, 0);
        c_text(c, "    }\n");
    }
    c_value_walk(c, spec, LIR_C_WALK_RETAIN, "xrl_bytes", 0, 0);
    c_format(c, "    memcpy(empty, source, %zu);\n    return XRT_MANAGED_OK;\nxrl_undo:\n", spec->size);
    c_value_walk(c, spec, LIR_C_WALK_UNDO, "xrl_bytes", 0, 0);
    c_format(c, "xrl_empty:\n    memset(empty, 0, %zu);\n    return XRT_MANAGED_REFCOUNT;\n}\n", spec->size);
}
/* Rotates [at, length) so the text appended last starts at `at`. Three
 * reversals keep the move in place. */
static void c_text_reverse(char *text, size_t begin, size_t end) {
    while (begin + 1 < end) {
        char byte = text[begin];
        text[begin++] = text[--end];
        text[end] = byte;
    }
}
static void c_text_rotate(LirC *c, size_t at, size_t appended) {
    XR_CHECK(at <= appended && appended <= c->length, "a spliced section lies after its insertion point");
    c_text_reverse(c->text, at, appended);
    c_text_reverse(c->text, appended, c->length);
    c_text_reverse(c->text, at, c->length);
}
/* Frame entry is cold. Keep one copy of each used entry path in the C unit,
 * including its original source id, irrespective of the host's inlining budget. */
static void c_frame_entry_helpers(LirC *c) {
    if (!c->frame_payload_helper && !c->frame_locations_helper && !c->frame_require_payload_helper) return;
    c_text(c, "#if defined(_MSC_VER)\n#define XRL_FRAME_OUTLINE static __declspec(noinline)\n"
        "#elif defined(__GNUC__) || defined(__clang__)\n#define XRL_FRAME_OUTLINE static __attribute__((noinline))\n"
        "#else\n#define XRL_FRAME_OUTLINE static\n#endif\n");
    if (c->frame_payload_helper || c->frame_require_payload_helper)
        c_text(c, "XRL_FRAME_OUTLINE XrtManagedRoot *xrl_enter_payload(const XrtManagedFrameSpec *spec, "
            "XrtManagedFrame **frame, void **payload, uint32_t source) {\n"
            "    XrtManagedRoot *root = xrt_native_managed_root(source);\n"
            "    if (!root) return NULL;\n"
            "    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, spec, frame, payload);\n"
            "    if (status != XRT_MANAGED_OK) {\n"
            "        (void)xrt_fail_managed(xrt_exec_current(), status, source);\n"
            "        return NULL;\n"
            "    }\n"
            "    return root;\n}\n");
    /* Keep the conditional itself out of large host control-flow graphs when
     * no caller-local adoption or binding preparation is needed. */
    if (c->frame_require_payload_helper)
        c_text(c, "XRL_FRAME_OUTLINE bool xrl_require_payload(XrtManagedRoot **root, const XrtManagedFrameSpec *spec, "
            "XrtManagedFrame **frame, void **payload, uint32_t source) {\n"
            "    if (!*frame) *root = xrl_enter_payload(spec, frame, payload, source);\n"
            "    return *frame != NULL;\n}\n");
    if (c->frame_locations_helper)
        c_text(c, "XRL_FRAME_OUTLINE XrtManagedRoot *xrl_enter_locations(const XrtManagedFrameSpec *spec, "
            "XrtManagedFrameLocations *locations, uint32_t source) {\n"
            "    XrtManagedRoot *root = xrt_native_managed_root(source);\n"
            "    if (!root) return NULL;\n"
            "    XrtManagedStatus status = xrt_managed_frame_enter_locations(root, spec, locations);\n"
            "    if (status != XRT_MANAGED_OK) {\n"
            "        (void)xrt_fail_managed(xrt_exec_current(), status, source);\n"
            "        return NULL;\n"
            "    }\n"
            "    return root;\n}\n");
    c_text(c, "#undef XRL_FRAME_OUTLINE\n");
}
/* The physical plan is immutable. Share its owner offsets across all
 * replacement sites of this type while keeping their two Frame homes local. */
static void c_value_replace_spec(LirC *c, size_t row) {
    const XrtValuePlanSpec *spec = &c->value_types->rows[row].spec;
    c_format(c, "static const size_t xrl_replace_offsets_%zu[] = {", row + 1);
    for (size_t i = 0; i < spec->owned_count && c_request_poll(c); ++i) {
        if (i) c_text(c, ", ");
        c_format(c, "%zu", spec->owned_offsets[i]);
    }
    c_format(c, "};\nstatic const XrtInlineValueSpec xrl_replace_spec_%zu = "
        "{%zu, %zu, xrl_replace_offsets_%zu, %zu};\n",
        row + 1, spec->size, spec->alignment, row + 1, spec->owned_count);
}
/* Emits the used helpers in type order and moves them to the insertion
 * point recorded before the first frame spec. */
static void c_value_helpers_splice(LirC *c) {
    if (c->status != XR_LIR_C_OK || !c->value_types) return;
    size_t appended = c->length;
    c_frame_entry_helpers(c);
    bool homes = false;
    for (size_t i = 0; i < c->value_types->count && c_request_poll(c); ++i) {
        uint8_t uses = c->value_types->rows[i].helper_uses;
        homes |= (uses & LIR_C_VALUE_HOME) != 0;
        if (uses & LIR_C_VALUE_DROP) c_value_drop_helper(c, i);
        if (uses & LIR_C_VALUE_COPY) c_value_copy_helper(c, i);
        if (uses & LIR_C_VALUE_REPLACE_SPEC) c_value_replace_spec(c, i);
    }
    if (homes) {
        c_text(c, "typedef struct XrlHomeDrop { void (*drop)(void *); } XrlHomeDrop;\n"
            "static void xrl_value_home_drop(const void *row, void *home) {\n"
            "    ((const XrlHomeDrop *)row)->drop(home);\n}\n");
        for (size_t i = 0; i < c->value_types->count && c_request_poll(c); ++i)
            if (c->value_types->rows[i].helper_uses & LIR_C_VALUE_HOME)
                c_format(c, "static const XrlHomeDrop xrl_home_drop_%zu = {xrl_drop_%zu};\n", i + 1, i + 1);
    }
    if (c->length != appended) c_text(c, "\n");
    if (c->status == XR_LIR_C_OK && c->length != appended) c_text_rotate(c, c->value_helper_at, appended);
}
/* The image is emitted before the code that may name it. Value homes used to
 * be its only readers in some outputs; when no code names it, the image and
 * the tables only it reads are removed so the output has no unused object. */
static void c_value_image_prune(LirC *c) {
    if (c->status != XR_LIR_C_OK || c->value_image_end <= c->value_image_begin) return;
    XR_CHECK(c->value_image_end <= c->length, "the image span lies inside the output");
    if (strstr(c->text + c->value_image_end, "xrl_value_image")) return;
    size_t removed = c->value_image_end - c->value_image_begin;
    memmove(c->text + c->value_image_begin, c->text + c->value_image_end, c->length - c->value_image_end + 1);
    c->length -= removed;
}
