/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_code.h - Cold typed operations over common stable SSA homes
 *
 * KEY CONCEPT:
 *   Code owns raw descriptions only. Managed operands name the common SSA
 *   homes, while scalar and POD locations retain their ordinary bytecode ABI.
 */
#ifndef XRBC_VALUE_CODE_H
#define XRBC_VALUE_CODE_H
#include "base/xchecks.h"
#include "xrbc_value_homes.h"
#include "xray_native_pod.h"
#include "lir/xlir_map.h"
#include "xray_native_value_image.h"
#include "runtime/native/xnative_value_image.h"

/* Check a typed word after its module and home directories are available. */
XR_FUNC bool xr_rbc_value_instruction_valid(const XrRbcModule *, const XrRbcFunction *, size_t pc);

typedef enum XrRbcValueLocationKind {
    XR_RBC_VALUE_NOWHERE, XR_RBC_VALUE_REGISTER, XR_RBC_VALUE_SPILL, XR_RBC_VALUE_AGGREGATE
} XrRbcValueLocationKind;
typedef struct XrRbcValueLocation {
    XrRbcValueLocationKind kind;
    uint32_t index;
} XrRbcValueLocation;

typedef enum XrRbcValueOperation {
#define XR_RBC_VALUE_OP(name, step) XR_RBC_VALUE_##name,
#include "xrbc_value_ops.def"
#undef XR_RBC_VALUE_OP
    XR_RBC_VALUE_OPERATION_COUNT
} XrRbcValueOperation;

typedef struct XrRbcValueAccess {
    XrRbcValueOperation operation;
    /* SSA ids in this function, including borrowed formals. Zero is absent.
     * A scalar operand/result resolves through locations; a managed one uses
     * the real common home, never a register address as an owning place. */
    uint32_t result, source, other;
    /* Literal/module-slot/callee/selected-home-edge ordinal, according to op.
     * CALL arguments are SSA ids in the immutable arguments span; window is
     * its ordinary physical call window. INVOKE uses source as a flag for
     * a selected-edge transfer following each receiver. INVOKE_INDIRECT shares
     * that geometry; index names the callable signature and arguments starts
     * with the callable value, followed by its formals. A Slice result also uses other for
     * its one-based common HomeCall, including the proven actual origin and
     * caller landing. RETURN source names its SSA result and Slice index its
     * one-based common RETURN_TRANSFER event.
     * EDGE uses first/count source/target SSA pairs, count measuring pairs,
     * for type-zero transport absent from common typed homes. Its index is
     * UINT32_MAX when there is no common typed edge, never ambiguous edge zero.
     * A sealed Array capacity ENTRY or LATCH uses a one-based window.
     * CLASS_WRITE has window one when it takes over the one owner of other.
     * COPY has index one when the containers in the result get storage of
     * their own.
     * CLASS_FIELD, CLASS_TAKE and CLASS_WRITE also name a field of the record
     * lent through source. A BINDING_NEW or BINDING_WRITE of a lent inline
     * value has window one when it takes over what the value owns. */
    /* ARRAY/MAP index is the verified catalog role, first/count its complete
     * SSA operands. Mutations operate directly on their binding.
     * A keyed edit of a local integer Map projects source to the one-based
     * Frame slot of its writable binding. */
    /* SLICE index is its closed role, first/count its full SSA operand span.
     * For a fixed NEW, other is the exact image type of the borrowed array.
     * The place is a lent inline home or a State reference, never a lane register.
     * Only NEW over a real State reference uses source=XR_LIR_STATE_REF as the
     * received closed READ binding role, not another SSA operand or write cap.
     * window is a one-based common loan event for construction/END, zero for
     * readers and materialization. Natural bytes never carry a keeper owner. */
    /* STRING_APPEND_OWNED index is its one-based APPEND_TRANSFER event.
     * source moves, other borrows, and result has its own receiving slot. */
    /* STRING_SLICE borrows source, with the start and end SSA ids in other and index. */
    /* STRING_INDEX_OF borrows source and other and names the start SSA id in index. */
    /* STRING_TEST borrows source and other; index is its runtime test ordinal. */
    /* String BINDING accesses and STRING_APPEND_BINDING index their exact
     * common event. A writing access uses window=UINT32_MAX. The receiving
     * binding retains a borrowed formal before it replaces the old owner. */
    /* CELL index is its exact one-based common Cell event. Aliases use other
     * for a physical scope capability; operation hooks keep their normal SSA
     * operands. Scope exit and RELEASE never read retired natural bytes. */
    /* TASK_SPAWN retains the managed values in the ordered argument span
     * and reads the scalar ones. Its window holds XR_RBC_SPAWN_MAIN for main affinity,
     * XR_RBC_SPAWN_BACKGROUND for a background task and XR_RBC_SPAWN_PINNED
     * for a task on a thread of its own. XR_RBC_SPAWN_THREAD, always with
     * XR_RBC_SPAWN_PINNED, starts the body of a Thread handle. */
    uint32_t index, first, count, window;
} XrRbcValueAccess;
/* The argument of a batch that is its callback. */
static inline uint32_t xr_rbc_batch_callback(XrRbcValueOperation operation) {
    return xr_lir_batch_callback(operation == XR_RBC_VALUE_PARALLEL_FILL ? XR_LIR_PARALLEL_FILL : XR_LIR_PARALLEL_RANGE);
}
XR_STATIC_ASSERT(sizeof(XrRbcValueAccess)==32,"ordinary typed access rows occupy thirty-two bytes");
enum { XR_RBC_SPAWN_MAIN = 1, XR_RBC_SPAWN_BACKGROUND = 2, XR_RBC_SPAWN_PINNED = 4, XR_RBC_SPAWN_THREAD = 8 };

/* Where one value of a function is read, derived once per function from its
 * sealed homes, bindings, locations and image. The table is process-local
 * execution data: it is never part of the compiled form, and a table that
 * arrives with code nobody here compiled is not read. Every fact is an
 * offset or an ordinal, because one table serves all activations. */
typedef enum XrRbcPlaceKind {
    XR_RBC_PLACE_NONE,
    XR_RBC_PLACE_SCALAR,  /* a movable register or spill, named by its location */
    XR_RBC_PLACE_FRAME,   /* at is the offset in the activation's payload */
    XR_RBC_PLACE_FORMAL,  /* at is the zero-based ordinal of the formal */
    XR_RBC_PLACE_FIELD,   /* a register holds the address of a field in its sum, or of a part */
    XR_RBC_PLACE_BANK,    /* a movable aggregate, named by its location */
    XR_RBC_PLACE_LITERAL, /* at is the zero-based module literal of a borrowed String */
    XR_RBC_PLACE_CELL,    /* a local binding: slot is its Frame owner slot */
    XR_RBC_PLACE_BINDING  /* a binding of State, a cell payload or a landing */
} XrRbcPlaceKind;
enum {
    XR_RBC_PLACE_BOUND = 1u,    /* read through a binding */
    XR_RBC_PLACE_ALIAS = 2u,    /* the row of the binding that this one borrows */
    XR_RBC_PLACE_INLINE = 4u,
    XR_RBC_PLACE_FUNCTION = 8u,
    XR_RBC_PLACE_SLICE = 16u,
    XR_RBC_PLACE_I64_REF = 32u,
    XR_RBC_PLACE_NONNULL = 64u, /* the owner slot is never empty while the value is live */
    XR_RBC_PLACE_OWNED = 128u,  /* the value has owner slots */
    XR_RBC_PLACE_OWNER = 256u   /* the value is one owner reference and nothing else */
};
typedef struct XrRbcValuePlace {
    uint8_t kind;      /* XrRbcPlaceKind */
    uint8_t type_kind; /* XrtValueKind of the binding's or value's type */
    uint16_t flags;
    uint32_t at, slot, size;
} XrRbcValuePlace;
XR_STATIC_ASSERT(sizeof(XrRbcValuePlace) == 16, "a value place occupies sixteen bytes");
XR_STATIC_ASSERT(XRT_VALUE_KIND_COUNT <= UINT8_MAX, "a value place holds every value kind in one byte");
/* One formal of a planned owner call: a plain scalar copied from caller
 * register from to callee register to, or, with to UINT32_MAX, an owner
 * formal naming caller value from (the call's result for a landing formal). */
typedef struct XrRbcCallFormal {
    uint32_t from, to;
} XrRbcCallFormal;
#define XR_RBC_CALL_PLAN_FORMALS 8u
/* A selected owner call resolved once at emission, compiler-owned code only.
 * callee is NULL where the call keeps resolving its formals each time. A
 * landing argument moves between the two caller slots when they differ. */
typedef struct XrRbcCallPlan {
    const struct XrRbcValueCode *callee;
    const XrRbcCallFormal *formals;
    size_t landing_from, landing_to;
} XrRbcCallPlan;
typedef struct XrRbcValueCode {
    const XrLirValueHomes *homes;
    /* value_count + 1 rows with an unused zero, derived when the compiler
     * seals its own code; NULL in every other description. */
    const XrRbcValuePlace *places;
    const XrRbcValueLocation *locations; /* SSA indexed, including unused zero. */
    uint32_t value_count;
    const uint32_t *parameters; /* Logical LIR parameter SSA ids, in order. */
    uint32_t parameter_count;
    /* Value-indexed error identities of TaskResult, its Nullable wrapper,
     * and its projected Error owner. Zero means no exact business error. */
    const uint32_t *task_value_errors;
    /* Sealed SSA identities of boolean words in a shared scalar register or spill. */
    const uint8_t *boolean_values;
    /* Bit p is set when formal p is a plain scalar; filled after compilation
     * for the first 64 formals, which every register call window covers. */
    uint64_t scalar_formals;
    /* One per formal: the body takes over the owner that arrives in it. NULL
     * when it takes over none; filled after compilation. */
    const uint8_t *adopted_formals;
    uint32_t error_type; /* Exact one-based value image row for a business error. */
    uint32_t task_error_literal; /* One-based resolved metadata for a worker with an error payload. */
    uint32_t task_error_key; /* Nominal error type named by that literal. */
    bool error_unit;
    /* Common String bindings need cold setup before any checked operand borrow.
     * The compiler projects this bit once; ordinary scalar functions never
     * acquire a typed activation or execute a new dispatch path. */
    bool string_binding_setup;
    /* Value -> one-based module literal index of a borrowed String literal,
     * zero otherwise; NULL when the function borrows none. */
    const uint32_t *literals;
    const XrRbcValueAccess *accesses;
    size_t access_count;
    /* One per access, filled only for planned owner calls of compiler-owned
     * code, with call_formals holding their rows; NULL when there are none. */
    const XrRbcCallPlan *call_plans;
    const XrRbcCallFormal *call_formals;
    const uint32_t *arguments;
    size_t argument_count;
    const struct XrtPodDisplay *displays;
    size_t display_count;
} XrRbcValueCode;

static inline bool rbc_value_boolean(const XrRbcValueCode *code, uint32_t value) {
    return code && code->boolean_values && value && value <= code->value_count &&
        ((code->boolean_values[value / 8u] >> (value % 8u)) & 1u);
}

/* The one-based module literal index a borrowed String literal reads. */
static inline uint32_t rbc_value_literal_index(const XrRbcValueCode *code, uint32_t value) {
    return code->literals && value && value <= code->value_count ? code->literals[value] : 0;
}
/* The start of an access's operand span in its function's argument table.
 * A function whose accesses name no operand never allocates that table, and
 * offsetting a null pointer is undefined even by zero, so an access without
 * operands has no span pointer at all. Readers of a span take it from here
 * rather than offsetting the table themselves. */
static inline const uint32_t *rbc_value_arguments(const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    return access.count ? code->arguments + access.first : NULL;
}

/* A plain local owner of one Header: a String, container, class or channel
 * endpoint in its own Frame home, reached directly rather than through a
 * binding, formal, borrow, literal cache or view. The generic path re-derives
 * exactly these facts on every execution; a specialized word relies on them. */
static inline bool rbc_value_header_owner(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    if (!home->type || home->type > image->type_count || home->parameter || home->borrow_source ||
        home->owner_count != 1 || home->size != sizeof(XrtManagedHeader *) || home->byte_count ||
        home->view_workspace ||
        home->view_storage != XR_LIR_SLICE_STORAGE_NONE || home->literal_borrow || home->offset == SIZE_MAX ||
        home->first_owner >= homes->frame.slot_count || !homes->frame.owned_offsets ||
        homes->frame.owned_offsets[home->first_owner] != home->offset ||
        code->locations[value].kind != XR_RBC_VALUE_NOWHERE || (homes->bindings && homes->bindings[value].type))
        return false;
    XrtValueKind kind = image->types[home->type - 1].kind;
    return kind == XRT_VALUE_STRING || kind == XRT_VALUE_CLASS || xrt_value_kind_is_array(kind) ||
        xrt_value_kind_is_map_or_set(kind) || xrt_value_kind_is_handle(kind);
}
/* A member of the landing chain: one Array, String or Map Header that stays
 * in the caller's result landing for the whole call. Owner words reach it through the landing
 * formal's caller owner field, exactly like a borrowed formal. */
static inline bool rbc_value_landing_owner(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !homes->landing_parameter || !code->locations ||
        !value || value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    return home->landing && home->parameter == homes->landing_parameter && home->type &&
        home->type <= image->type_count && home->owner_count == 1 && home->size == sizeof(XrtManagedHeader *) &&
        !home->byte_count && home->offset == SIZE_MAX && home->first_owner == SIZE_MAX &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE &&
        (!homes->bindings || !homes->bindings[value].type) && (xrt_value_kind_is_array(image->types[home->type - 1].kind) ||
            image->types[home->type - 1].kind == XRT_VALUE_STRING ||
            image->types[home->type - 1].kind == XRT_VALUE_MAP_STRING_I64);
}
/* A borrowed formal of one Header. A call records the owner field behind it
 * when some activation's Frame holds that field, and owner reads use the field
 * while this activation runs; without one the read takes the generic step. */
static inline bool rbc_value_header_formal(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !code->parameters || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    return home->parameter && home->parameter <= code->parameter_count &&
        code->parameters[home->parameter - 1] == value && home->type && home->type <= image->type_count &&
        !home->borrow_source && home->owner_count == 1 && home->size == sizeof(XrtManagedHeader *) &&
        !home->byte_count && !home->view_workspace && home->view_storage == XR_LIR_SLICE_STORAGE_NONE && !home->literal_borrow &&
        code->locations[value].kind == XR_RBC_VALUE_NOWHERE && !(homes->bindings && homes->bindings[value].type);
}
/* The Header of a fixed field, in a word of this Frame that owns nothing. */
static inline bool rbc_value_header_lent(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    return home->borrow_source && home->type && home->type <= image->type_count && !home->parameter &&
        home->owner_count == 1 && home->first_owner == SIZE_MAX && home->size == sizeof(XrtManagedHeader *) &&
        !home->byte_count && !home->value_home && !home->view_workspace && !home->literal_borrow &&
        homes->frame.payload_size >= home->size && home->offset <= homes->frame.payload_size - home->size &&
        !(home->offset % _Alignof(XrtManagedHeader *)) && code->locations[value].kind == XR_RBC_VALUE_NOWHERE &&
        !(homes->bindings && homes->bindings[value].type);
}
/* A read operand: a plain local owner, such a borrowed formal or a fixed field. */
static inline bool rbc_value_header_operand(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_owner(image, code, value) || rbc_value_header_formal(image, code, value) ||
        rbc_value_header_lent(image, code, value);
}
/* An edge whose only remaining pair is one direct Header move. */
static inline bool rbc_value_owner_edge(const XrRbcValueCode *code, XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.index == UINT32_MAX || !homes || !homes->edges || access.index >= homes->edge_count ||
        access.count != 1 || access.other || access.window || !code->arguments ||
        access.first > code->argument_count || code->argument_count - access.first < 2) return false;
    const XrLirHomeEdge *edge = &homes->edges[access.index];
    if (!edge->direct_header_move || edge->count != 1 || !homes->transfers ||
        edge->first >= homes->transfer_count) return false;
    const XrLirHomeTransfer *transfer = &homes->transfers[edge->first];
    return code->arguments[access.first] == transfer->source && code->arguments[access.first + 1] == transfer->target;
}
/* A local record or tuple without owner leaves, in its own Frame payload
 * home and reached directly rather than through a binding, formal, borrow,
 * view, shared chain or value-home row. Its value
 * is exactly its bytes, which the generic step publishes on an edge through
 * its static spans. */
static inline bool rbc_value_byte_local(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    if (!image || !image->types || !homes || !homes->values || !code->locations || !value ||
        value > code->value_count || value > homes->value_count) return false;
    const XrLirValueHome *home = &homes->values[value];
    if (!home->type || home->type > image->type_count || home->parameter || home->borrow_source ||
        home->owner_count || !home->size || home->offset == SIZE_MAX || home->size > SIZE_MAX - home->offset ||
        home->view_workspace ||
        home->view_storage != XR_LIR_SLICE_STORAGE_NONE || home->literal_borrow || home->module_array_slot ||
        home->stationary_owner || home->landing || home->value_home || home->temporary_value_home ||
        code->locations[value].kind != XR_RBC_VALUE_NOWHERE || (homes->bindings && homes->bindings[value].type) ||
        (home->byte_count && !homes->bytes) || home->first_bytes > homes->byte_count ||
        home->byte_count > homes->byte_count - home->first_bytes) return false;
    const XrtValueImageType *row = &image->types[home->type - 1];
    if (!xrt_value_kind_has_fields(row->kind) || !xrt_value_image_type_owner_free(row) ||
        row->size != home->size) return false;
    for (size_t b = 0; b < home->byte_count; ++b) {
        XrLirHomeBytes span = homes->bytes[home->first_bytes + b];
        if (span.offset > home->size || span.size > home->size - span.offset) return false;
    }
    return true;
}
/* Two such values of one type whose payload bytes do not overlap. */
static inline bool rbc_value_byte_pair(const XrRbcValueCode *code, uint32_t to, uint32_t from) {
    const XrLirValueHome *a = &code->homes->values[to], *b = &code->homes->values[from];
    return a->type == b->type && a->size == b->size &&
        (a->offset + a->size <= b->offset || b->offset + b->size <= a->offset);
}
enum { XR_RBC_BYTE_EDGE_TRANSFERS = 16 };
/* An edge whose every transfer copies such a value into another of its type
 * or passes it to itself, whose remaining pairs all name typed targets, and
 * whose destinations overlap none of its sources apart from those passed to
 * themselves. The generic transaction snapshots every source and then writes
 * each destination's spans in transfer order, so a value passed to itself
 * keeps its bytes; copying the other spans straight from the unchanged
 * sources in that order writes the same bytes. */
static inline bool rbc_value_byte_edge(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.operation != XR_RBC_VALUE_EDGE || access.result || access.source || access.other || access.window ||
        access.index == UINT32_MAX || !homes || !homes->edges || access.index >= homes->edge_count ||
        !homes->transfers || access.first > code->argument_count ||
        access.count > (code->argument_count - access.first) / 2 || (access.count && !code->arguments)) return false;
    const XrLirHomeEdge *edge = &homes->edges[access.index];
    if (edge->direct_header_move || !edge->count || edge->count > XR_RBC_BYTE_EDGE_TRANSFERS ||
        edge->first > homes->transfer_count || edge->count > homes->transfer_count - edge->first) return false;
    const XrLirHomeTransfer *transfers = homes->transfers + edge->first;
    for (size_t p = 0; p < edge->count; ++p) {
        const XrLirHomeTransfer *transfer = &transfers[p];
        if (transfer->source_workspace || transfer->target_workspace ||
            transfer->borrowed_owner_workspace != SIZE_MAX || transfer->source_storage != XR_LIR_SLICE_STORAGE_NONE ||
            transfer->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE ||
            (transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY &&
                transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE) ||
            !rbc_value_byte_local(image, code, transfer->source) ||
            !rbc_value_byte_local(image, code, transfer->target)) return false;
    }
    for (size_t p = 0; p < edge->count; ++p)
        for (size_t q = 0; q < edge->count; ++q)
            if ((p != q || transfers[p].target != transfers[p].source) &&
                !rbc_value_byte_pair(code, transfers[p].target, transfers[q].source)) return false;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t target = code->arguments[access.first + (size_t)p * 2 + 1];
        if (!target || target > homes->value_count || !homes->values[target].type) return false;
    }
    return true;
}
static inline XrtValueKind rbc_value_home_kind(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return image->types[code->homes->values[value].type - 1].kind;
}
static inline bool rbc_value_register_operand(const XrRbcValueCode *code, uint32_t value) {
    return code->locations && value && value <= code->value_count &&
        (code->locations[value].kind == XR_RBC_VALUE_REGISTER || code->locations[value].kind == XR_RBC_VALUE_SPILL);
}
/* A read Array operand whose backing stores fixed scalars or Strings. */
static inline bool rbc_value_backed_array(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    if (!rbc_value_header_operand(image, code, value)) return false;
    return xrt_value_kind_is_scalar_array(rbc_value_home_kind(image, code, value));
}
/* String reads use a plain local owner. A literal operand of equality or
 * length is materialized: literal cache borrows only serve owned appends and
 * borrowed Map keys. */
static inline bool rbc_value_local_string(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_owner(image, code, value) && rbc_value_home_kind(image, code, value) == XRT_VALUE_STRING;
}
static inline bool rbc_value_read_string(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_header_operand(image, code, value) && rbc_value_home_kind(image, code, value) == XRT_VALUE_STRING;
}
/* A hold or unhold whose operand and result share one local owner slot only
 * starts or ends the view register; the owner stays where it is. */
static inline bool rbc_value_held_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if ((access.operation != XR_RBC_VALUE_ARRAY_HOLD && access.operation != XR_RBC_VALUE_ARRAY_UNHOLD) ||
        access.other || access.first || access.count) return false;
    if (rbc_value_landing_owner(image, code, access.source) && rbc_value_landing_owner(image, code, access.result))
        return true;
    return rbc_value_header_owner(image, code, access.source) && rbc_value_header_owner(image, code, access.result) &&
        code->homes->values[access.source].first_owner == code->homes->values[access.result].first_owner;
}
/* A held String append onto a local or landing owner whose suffix is a read
 * operand or a borrowed literal keeper. */
static inline bool rbc_value_held_append_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_STRING_HELD_APPEND || access.result || access.index || access.count ||
        access.window || access.first || !access.other || access.other > code->value_count ||
        access.other > code->homes->value_count) return false;
    if (!rbc_value_local_string(image, code, access.source) && !rbc_value_landing_owner(image, code, access.source))
        return false;
    const XrLirValueHome *suffix = &code->homes->values[access.other];
    return suffix->literal_borrow ? rbc_value_literal_index(code, access.other) != 0 :
        rbc_value_read_string(image, code, access.other);
}
/* A borrowed String literal, read from the execution's literal table. */
static inline bool rbc_value_literal_keeper(const XrRbcValueCode *code, uint32_t value) {
    return rbc_value_literal_index(code, value) != 0;
}
/* An i64 Map index whose Map and key are local owners and whose result is a
 * register: the word reads both Headers from their slots and probes inline. */
static inline bool rbc_value_map_index_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_MAP || access.index != XR_LIR_MAP_OP_INDEX || access.count != 2 ||
        !code->arguments || access.first > code->argument_count || access.count > code->argument_count - access.first)
        return false;
    const uint32_t *args = rbc_value_arguments(code, access);
    return rbc_value_header_operand(image, code, args[0]) &&
        rbc_value_home_kind(image, code, args[0]) == XRT_VALUE_MAP_STRING_I64 &&
        (rbc_value_read_string(image, code, args[1]) || rbc_value_literal_keeper(code, args[1])) &&
        rbc_value_register_operand(code, access.result);
}
static inline bool rbc_value_array_word(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access, uint32_t operation) {
    if (access.operation != XR_RBC_VALUE_ARRAY || access.index != operation || access.source || access.other ||
        access.window != UINT32_MAX || !code->arguments || access.first > code->argument_count ||
        access.count > code->argument_count - access.first) return false;
    const uint32_t *args = rbc_value_arguments(code, access);
    if (operation == XR_LIR_ARRAY_OP_LEN)
        return access.count == 1 && rbc_value_backed_array(image, code, args[0]) &&
            rbc_value_register_operand(code, access.result);
    if (access.count != 2 || !rbc_value_backed_array(image, code, args[0]) || !rbc_value_register_operand(code, args[1]))
        return false;
    return rbc_value_home_kind(image, code, args[0]) == XRT_VALUE_ARRAY_STRING ?
        rbc_value_local_string(image, code, access.result) : rbc_value_register_operand(code, access.result);
}
/* A read of a local Cell that is not forwarded copies its Header owner into a
 * plain local owner of the same type. */
static inline bool rbc_value_binding_copy(const XrtValueImage *image, const XrRbcValueCode *code,
    XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    if (access.operation != XR_RBC_VALUE_BINDING_READ || access.other || access.first || access.count ||
        access.window || !homes || !homes->bindings || !access.source || access.source > code->value_count ||
        access.source > homes->value_count || !rbc_value_header_owner(image, code, access.result)) return false;
    if (access.index && (!homes->events || access.index > homes->event_count ||
        homes->events[access.index - 1].forwarding_mode || homes->events[access.index - 1].transfer_mode)) return false;
    const XrLirHomeBinding *binding = &homes->bindings[access.source];
    const XrLirValueHome *cell = &homes->values[access.source];
    return binding->type && binding->kind == XR_LIR_HOME_BINDING_LOCAL && !binding->parameter && !binding->source &&
        binding->type == homes->values[access.result].type && !cell->parameter && !cell->borrow_source &&
        binding->first_owner < homes->frame.slot_count && homes->frame.owned_offsets &&
        homes->frame.owned_offsets[binding->first_owner] == binding->offset;
}
/* A binding created from or read back into its owner by a forwarding move,
 * which admission pairs with the release word it replaces. */
static inline bool rbc_value_binding_move(const XrRbcValueCode *code, XrRbcValueAccess access) {
    const XrLirValueHomes *homes = code->homes;
    return (access.operation == XR_RBC_VALUE_BINDING_NEW || access.operation == XR_RBC_VALUE_BINDING_READ) &&
        access.index && homes && homes->events && access.index <= homes->event_count &&
        homes->events[access.index - 1].forwarding_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE;
}
/* A Set or push of an i64 Array through its local binding, carrying the
 * common operation ordinal of a local update. */
/* A scalar without a typed home, a binding or a Frame home. */
static inline bool rbc_value_plain_scalar(const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHomes *homes = code->homes;
    return rbc_value_register_operand(code, value) && (!homes || (homes->values && value <= homes->value_count &&
        !homes->values[value].type && (!homes->bindings || !homes->bindings[value].type)));
}
/* Whether formal p is a plain scalar, from the mask compilation filled. */
static inline bool rbc_value_scalar_formal(const XrRbcValueCode *code, uint32_t p) {
    return p < 64u ? (code->scalar_formals >> p) & 1u : rbc_value_plain_scalar(code, code->parameters[p]);
}
/* Whether the body of CODE takes over the owner in formal p. */
static inline bool rbc_value_adopted_formal(const XrRbcValueCode *code, uint32_t p) {
    return code->adopted_formals && p < code->parameter_count && code->adopted_formals[p];
}
/* A direct call whose every argument is a plain scalar for a scalar formal, or
 * for an owner formal of the same type that its callee borrows, a plain local
 * owner or a borrowed formal of the caller. A landing formal takes over its
 * argument, which a borrowed formal cannot give. Its callee description is the
 * only fact outside the caller's code. */
static inline bool rbc_value_call_word(const XrtValueImage *image, const XrRbcValueCode *code,
    const XrRbcValueCode *callee, XrRbcValueAccess access) {
    if (access.operation != XR_RBC_VALUE_CALL || access.source || access.other || !callee || !callee->locations ||
        callee->error_type || callee->parameter_count != access.count ||
        (access.count && (!callee->parameters || !code->arguments)) || access.first > code->argument_count ||
        access.count > code->argument_count - access.first) return false;
    const XrLirValueHomes *formals = callee->homes;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t from = code->arguments[access.first + p], to = callee->parameters[p];
        if (!to || to > callee->value_count) return false;
        if (rbc_value_plain_scalar(callee, to)) {
            if (!rbc_value_plain_scalar(code, from)) return false;
            continue;
        }
        if (!formals || !formals->values || to > formals->value_count ||
            (formals->bindings && formals->bindings[to].type)) return false;
        const XrLirValueHome *formal = &formals->values[to];
        if (!rbc_value_header_owner(image, code, from) &&
            (formals->landing_parameter == p + 1 || (!rbc_value_header_formal(image, code, from) &&
                !rbc_value_header_lent(image, code, from)))) return false;
        if (!formal->type || formal->type != code->homes->values[from].type ||
            formal->parameter != p + 1 || !formal->owner_count || formal->borrow_source) return false;
    }
    return true;
}
/* Owner words run on an owned activation's Frame view and otherwise take the
 * generic step for the same access. The byte edge moves no owner but follows
 * the same rule. */
static inline bool rbc_value_owner_word(XrRbcOp op) {
    return (op >= XR_RBC_OWNER_DROP && op <= XR_RBC_OWNER_RETURN) || op == XR_RBC_OWNER_MAP_INDEX ||
        op == XR_RBC_OWNER_ARRAY_HOLD || op == XR_RBC_OWNER_ARRAY_UNHOLD || op == XR_RBC_OWNER_ADOPT ||
        op == XR_RBC_OWNER_STRING_APPEND || op == XR_RBC_VALUE_BYTE_EDGE;
}
XR_STATIC_ASSERT(XR_RBC_OWNER_RETURN - XR_RBC_OWNER_DROP == 10, "the eleven owner words are adjacent");
/* Emission and admission select every word from the same admitted access
 * description and its image: a specialized word only where its static
 * premises hold. A direct call
 * also needs its callee's description, which emission supplies only once
 * every function exists; without it a call keeps the generic word. */
static inline XrRbcOp rbc_value_access_opcode(const XrtValueImage *image, const XrRbcValueCode *code, uint32_t index,
    const XrRbcValueCode *callee) {
    if (!code->accesses || index >= code->access_count) return XR_RBC_VALUE_ACCESS;
    XrRbcValueAccess access = code->accesses[index];
    if (access.operation == XR_RBC_VALUE_PARAMETER_ADOPT && rbc_value_header_owner(image, code, access.result))
        return XR_RBC_OWNER_ADOPT;
    if (rbc_value_held_append_word(image, code, access)) return XR_RBC_OWNER_STRING_APPEND;
    if (rbc_value_held_word(image, code, access))
        return access.operation == XR_RBC_VALUE_ARRAY_HOLD ? XR_RBC_OWNER_ARRAY_HOLD : XR_RBC_OWNER_ARRAY_UNHOLD;
    if (access.operation == XR_RBC_VALUE_MAP) {
        if (rbc_value_map_index_word(image, code, access)) return XR_RBC_OWNER_MAP_INDEX;
        if (xr_lir_map_reads_key(access.index)) return XR_RBC_MAP_READ;
        if (access.source && (access.index == XR_LIR_MAP_OP_SET || access.index == XR_LIR_MAP_OP_REMOVE))
            return XR_RBC_MAP_EDIT;
    }
    if (access.operation == XR_RBC_VALUE_STRING_LITERAL && code->homes && code->homes->values &&
        access.result && access.result <= code->homes->value_count &&
        code->homes->values[access.result].literal_borrow) return XR_RBC_STRING_LITERAL_BORROW;
    if (access.operation == XR_RBC_VALUE_DROP && !access.result && !access.other &&
        rbc_value_header_owner(image, code, access.source)) return XR_RBC_OWNER_DROP;
    if (access.operation == XR_RBC_VALUE_COPY && !access.other && !access.index && access.result != access.source &&
        rbc_value_header_owner(image, code, access.result) && rbc_value_header_owner(image, code, access.source) &&
        code->homes->values[access.result].type == code->homes->values[access.source].type)
        return XR_RBC_OWNER_COPY;
    if (access.operation == XR_RBC_VALUE_EDGE && !access.result && !access.source && rbc_value_owner_edge(code, access))
        return XR_RBC_OWNER_EDGE;
    if (rbc_value_byte_edge(image, code, access)) return XR_RBC_VALUE_BYTE_EDGE;
    if (rbc_value_array_word(image, code, access, XR_LIR_ARRAY_OP_GET)) return XR_RBC_OWNER_ARRAY_GET;
    if (rbc_value_array_word(image, code, access, XR_LIR_ARRAY_OP_LEN)) return XR_RBC_OWNER_ARRAY_LEN;
    if (rbc_value_binding_copy(image, code, access)) return XR_RBC_OWNER_CELL_READ;
    if ((access.operation == XR_RBC_VALUE_STRING_EQUAL || access.operation == XR_RBC_VALUE_STRING_NOT_EQUAL) &&
        !access.index && !access.first && !access.count && !access.window &&
        rbc_value_read_string(image, code, access.source) && rbc_value_read_string(image, code, access.other) &&
        rbc_value_register_operand(code, access.result)) return XR_RBC_OWNER_STRING_EQUAL;
    if ((access.operation == XR_RBC_VALUE_STRING_LENGTH || access.operation == XR_RBC_VALUE_STRING_BYTE_LENGTH) &&
        !access.other && !access.index && !access.first && !access.count && !access.window &&
        rbc_value_read_string(image, code, access.source) && rbc_value_register_operand(code, access.result))
        return XR_RBC_OWNER_STRING_LENGTH;
    if (rbc_value_binding_move(code, access)) return XR_RBC_OWNER_BINDING_MOVE;
    if (rbc_value_call_word(image, code, callee, access)) return XR_RBC_OWNER_CALL;
    if (access.operation == XR_RBC_VALUE_RETURN && !access.index && !access.other && !access.result &&
        !access.first && !access.count && !access.window &&
        (!access.source || rbc_value_plain_scalar(code, access.source) ||
            rbc_value_header_owner(image, code, access.source) || rbc_value_landing_owner(image, code, access.source)))
        return XR_RBC_OWNER_RETURN;
    return XR_RBC_VALUE_ACCESS;
}

/* Pair existing bytecode words so both original source positions and
 * transfer facts remain available. The query, a keyed read or an owner Map
 * index, must read this exact keeper. */
static inline bool rbc_literal_map_pair(const XrRbcValueCode *code, uint32_t first, uint32_t second) {
    uint32_t read_op = second & 65535u;
    if (((first >> 8) & 255u) || (read_op != XR_RBC_MAP_READ && read_op != XR_RBC_OWNER_MAP_INDEX) ||
        (first >> 16) >= code->access_count || (second >> 16) >= code->access_count) return false;
    const XrRbcValueAccess literal = code->accesses[first >> 16];
    const XrRbcValueAccess read = code->accesses[second >> 16];
    return rbc_value_access_opcode(NULL, code, first >> 16, NULL) == XR_RBC_STRING_LITERAL_BORROW &&
        (read_op == XR_RBC_MAP_READ ? rbc_value_access_opcode(NULL, code, second >> 16, NULL) == XR_RBC_MAP_READ :
            read.operation == XR_RBC_VALUE_MAP && read.index == XR_LIR_MAP_OP_INDEX) &&
        rbc_value_literal_index(code, literal.result) && read.count == 2 &&
        code->arguments && read.first <= code->argument_count && code->argument_count - read.first >= 2 &&
        code->arguments[(size_t)read.first + 1] == literal.result;
}

/* Fills one row per value of an admitted function, and the unused row zero.
 * It fails only when a Frame offset or slot does not fit its row. */
XR_FUNC bool xr_rbc_value_places(const XrRbcModule *, uint32_t function, XrRbcValuePlace *rows);

typedef struct XrRbcValueRuntime XrRbcValueRuntime;
#endif // XRBC_VALUE_CODE_H
