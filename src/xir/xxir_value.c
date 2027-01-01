/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_value.c - Atomic value ownership and failure-atomic UTF-8 mutation
 *
 * KEY CONCEPT:
 *   Strings retain only their allocation domain; code and execution may die first.
 */
#include "xxir_value.h"
#include "xxir_value_internal.h"
#include "xxir_json_value.h"
#include "xxir_compile_domain.h"
#include "xxir_cell_owner_internal.h"
#include "xxir_cell_read_loan_internal.h"
#include "xxir_view_storage_internal.h"
#include "xxir_view_value_internal.h"
#include "xxir_view_types_internal.h"
#include "xxir_class_origin_internal.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "xxir_type_arena.h"
#include "../types/xty_pool.h"
#include "../types/xty_task_result.h"
#include "xxir_array.h"
#include "xxir_fixed_array.h"
#include "xxir_struct.h"
#include "xxir_class.h"
#include "xxir_enum.h"
#include "xxir_error.h"
#include "xxir_panic.h"
#include "xxir_equal.h"
#include "xxir_format.h"
#include "xxir_nullable.h"
#include "xxir_tuple.h"
#include "xxir_float.h"
#include "../os/os_mem.h"
#include "../base/xmalloc.h"
#include "../base/xchecks.h"
#include "../shared/xr_utf8_core.h"
#include "../shared/xr_string_core.h"
#include "../shared/xr_numeric_core.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "os/os_lock.h"

struct XrXirDomain {
    unsigned char identity[8];
    _Atomic(uint32_t) references;
    uint64_t limit, live_bytes;
    XrCompileResources *compile_resources;
};
typedef struct XirFunction {
    XirObject object;
    XrXirFunctionBinding binding;
} XirFunction;
typedef struct XirCell {
    XirObject object;
    XrXirValue value;
    XrXirCellLoan *borrow_top;
    XrXirCellLoan *prepared_loan;
    bool initialized;
    uint32_t projection_count;
    size_t allocation_bytes;
    /* Whole roots and scoped projections have disjoint storage roles. */
    union {
        XrXirCellAuthority projection_authority;
        struct {
            XrXirCellReadLoan *read_loans, *prepared_read_loan;
            uint64_t read_reserved;
        };
    };
} XirCell;
typedef struct XirView {
    XirObject object;
    XrXirViewStorage storage;
    XrXirValue parent;
    /* Physical dependents keep identity alive without retaining permission. */
    uint32_t children, state;
} XirView;
enum { XIR_VIEW_ACTIVE, XIR_VIEW_RETIRED };
static bool view_value_valid(const XirView *view);
static void view_value_detach(XirView *view);
_Static_assert(sizeof(XrXirCellAuthority)==2*sizeof(XrXirCellReadLoan *)+sizeof(uint64_t),
    "whole-root read links reuse the projection-only authority storage");
static bool cell_projection_valid(const XirCell *cell);
static XrXirValueStatus cell_projection_write(const XrXirValue *cell,
    const XrXirCellAuthority *authority, const XrXirValue *value,
    XrXirValueAdmission *admission);
static bool cell_access(const XirCell *cell, const XrXirCellAuthority *authority);
static bool cell_write_access(const XirCell *cell, const XrXirCellAuthority *authority);
typedef struct XirArray {
    XirObject object;
    unsigned char *data;
    size_t length, capacity;
    XrXirType element;
    uint32_t stride;
} XirArray;
_Static_assert(sizeof(void *) == sizeof(int64_t), "XIR pointer payload width");
_Static_assert(sizeof(XrXirFaultDetail) == 24 && _Alignof(XrXirFaultDetail) == 8,
               "XIR bounds detail layout");

/* The immutable prefix is readable before any generation-specific field.
 * Its fifth byte excludes both supported old atomic-bool representations. */
static const unsigned char domain_identity[8] = {0x58,0x52,0x44,0x4d,0x1f,0x00,0x00,0x01};
_Static_assert(XR_XIR_VALUE_ABI_VERSION==31,"domain identity matches its physical value generation");
_Static_assert(offsetof(XrXirDomain, identity) == 0 &&
    sizeof(_Atomic(uint32_t)) == 4, "domain identity rejects the complete retired prefix");
XR_FUNC bool xr_xir_domain_current(const XrXirDomain *domain) {
    if (!domain) return false;
    _Static_assert(sizeof(uint64_t) == sizeof(domain_identity), "domain identity occupies one exact-width word");
    uint64_t actual, expected;
    memcpy(&actual, domain, sizeof(actual));
    memcpy(&expected, domain_identity, sizeof(expected));
    return actual == expected;
}
static bool admission_domain_current(const XrXirValueAdmission *admission) {
    return !admission || !admission->domain || xr_xir_domain_current(admission->domain);
}

static bool value_object_kind_known(uint32_t kind);
static bool unit_value(const XrXirValue *value) {
    return value && !value->type && !value->reserved && !value->payload;
}
static XirObject *object_pointer(const XrXirValue *value) {
    XirObject *string;
    memcpy(&string, &value->payload, sizeof(string));
    return string;
}
static XirString *string_pointer(const XrXirValue *value) {
    return (XirString *) object_pointer(value);
}
static XrXirValue string_value(XirString *string) {
    XrXirValue value = {XR_XIR_STRING, 0, 0};
    memcpy(&value.payload, &string, sizeof(string));
    return value;
}
/* Built-in carriers own no type arena. */
static bool arena_free_carrier(XrXirType type) {
    return type == XR_XIR_STRING;
}
static bool owned_carrier_type(XrXirType type) {
    return arena_free_carrier(type) || type == XR_XIR_ERROR || type == XR_XIR_JSON_VALUE ||
        ((uint32_t) type >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
         (uint32_t) type < XR_XIR_CONSTRUCTED_TYPE_LIMIT);
}
static bool array_layout(const XrXirTypeArena *arena, XrXirType type,
                         XrXirType *element, uint32_t *stride) {
    const XrXirTypes *types = xr_xir_compile_type_arena_types(arena);
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    XrXirLayout layout = {0};
    if (!node || node->kind != XR_XIR_TYPE_ARRAY || node->parameter_span ||
        !xr_xir_compile_type_arena_layout(arena, node->element, &layout) ||
        layout.alignment > _Alignof(int64_t)) return false;
    *element = node->element; *stride = layout.size;
    return true;
}
static bool array_storage_valid(const XirArray *array) {
    XrXirType element = XR_XIR_UNIT; uint32_t stride = 0;
    return array_layout(array->object.arena, array->object.type, &element, &stride) &&
        array->element == element && array->stride == stride && array->length <= array->capacity &&
        array->capacity <= INT64_MAX && (!stride || array->capacity <= SIZE_MAX / stride) &&
        ((array->capacity != 0 && stride != 0) == (array->data != NULL));
}
static uint32_t array_release_depth(const XrXirTypeArena *arena, XrXirType element);
static bool storage_leaf_value(const XrXirTypeArena *arena,XrXirType type,
    const unsigned char *bytes,uint32_t size,XrXirValue *output) {
    XR_CHECK(bytes && size && size <= sizeof(uint64_t), "compact leaf needs exact payload storage");
    XrXirValue value = {(uint32_t)type, 0, 0};
    uint64_t bits = 0;
    memcpy(&bits, bytes, size);
    if (xr_xir_integer_signed(type) && size < sizeof(bits) &&
        (bits & (UINT64_C(1) << (size * 8 - 1)))) bits |= UINT64_MAX << (size * 8);
    memcpy(&value.payload, &bits, sizeof(bits));
    if (owned_carrier_type(type)) return xr_xir_value_from_payload(arena,type,value.payload,output);
    *output=value;return true;
}
#include "xxir_class_storage.inc.c"
static uint32_t object_storage_kind(uint32_t node_kind) {
    return node_kind == XR_XIR_TYPE_CELL ? XIR_OBJECT_CELL :
        node_kind == XR_XIR_TYPE_CALLABLE ? XIR_OBJECT_FUNCTION : node_kind;
}
static bool value_object_kind_known(uint32_t kind) {
    return !kind || kind == XIR_OBJECT_JSON_VALUE || kind == XIR_OBJECT_CLASS || kind == XIR_OBJECT_CELL ||
        kind == XIR_OBJECT_FUNCTION || kind == XR_XIR_TYPE_ARRAY ||
        kind==XR_XIR_TYPE_FIXED_ARRAY ||
        kind == XR_XIR_TYPE_NOMINAL || kind == XR_XIR_TYPE_NULLABLE ||
        kind == XR_XIR_TYPE_TUPLE || kind==XR_XIR_TYPE_SLICE || kind==XR_XIR_TYPE_MUT_SLICE;
}
static bool class_view_type(const XirObject *object, const XrXirTypeArena *arena, XrXirType expected) {
    return object && object->kind == XIR_OBJECT_CLASS && arena && object->arena == arena &&
        xr_xir_class_is_subtype(xr_xir_compile_type_arena_types(arena), object->type, expected);
}
static bool value_type_argument(const XrXirValue *value,const XrXirTypeArena *arena,XrXirType type) {
    XirObject *object=object_pointer(value);
    if (object->arena != arena) return false;
    const XrXirTypes *types = xr_xir_compile_type_arena_types(arena);
    if (value->type == (uint32_t)type)
        return (uint32_t)type < XR_XIR_CONSTRUCTED_TYPE_BASE || xr_xir_type_node(types, type);
    return class_view_type(object, arena, type) && xr_xir_class_is_subtype(types, (XrXirType)value->type, type);
}
static bool value_header_valid(const XrXirValue *value) {
    if (!value || value->reserved) return false;
    XrXirType type = (XrXirType) value->type;
    if ((uint32_t) type < XR_XIR_CONSTRUCTED_TYPE_BASE &&
        (unit_value(value) || xr_xir_integer_payload_valid(type, value->payload) ||
         xr_xir_float_payload_valid(type, value->payload) ||
         (type == XR_XIR_RUNE && xr_xir_rune_payload_valid(value->payload)) ||
         (type == XR_XIR_BOOL && (value->payload == 0 || value->payload == 1)))) return true;
    if (!owned_carrier_type(type)) return false;
    XirObject *object = object_pointer(value);
    if (!object || !value_object_kind_known(object->kind)) return false;
    if (object->domain && !xr_xir_domain_current(object->domain)) return false;
    if ((type != XR_XIR_ERROR && object->type != type && !class_view_type(object, object->arena, type)) ||
        !object->references) return false;
    if (!object->domain) {
        if (object->kind != XR_XIR_TYPE_NOMINAL || object->release_next) return false;
        const XirNominalValue *record = (const XirNominalValue *)object;
        return !record->count && !record->fields &&
            record == xr_xir_compile_type_arena_empty_variant(object->arena, object->type, record->variant);
    }
    /* Empty-variant descriptors belong to the type arena allocation, never to
     * an execution Domain. Their authentic cache address cannot acquire a
     * second physical owner merely by changing the object header. */
    if(object->kind==XR_XIR_TYPE_NOMINAL &&
        (const XirNominalValue *)object==xr_xir_compile_type_arena_empty_variant(
            object->arena,object->type,((const XirNominalValue *)object)->variant))return false;
    if (type == XR_XIR_ERROR) {
        if (!xr_xir_type_is_enum(xr_xir_compile_type_arena_types(object->arena), object->type)) return false;
        type = object->type;
    }
    if (arena_free_carrier(type))
        return !object->arena && !object->kind;
    if (type == XR_XIR_JSON_VALUE)
        return object->kind == XIR_OBJECT_JSON_VALUE && object->arena;
    const XrXirTypeNode *node = xr_xir_type_node(xr_xir_compile_type_arena_types(object->arena), type);
    if (object->kind == XIR_OBJECT_CLASS)
        return node && !node->parameter_span && xr_xir_type_is_class(xr_xir_compile_type_arena_types(object->arena),type);
    return node && !node->parameter_span && object_storage_kind(node->kind) == object->kind &&
        (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_CELL || node->kind == XR_XIR_TYPE_ARRAY ||
         node->kind == XR_XIR_TYPE_NOMINAL || node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE ||
         node->kind==XR_XIR_TYPE_FIXED_ARRAY ||
         node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
}
static bool value_header_argument(const XrXirValue *value,const XrXirTypeArena *arena,XrXirType type) {
    if (!value_header_valid(value)) return false;
    if (type==XR_XIR_JSON_VALUE) return arena && value->type==XR_XIR_JSON_VALUE && object_pointer(value)->arena==arena;
    if (type==XR_XIR_ERROR || (uint32_t)type>=XR_XIR_CONSTRUCTED_TYPE_BASE)
        return arena && owned_carrier_type((XrXirType)value->type) &&
            value_type_argument(value,arena,type);
    return value->type==(uint32_t)type;
}
static bool task_result_error_header(const XrXirTypeArena *arena,XrXirType bound,
    const XrXirValue *value) {
    if (!value || value->type!=XR_XIR_ERROR || !value_header_argument(value,arena,XR_XIR_ERROR)) return false;
    const XirObject *actual=object_pointer(value);
    return actual->arena == arena && xr_xir_error_bound_accepts(xr_xir_compile_type_arena_types(arena), actual->type, bound);
}
/* Restricting an already admitted Cell needs its body header, not another
 * traversal of the logical aggregate. Payload admission stays independent. */
static bool cell_empty_local(const XirCell *cell) {
    return cell && !cell->initialized && !cell->projection_count &&
        cell->allocation_bytes==sizeof(*cell) && unit_value(&cell->value) &&
        !cell->borrow_top && !cell->prepared_loan && !cell->read_loans && !cell->prepared_read_loan;
}
static bool cell_root_header_valid(const XirCell *cell) {
    if (!cell || cell->projection_count || !cell->initialized ||
        cell->allocation_bytes!=sizeof(*cell)) return false;
    const XrXirValue *content=&cell->value;
    XrXirType element=xr_xir_cell_element(xr_xir_compile_type_arena_types(cell->object.arena),cell->object.type);
    if (!value_header_argument(content,cell->object.arena,element)) return false;
    if (owned_carrier_type(element) && !arena_free_carrier(element)) {
        const XirObject *child=object_pointer(content);
        /* The header check above authenticates received identities across arenas. */
        return child->kind!=XIR_OBJECT_CELL;
    }
    return true;
}
/* The object that a valid header names. */
static bool value_object_valid(const XrXirValue *value) {
    if (!owned_carrier_type((XrXirType) value->type)) return true;
    XirObject *object = object_pointer(value);
    if (object->kind == XIR_OBJECT_JSON_VALUE) {
        const XirNominalValue *box = (const XirNominalValue *)object;
        if (box->variant == XR_XIR_JSON_NULL_ARM) return !box->count && !box->fields;
        if (box->count != 1 || box->fields != (const XrXirValue *)(box + 1)) return false;
        XrXirType member = (XrXirType)box->fields[0].type;
        XrXirJsonArm arm = xr_xir_json_inject_arm(xr_xir_compile_type_arena_types(object->arena), member);
        return arm < XR_XIR_JSON_ARM_COUNT && box->variant == (uint32_t)arm &&
            value_header_argument(&box->fields[0], object->arena, member) &&
            ((arm != XR_XIR_JSON_ARRAY_ARM && arm != XR_XIR_JSON_OBJECT_ARM) ||
             object_pointer(&box->fields[0])->arena == object->arena);
    }
    if(object->kind==XR_XIR_TYPE_FIXED_ARRAY) {
        const XirFixedArray *fixed=(const XirFixedArray *)object;
        const XrXirTypes *types=xr_xir_compile_type_arena_types(object->arena);
        return xr_xir_fixed_array_bytes(types,object->type) &&
            xr_xir_fixed_array_length(types,object->type)==fixed->length && fixed->bytes==(const uint8_t *)(fixed+1);
    }
    if (object->kind==XR_XIR_TYPE_SLICE || object->kind==XR_XIR_TYPE_MUT_SLICE)
        return view_value_valid((const XirView *)object);
    if (object->kind == XIR_OBJECT_CLASS) {
        const XrXirStorageLayout *layout=class_body_layout(object);
        const XrXirTypeNode *node=xr_xir_type_node(xr_xir_compile_type_arena_types(object->arena),object->type);
        if (!layout || !node || layout->field_count != node->nominal.field_count) return false;
        if (!class_allocation_valid(object)) return false;
        return true;
    }
    if (object->kind == XR_XIR_TYPE_TUPLE) {
        const XirTuple *tuple=(const XirTuple *)object;
        const XrXirTypeNode *node=xr_xir_tuple_signature(xr_xir_compile_type_arena_types(object->arena),object->type);
        if (!node || !node->parameters || tuple->count!=node->parameter_count ||
            tuple->fields!=(const XrXirValue *)(tuple+1)) return false;
        for (uint32_t i=0;i<tuple->count;++i) {
            const XrXirValue *field=&tuple->fields[i];
            if (!value_header_argument(field,object->arena,node->parameters[i].type)) return false;
        }
        return true;
    }
    if (object->kind == XR_XIR_TYPE_NULLABLE) {
        const XirNominalValue *record = (const XirNominalValue *)object;
        const XrXirTypeNode *node = xr_xir_type_node(xr_xir_compile_type_arena_types(object->arena), object->type);
        return record->variant <= 1 && record->count == record->variant &&
            (record->count ? record->fields == (const XrXirValue *)(record + 1) &&
                value_header_argument(&record->fields[0],object->arena,node->element) :
                record->fields == NULL);
    }
    if (object->kind == XR_XIR_TYPE_NOMINAL) {
        const XirNominalValue *record = (const XirNominalValue *) object;
        const XrXirTypes *types = xr_xir_compile_type_arena_types(object->arena);
        const XrXirTypeNode *node = xr_xir_type_node(types, object->type);
        const XrXirNominalIdentity *identity = &types->nominals->identities[node->nominal.declaration];
        uint32_t begin = 0, count = node->nominal.field_count;
        if (identity->kind == XR_XIR_NOMINAL_ENUM) {
            if (record->variant >= identity->variant_count) return false;
            begin = identity->variants[record->variant].field_begin;
            count = identity->variants[record->variant].field_count;
            if (!count) return !object->domain && !record->count && !record->fields &&
                record == xr_xir_compile_type_arena_empty_variant(object->arena, object->type, record->variant);
        } else if (identity->kind != XR_XIR_NOMINAL_STRUCT || record->variant) return false;
        if (record->count != count || record->fields != (const XrXirValue *) (record + 1)) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (!value_header_argument(&record->fields[i],object->arena,node->nominal.fields[begin+i])) return false;
        XrXirTaskResultType outcome={0};
        if (xr_xir_task_result_type_info(types,object->type,&outcome)) {
            if (record->variant==XR_XIR_TASK_RESULT_ERROR &&
                !task_result_error_header(object->arena,outcome.error,&record->fields[0])) return false;
        }
        return true;
    }
    if (object->kind == XR_XIR_TYPE_ARRAY) return array_storage_valid((XirArray *) object);
    if (object->kind == XIR_OBJECT_FUNCTION) {
        const XirFunction *function = (const XirFunction *)object;
        const XrXirFunctionBinding *binding = &function->binding;
        size_t count = binding->capture_count;
        return binding->owner && binding->release &&
            count <= (SIZE_MAX - sizeof(*function)) / sizeof(XrXirValue) &&
            binding->captures == (count ? (const XrXirValue *)(function + 1) : NULL);
    }
    if (object->kind == XIR_OBJECT_CELL) {
        const XirCell *cell = (const XirCell *)object;
        if (cell->projection_count) return cell_projection_valid(cell);
        if(!cell->initialized)return cell_empty_local(cell);
        /* The content is never another cell. */
        return cell_root_header_valid(cell) && value_object_valid(&cell->value);
    }
    return true;
}
XR_FUNC bool xr_xir_value_valid(const XrXirValue *value) {
    return value_header_valid(value) && value_object_valid(value);
}
XR_FUNC const XrXirTypeArena *xr_xir_value_arena(const XrXirValue *value) {
    return xr_xir_value_valid(value) && owned_carrier_type((XrXirType) value->type) ?
        object_pointer(value)->arena : NULL;
}
XR_FUNC bool xr_xir_value_argument(const XrXirValue *value, const XrXirTypeArena *arena, XrXirType type) {
    if (!value || !xr_xir_value_valid(value)) return false;
    if (type == XR_XIR_JSON_VALUE) return arena && value->type == XR_XIR_JSON_VALUE && object_pointer(value)->arena == arena;
    if (type == XR_XIR_ERROR || (uint32_t) type >= XR_XIR_CONSTRUCTED_TYPE_BASE)
        return arena && owned_carrier_type((XrXirType)value->type) &&
            value_type_argument(value,arena,type);
    return type != XR_XIR_UNIT && value->type==(uint32_t)type;
}
XR_FUNC bool xr_xir_value_from_payload(const XrXirTypeArena *arena,XrXirType expected,
    int64_t payload,XrXirValue *output) {
    if (!output) return false;
    XrXirValue value={(uint32_t)expected,0,payload};
    if (owned_carrier_type(expected)) {
        if (!payload) return false;
        XirObject *object=object_pointer(&value);
        if (object->kind==XIR_OBJECT_CLASS) {
            if (!class_view_type(object, arena, expected)) return false;
        } else if (expected!=XR_XIR_ERROR) value.type=(uint32_t)object->type;
    }
    if (!xr_xir_value_argument(&value,arena,expected)) return false;
    *output=value;return true;
}
/* Admission against the live-byte limit. */
static bool domain_fits(const XrXirDomain *domain, uint64_t bytes) {
    uint64_t used = domain->live_bytes;
    return used <= domain->limit && bytes <= domain->limit - used;
}
static XrXirValueStatus domain_compile_status(XrCompileResourceStatus status) {
    return status == XR_COMPILE_RESOURCE_OK ? XR_XIR_VALUE_OK :
        status == XR_COMPILE_RESOURCE_OUT_OF_MEMORY ? XR_XIR_VALUE_OOM :
        status == XR_COMPILE_RESOURCE_MEMORY_LIMIT ? XR_XIR_VALUE_MEMORY_LIMIT :
        status == XR_COMPILE_RESOURCE_OVERFLOW ? XR_XIR_VALUE_OVERFLOW : XR_XIR_VALUE_BAD_ARGUMENT;
}
XR_FUNC XrXirValueStatus xr_xir_compile_value_domain_borrow(XrCompileResources *resources,
    const XrXirValue *value, const XrXirTypeArena *arena, XrXirDomain **output) {
    if (!resources || !value || !output || *output ||
        (value->type!=XR_XIR_STRING && (!arena || value->type<XR_XIR_CONSTRUCTED_TYPE_BASE ||
            value->type>=XR_XIR_CONSTRUCTED_TYPE_LIMIT)))
        return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!xr_xir_value_argument(value,arena,(XrXirType)value->type)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XirObject *object=object_pointer(value);
    if (object->type!=XR_XIR_STRING && object->kind!=XR_XIR_TYPE_ARRAY && object->kind!=XR_XIR_TYPE_NOMINAL &&
        object->kind!=XR_XIR_TYPE_NULLABLE && object->kind!=XR_XIR_TYPE_TUPLE &&
        object->kind!=XR_XIR_TYPE_FIXED_ARRAY) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!object->domain || object->domain->compile_resources!=resources)
        return XR_XIR_VALUE_BAD_ARGUMENT;
    *output=object->domain;return XR_XIR_VALUE_OK;
}
XR_FUNC XrXirValueStatus xr_xir_compile_domain_new(XrCompileResources *resources,
    uint64_t limit, XrXirDomain **output) {
    if (!resources || !output || *output) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (limit < sizeof(XrXirDomain)) return XR_XIR_VALUE_LIMIT;
    XrXirDomain *domain = NULL;
    XrXirValueStatus status = domain_compile_status(
        xr_compile_resources_calloc(resources, 1, sizeof(*domain), (void **)&domain));
    if (status != XR_XIR_VALUE_OK) return status;
    memcpy(domain->identity, domain_identity, sizeof(domain_identity));
    atomic_init(&domain->references, 1);
    domain->limit = limit;
    domain->compile_resources = resources;
    domain->live_bytes = sizeof(*domain);
    *output = domain;
    return XR_XIR_VALUE_OK;
}
XR_FUNC bool xr_xir_domain_retain(XrXirDomain *domain) {
    return xr_xir_domain_current(domain) && xr_xir_reference_retain(&domain->references);
}
XR_FUNC void xr_xir_domain_drop(XrXirDomain *domain) {
    if (!domain) return;
    XR_CHECK(xr_xir_domain_current(domain), "domain drop requires its actual storage generation");
    if (!xr_xir_reference_release(&domain->references)) return;
    XR_CHECK(domain->live_bytes == sizeof(*domain), "domain still owns storage");
    xr_compile_resources_free(domain);
}
XR_FUNC void *xr_xir_domain_allocate(XrXirDomain *domain, size_t bytes, XrXirValueStatus *status) {
    if (!xr_xir_domain_current(domain) || !status) {
        if (status) *status = XR_XIR_VALUE_BAD_ARGUMENT;
        return NULL;
    }
    if (!domain_fits(domain, bytes)) {
        *status = XR_XIR_VALUE_LIMIT;
        return NULL;
    }
    void *memory = NULL;
    *status = domain_compile_status(xr_compile_resources_alloc(domain->compile_resources, bytes, &memory));
    if (memory) domain->live_bytes += bytes;
    return memory;
}
XR_FUNC void xr_xir_domain_deallocate(XrXirDomain *domain, void *memory, size_t bytes) {
    XR_CHECK(memory && domain->live_bytes >= bytes, "invalid value storage release");
    xr_compile_resources_free(memory);
    domain->live_bytes -= bytes;
}
/* Replace a storage block by a larger one. Failure keeps the original. */
static XrXirValueStatus domain_grow(XrXirDomain *domain, void **memory, size_t bytes, size_t extra) {
    if (!domain_fits(domain, extra)) return XR_XIR_VALUE_LIMIT;
    XrXirValueStatus status = domain_compile_status(
        xr_compile_resources_resize(domain->compile_resources, memory, bytes));
    if (status == XR_XIR_VALUE_OK) domain->live_bytes += extra;
    return status;
}
static XrXirValueStatus string_resize(XirString *string, size_t capacity) {
    void *replacement = string->bytes;
    XrXirValueStatus status = domain_grow(string->object.domain, &replacement, capacity, capacity - string->capacity);
    if (status != XR_XIR_VALUE_OK) return status;
    string->bytes = replacement;
    string->capacity = capacity;
    return XR_XIR_VALUE_OK;
}
static size_t string_capacity(size_t required) {
    size_t capacity = 16;
    while (capacity < required && capacity <= SIZE_MAX / 2) capacity *= 2;
    return capacity < required ? required : capacity;
}
static XrXirValueStatus string_allocate(XrXirDomain *domain, size_t length, XirString **output) {
    if (!xr_xir_domain_current(domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    *output = NULL;
    if (length == SIZE_MAX) return XR_XIR_VALUE_LIMIT;
    if (!xr_xir_domain_retain(domain)) return XR_XIR_VALUE_REFCOUNT_LIMIT;
    XrXirValueStatus status = XR_XIR_VALUE_OK;
    XirString *string = xr_xir_domain_allocate(domain, sizeof(*string), &status);
    if (string) {
        string->capacity = string_capacity(length + 1);
        string->bytes = xr_xir_domain_allocate(domain, string->capacity, &status);
        if (string->bytes) {
            string->object.references = 1;
            string->object.domain = domain;
            string->object.type = XR_XIR_STRING;
            string->object.arena = NULL; string->object.kind = 0;
            string->length = length;
            string->runes = 0;
            string->bytes[length] = 0;
            *output = string;
            return XR_XIR_VALUE_OK;
        }
        xr_xir_domain_deallocate(domain, string, sizeof(*string));
    }
    xr_xir_domain_drop(domain);
    return status;
}
XR_FUNC XrXirValueStatus xr_xir_string_new(XrXirDomain *domain, const char *bytes,
                                  size_t length, XrXirValue *output) {
    if (!xr_xir_domain_current(domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!xr_xir_domain_current(domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!domain || !unit_value(output) || (length && !bytes)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (length == SIZE_MAX) return XR_XIR_VALUE_LIMIT;
    XrUtf8ScanResult scan = xr_utf8_core_scan_strict((const uint8_t *) bytes, length);
    if (scan.error != XR_UTF8_OK) return XR_XIR_VALUE_BAD_UTF8;
    XirString *string = NULL;
    XrXirValueStatus status = string_allocate(domain, length, &string);
    if (status != XR_XIR_VALUE_OK) return status;
    if (length) memcpy(string->bytes, bytes, length);
    string->runes = scan.rune_count;
    *output = string_value(string);
    return XR_XIR_VALUE_OK;
}
static bool empty_enum_object(const XirObject *object) {
    return object->kind == XR_XIR_TYPE_NOMINAL &&
        !((const XirNominalValue *) object)->count &&
        xr_xir_type_is_enum(xr_xir_compile_type_arena_types(object->arena), object->type);
}
XR_FUNC XrXirValueStatus xr_xir_value_copy(const XrXirValue *source, XrXirValue *output) {
    if (!unit_value(output) || !source || !xr_xir_value_valid(source)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (owned_carrier_type((XrXirType) source->type)) {
        XirObject *object = object_pointer(source);
        if (xr_xir_compile_type_arena_borrowed(object->arena,(XrXirType)source->type)&XR_XIR_VIEW_MUTABLE)
            return XR_XIR_VALUE_BAD_ARGUMENT;
        /* Empty enum storage belongs to its arena, with no value domain. */
        if (!(empty_enum_object(object) ? xr_xir_compile_type_arena_retain(object->arena) :
            xir_object_retain(object))) return XR_XIR_VALUE_REFCOUNT_LIMIT;
    }
    *output = *source;
    return XR_XIR_VALUE_OK;
}
static void queue_release(const XrXirValue *value, XirObject **pending) {
    XR_CHECK(xr_xir_value_valid(value), "invalid nested owned value release");
    if (!owned_carrier_type((XrXirType) value->type)) return;
    XirObject *object = object_pointer(value);
    if (empty_enum_object(object)) { xr_xir_compile_type_arena_drop(object->arena); return; }
    if (object->kind==XR_XIR_TYPE_MUT_SLICE || object->kind==XR_XIR_TYPE_SLICE) {
        XirView *view=(XirView *)object;
        if (view->state==XIR_VIEW_ACTIVE && object->references==view->children+1u) view_value_detach(view);
    }
    if (xir_object_release(object)) {
        object->release_next = *pending; *pending = object;
    }
}
#include "xxir_storage_cursor.inc.c"
static uint32_t array_release_depth(const XrXirTypeArena *arena, XrXirType element) {
    if (!inline_nominal_type(xr_xir_compile_type_arena_types(arena), element)) return 0;
    const XrXirStorageLayout *layout = xr_xir_compile_type_arena_storage(arena, element);
    return layout ? layout->owned_depth : 0;
}
static uint64_t array_header_bytes(const XrXirTypeArena *arena, XrXirType element) {
    _Static_assert(_Alignof(XirArray) >= _Alignof(StorageFrame), "array tail aligns release frames");
    return sizeof(XirArray) + (uint64_t)array_release_depth(arena, element) * sizeof(StorageFrame);
}
static bool array_owned_elements(const XirArray *array) {
    if (inline_nominal_type(xr_xir_compile_type_arena_types(array->object.arena), array->element))
        return array_release_depth(array->object.arena, array->element) != 0;
    return owned_carrier_type(array->element);
}
typedef struct ClassAllocation {
    size_t bytes, release_offset;
    uint32_t release_capacity;
} ClassAllocation;
static XrXirValueStatus class_allocation_layout(XrXirValueAdmission *admission,
    XrXirType type, ClassAllocation *output) {
    if (!admission_domain_current(admission)) return XR_XIR_VALUE_BAD_ARGUMENT;
    const XrXirTypeNode *node=xr_xir_type_node(xr_xir_compile_type_arena_types(admission->arena),type);
    const XrXirStorageLayout *layout=xr_xir_compile_type_arena_storage(admission->arena,type);
    if (!node || !layout) return XR_XIR_VALUE_LIMIT;
    uint32_t depth=0;
    for (uint32_t f=0;f<node->nominal.field_count;++f) {
        uint32_t current=array_release_depth(admission->arena,node->nominal.fields[f]);
        if (current>depth) depth=current;
    }
    uint64_t offset=sizeof(XirClassObject)+(uint64_t)layout->body.size;
    if (depth) {
        uint64_t alignment=_Alignof(StorageFrame);
        offset+=(alignment-offset%alignment)%alignment;
    }
    uint64_t bytes=offset+(uint64_t)depth*sizeof(StorageFrame);
    if (bytes>SIZE_MAX) return XR_XIR_VALUE_LIMIT;
    *output=(ClassAllocation){(size_t)bytes,(size_t)offset,depth};
    return XR_XIR_VALUE_OK;
}
static bool class_allocation_valid(const XirObject *object) {
    if (!object || object->kind != XIR_OBJECT_CLASS ||
        !xr_xir_domain_current(object->domain)) return false;
    const XirClassObject *instance=(const XirClassObject *)object;
    const XrXirStorageLayout *layout=class_body_layout(object);
    if (!layout || (instance->loan_state & ~(uint32_t)XIR_CLASS_ORIGIN_VALID)) return false;
    uint64_t body_end=sizeof(*instance)+(uint64_t)layout->body.size;
    uint64_t frames=(uint64_t)instance->release_capacity*sizeof(StorageFrame);
    return body_end<=instance->allocation_bytes && instance->release_offset>=body_end &&
        instance->release_offset<=instance->allocation_bytes &&
        frames<=instance->allocation_bytes-instance->release_offset &&
        (!frames || !(instance->release_offset%_Alignof(StorageFrame)));
}
static void class_release_fields(XirObject *object, uint32_t count, XirObject **pending) {
    XirClassObject *instance=(XirClassObject *)object;
    const XrXirTypeNode *node=xr_xir_type_node(xr_xir_compile_type_arena_types(object->arena),object->type);
    const XrXirStorageLayout *layout=class_body_layout(object);
    StorageFrame *frames=instance->release_capacity ?
        (StorageFrame *)((unsigned char *)object+instance->release_offset) : NULL;
    const unsigned char *body=(const unsigned char *)(instance+1);
    XR_CHECK(layout && count<=node->nominal.field_count,"class release retains exact initialized fields");
    while(count) {
        uint32_t f=--count;StorageCursor cursor={0};
        StorageSpan span={node->nominal.fields[f],body+layout->field_offsets[f]};
        XR_CHECK(storage_cursor_init(object->arena,span,frames,instance->release_capacity,true,&cursor)==XR_XIR_VALUE_OK,
            "class destruction uses its retained release workspace");
        storage_queue_release(&cursor,UINT64_MAX,pending);
    }
}
static void release_pending(XirObject *pending) {
    while (pending) {
        XirObject *object = pending; pending = object->release_next;
        XrXirDomain *domain = object->domain;
        XrXirTypeArena *arena = object->arena;
        if (object->type == XR_XIR_STRING) {
            XirString *string = (XirString *) object;
            xr_xir_domain_deallocate(domain, string->bytes, string->capacity);
            xr_xir_domain_deallocate(domain, string, sizeof(*string));
        } else if (object->kind==XR_XIR_TYPE_SLICE || object->kind==XR_XIR_TYPE_MUT_SLICE) {
            XirView *view=(XirView *)object;
            XR_CHECK(!view->children,"view retirement follows all physical child pins");
            if (view->state==XIR_VIEW_RETIRED) xr_xir_value_drop(&view->storage.root);
            else xr_xir_view_storage_end(&view->storage);
            if (!unit_value(&view->parent)) {
                XirView *parent=(XirView *)object_pointer(&view->parent);
                XR_CHECK(parent->children,"a child retires its exact parent reservation");
                --parent->children;queue_release(&view->parent,&pending);
            }
            xr_xir_domain_deallocate(domain,view,sizeof(*view));
        } else if (object->kind == XIR_OBJECT_CELL) {
            XirCell *cell = (XirCell *) object;
            XR_CHECK(cell->projection_count || (!cell->read_loans && !cell->prepared_read_loan),
                "read loan callers pin their actual root until retirement");
            queue_release(&cell->value, &pending);
            xr_xir_domain_deallocate(domain, cell, cell->allocation_bytes);
        } else if (object->kind == XIR_OBJECT_FUNCTION) {
            XirFunction *function = (XirFunction *) object;
            XrXirFunctionBinding binding = function->binding;
            for (uint32_t i = 0; i < binding.capture_count; ++i)
                queue_release(&binding.captures[i], &pending);
            xr_xir_domain_deallocate(domain, function, sizeof(*function) +
                (size_t) binding.capture_count * sizeof(XrXirValue));
            binding.release(binding.owner);
        } else if (object->kind == XIR_OBJECT_CLASS) {
            const XrXirStorageLayout *layout=class_body_layout(object);
            XR_CHECK(layout, "class release requires its retained body layout");
            class_release_fields(object,layout->field_count,&pending);
            xr_xir_domain_deallocate(domain, object, ((XirClassObject *)object)->allocation_bytes);
        } else if(object->kind==XR_XIR_TYPE_FIXED_ARRAY) {
            XirFixedArray *fixed=(XirFixedArray *)object;
            xr_xir_domain_deallocate(domain,fixed,sizeof(*fixed)+(size_t)
                xr_xir_fixed_array_bytes(xr_xir_compile_type_arena_types(object->arena),object->type));
        } else if (object->kind == XR_XIR_TYPE_TUPLE) {
            XirTuple *tuple=(XirTuple *)object;
            for (uint32_t i=tuple->count;i;--i) queue_release(&tuple->fields[i-1],&pending);
            xr_xir_domain_deallocate(domain,tuple,sizeof(*tuple)+(size_t)tuple->count*sizeof(XrXirValue));
        } else if (object->kind == XR_XIR_TYPE_NOMINAL || object->kind == XR_XIR_TYPE_NULLABLE ||
                   object->kind == XIR_OBJECT_JSON_VALUE) {
            XirNominalValue *record = (XirNominalValue *) object;
            for (uint32_t i = record->count; i; --i) queue_release(&record->fields[i - 1], &pending);
            xr_xir_domain_deallocate(domain, record, sizeof(*record) + (size_t) record->count * sizeof(XrXirValue));
        } else if (object->kind == XR_XIR_TYPE_ARRAY) {
            XirArray *array = (XirArray *) object;
            uint32_t depth = array_release_depth(arena, array->element);
            for (size_t i = 0; array_owned_elements(array) && i < array->length; ++i) {
                StorageCursor cursor = {0};
                StorageSpan span = {array->element, array->data ? array->data + i * array->stride : NULL};
                XR_CHECK(storage_cursor_init(arena, span, depth ? (StorageFrame *)(array + 1) : NULL,
                    depth, true, &cursor) == XR_XIR_VALUE_OK,
                    "array release requires its sealed storage layout");
                storage_queue_release(&cursor, UINT64_MAX, &pending);
            }
            if (array->data) xr_xir_domain_deallocate(domain, array->data, array->capacity * array->stride);
            xr_xir_domain_deallocate(domain, array, (size_t)array_header_bytes(arena, array->element));
        } else {
            XR_CHECK(false, "unknown owned value kind");
        }
        xr_xir_compile_type_arena_drop(arena);
        xr_xir_domain_drop(domain);
    }
}
XR_FUNC void xr_xir_value_drop(XrXirValue *value) {
    if (!value) return;
    XR_CHECK(xr_xir_value_valid(value), "invalid owned value release");
    XirObject *pending = NULL;
    queue_release(value, &pending);
    *value = (XrXirValue) {0};
    release_pending(pending);
}
XR_FUNC XrXirValueStatus xr_xir_string_append(XrXirValue *destination, const XrXirValue *suffix) {
    if (!xr_xir_value_argument(destination, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(suffix, NULL, XR_XIR_STRING)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XirString *left = string_pointer(destination), *right = string_pointer(suffix);
    if (!right->length) return XR_XIR_VALUE_OK;
    if (right->length >= SIZE_MAX - left->length) return XR_XIR_VALUE_LIMIT;
    size_t length = left->length + right->length, runes = left->runes + right->runes;
    if (xir_object_unique(&left->object)) {
        if (length + 1 > left->capacity) {
            XrXirValueStatus status = string_resize(left, string_capacity(length + 1));
            if (status != XR_XIR_VALUE_OK) return status;
        }
        memmove(left->bytes + left->length, right->bytes, right->length);
        left->length = length;
        left->runes = runes;
        left->bytes[length] = 0;
        return XR_XIR_VALUE_OK;
    }
    XirString *replacement = NULL;
    XrXirValueStatus status = string_allocate(left->object.domain, length, &replacement);
    if (status != XR_XIR_VALUE_OK) return status;
    memcpy(replacement->bytes, left->bytes, left->length);
    memcpy(replacement->bytes + left->length, right->bytes, right->length);
    replacement->runes = runes;
    xr_xir_value_drop(destination);
    *destination = string_value(replacement);
    return XR_XIR_VALUE_OK;
}
#include "xxir_string_place.inc.c"
XR_FUNC bool xr_xir_string_view(const XrXirValue *value, const char **bytes, size_t *length) {
    if (!bytes || !length || !xr_xir_value_argument(value, NULL, XR_XIR_STRING)) return false;
    XirString *string = string_pointer(value);
    *bytes = string->bytes;
    *length = string->length;
    return true;
}
XR_FUNC XrXirValueStatus xr_xir_string_length(const XrXirValue *value, int64_t *length) {
    size_t count;
    if (!length || !xr_xir_string_runes(value, &count)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (count > INT64_MAX) return XR_XIR_VALUE_LIMIT;
    *length = (int64_t) count;
    return XR_XIR_VALUE_OK;
}
XR_FUNC bool xr_xir_string_equal(const XrXirValue *left, const XrXirValue *right, bool *equal) {
    if (!equal || !xr_xir_value_argument(left, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(right, NULL, XR_XIR_STRING)) return false;
    const XirString *a = string_pointer(left), *b = string_pointer(right);
    *equal = a == b || (a->length == b->length && (!a->length || !memcmp(a->bytes, b->bytes, a->length)));
    return true;
}
XR_FUNC bool xr_xir_string_compare(const XrXirValue *left, const XrXirValue *right, int *output) {
    const char *a=NULL, *b=NULL; size_t ac=0,bc=0;
    if (!output || !xr_xir_string_view(left,&a,&ac) || !xr_xir_string_view(right,&b,&bc)) return false;
    size_t common=ac<bc?ac:bc; int order=common?memcmp(a,b,common):0;
    *output=order<0?-1:order>0?1:ac<bc?-1:ac>bc?1:0; return true;
}
XR_FUNC bool xr_xir_string_contains(const XrXirValue *value, const XrXirValue *pattern, bool *result) {
    if (!result || !xr_xir_value_argument(value, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(pattern, NULL, XR_XIR_STRING)) return false;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    *result = xr_string_core_contains(text->bytes, text->length, search->bytes, search->length);
    return true;
}
XR_FUNC bool xr_xir_string_starts_with(const XrXirValue *value, const XrXirValue *pattern, bool *result) {
    if (!result || !xr_xir_value_argument(value, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(pattern, NULL, XR_XIR_STRING)) return false;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    *result = xr_string_core_starts_with(text->bytes, text->length, search->bytes, search->length);
    return true;
}
XR_FUNC bool xr_xir_string_ends_with(const XrXirValue *value, const XrXirValue *pattern, bool *result) {
    if (!result || !xr_xir_value_argument(value, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(pattern, NULL, XR_XIR_STRING)) return false;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    *result = xr_string_core_ends_with(text->bytes, text->length, search->bytes, search->length);
    return true;
}
static XrXirValueStatus string_search_arguments(const XrXirValue *value,
    const XrXirValue *pattern, int64_t *result) {
    if (!result || !xr_xir_value_argument(value, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(pattern, NULL, XR_XIR_STRING)) return XR_XIR_VALUE_BAD_ARGUMENT;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    if (text->runes > INT64_MAX || text->length > PTRDIFF_MAX || search->length > PTRDIFF_MAX)
        return XR_XIR_VALUE_LIMIT;
    return XR_XIR_VALUE_OK;
}
XR_FUNC XrXirValueStatus xr_xir_string_index_of(const XrXirValue *value,
    const XrXirValue *pattern, int64_t start, int64_t *result) {
    XrXirValueStatus status = string_search_arguments(value, pattern, result);
    if (status != XR_XIR_VALUE_OK) return status;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    if (start < 0 || (uint64_t) start > text->runes) return XR_XIR_VALUE_BOUNDS;
    if (!search->length) { *result = start; return XR_XIR_VALUE_OK; }
    if ((uint64_t) start == text->runes) { *result = -1; return XR_XIR_VALUE_OK; }
    size_t offset = (size_t) start;
    bool ascii = text->length == text->runes;
    if (!ascii && !xr_string_core_utf8_rune_at(text->bytes, text->length, (size_t) start, NULL, &offset))
        return XR_XIR_VALUE_BAD_ARGUMENT;
    ptrdiff_t found = xr_string_core_index_of(text->bytes + offset, text->length - offset,
        search->bytes, search->length);
    *result = found < 0 ? -1 : start + (int64_t) (ascii ? (size_t) found :
        xr_string_core_utf8_rune_count(text->bytes + offset, (size_t) found));
    return XR_XIR_VALUE_OK;
}
XR_FUNC XrXirValueStatus xr_xir_string_last_index_of(const XrXirValue *value,
    const XrXirValue *pattern, int64_t *result) {
    XrXirValueStatus status = string_search_arguments(value, pattern, result);
    if (status != XR_XIR_VALUE_OK) return status;
    const XirString *text = string_pointer(value), *search = string_pointer(pattern);
    if (!search->length) { *result = (int64_t) text->runes; return XR_XIR_VALUE_OK; }
    ptrdiff_t found = xr_string_core_last_index_of(text->bytes, text->length, search->bytes, search->length);
    *result = found < 0 ? -1 : (text->length == text->runes ? (int64_t) found :
        (int64_t) xr_string_core_utf8_rune_count(text->bytes, (size_t) found));
    return XR_XIR_VALUE_OK;
}
XR_FUNC bool xr_xir_string_runes(const XrXirValue *value, size_t *count) {
    if (!count || !xr_xir_value_argument(value, NULL, XR_XIR_STRING)) return false;
    *count = string_pointer(value)->runes;
    return true;
}

XR_FUNC void xr_xir_owned_slot_clear(void *frame, uint32_t offset) {
    XrXirValue old = {XR_XIR_STRING, 0, 0};
    memcpy(&old.payload, (char *) frame + offset, sizeof(old.payload));
    if (old.payload) {
        old.type = (uint32_t) object_pointer(&old)->type;
        xr_xir_value_drop(&old);
    }
    memset((char *) frame + offset, 0, sizeof(old.payload));
}
XR_FUNC XrXirValueStatus xr_xir_owned_slot_copy(void *frame, uint32_t offset, const XrXirTypeArena *arena, XrXirType type, int64_t payload) {
    if (!xr_xir_type_is_owned(xr_xir_compile_type_arena_types(arena), type)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValue borrowed = {0}, owned = {0};
    if (!xr_xir_value_from_payload(arena,type,payload,&borrowed)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValueStatus status = xr_xir_value_copy(&borrowed, &owned);
    if (status != XR_XIR_VALUE_OK) return status;
    xr_xir_owned_slot_clear(frame, offset);
    memcpy((char *) frame + offset, &owned.payload, sizeof(owned.payload));
    return XR_XIR_VALUE_OK;
}
static XrXirValueStatus string_concat_admitted(XrXirDomain *domain,
    const XrXirValue *left, const XrXirValue *right, XrXirValue *output) {
    if (!domain || !xr_xir_domain_current(domain) || !unit_value(output) ||
        !xr_xir_value_argument(left, NULL, XR_XIR_STRING) ||
        !xr_xir_value_argument(right, NULL, XR_XIR_STRING)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XirString *first = string_pointer(left), *last = string_pointer(right);
    XrXirValue owned = {0};
    XrXirValueStatus status = XR_XIR_VALUE_OK;
    if (first->object.domain == domain) {
        status = xr_xir_value_copy(left, &owned);
        if (status == XR_XIR_VALUE_OK) status = xr_xir_string_append(&owned, right);
    } else {
        /* Immutable foreign inputs do not lend their allocation budget. */
        if (last->length >= SIZE_MAX - first->length) return XR_XIR_VALUE_LIMIT;
        size_t length = first->length + last->length;
        XirString *joined = NULL;
        status = string_allocate(domain, length, &joined);
        if (status == XR_XIR_VALUE_OK) {
            if (first->length) memcpy(joined->bytes, first->bytes, first->length);
            if (last->length) memcpy(joined->bytes + first->length, last->bytes, last->length);
            joined->runes = first->runes + last->runes;
            owned = string_value(joined);
        }
    }
    if (status != XR_XIR_VALUE_OK) {
        xr_xir_value_drop(&owned);
        return status;
    }
    *output = owned;
    return XR_XIR_VALUE_OK;
}
XR_FUNC XrXirValueStatus xr_xir_string_slot_concat(void *frame, uint32_t offset,
    XrXirValueAdmission *admission, int64_t left, int64_t right) {
    if (!frame || !admission) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValue first = {XR_XIR_STRING, 0, left}, last = {XR_XIR_STRING, 0, right}, owned = {0};
    XrXirValueStatus status = string_concat_admitted(admission->domain, &first, &last, &owned);
    if (status != XR_XIR_VALUE_OK) return status;
    xr_xir_owned_slot_clear(frame, offset);
    memcpy((char *) frame + offset, &owned.payload, sizeof(owned.payload));
    return XR_XIR_VALUE_OK;
}

XR_FUNC void xr_xir_owned_slot_move(void *frame, uint32_t offset, XrXirValue *owned) {
    XR_CHECK(owned && owned_carrier_type((XrXirType) owned->type) &&
             xr_xir_value_valid(owned), "moving non-owned frame value");
    xr_xir_owned_slot_clear(frame, offset);
    memcpy((char *) frame + offset, &owned->payload, sizeof(owned->payload));
    *owned = (XrXirValue) {0};
}

static XirObject *value_allocate(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, uint32_t kind, size_t bytes, XrXirValueStatus *status) {
    if (!xr_xir_domain_current(domain)) { *status = XR_XIR_VALUE_BAD_ARGUMENT; return NULL; }
    if (!xr_xir_domain_retain(domain)) { *status = XR_XIR_VALUE_REFCOUNT_LIMIT; return NULL; }
    if (!xr_xir_compile_type_arena_retain(arena)) {
        xr_xir_domain_drop(domain); *status = XR_XIR_VALUE_REFCOUNT_LIMIT; return NULL;
    }
    XirObject *object = xr_xir_domain_allocate(domain, bytes, status);
    if (!object) {
        xr_xir_compile_type_arena_drop(arena); xr_xir_domain_drop(domain); return NULL;
    }
    object->references = 1;
    object->domain = domain; object->arena = arena; object->type = type; object->kind = kind;
    object->release_next = NULL;
    return object;
}
static XirObject *constructed_allocate(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, size_t bytes, XrXirValueStatus *status) {
    const XrXirTypeNode *node = xr_xir_type_node(xr_xir_compile_type_arena_types(arena), type);
    XR_CHECK(node, "constructed allocation requires an exact runtime descriptor");
    return value_allocate(domain, arena, type, object_storage_kind(node->kind), bytes, status);
}
static void constructed_discard(XirObject *object, size_t bytes) {
    XrXirDomain *domain = object->domain;
    XrXirTypeArena *arena = object->arena;
    xr_xir_domain_deallocate(domain, object, bytes);
    xr_xir_compile_type_arena_drop(arena); xr_xir_domain_drop(domain);
}
static bool admission_owner(const XrXirValueAdmission *admission,
                             const XrXirTypeArena *arena, XrXirDomain *domain) {
    return admission && arena && xr_xir_domain_current(domain) &&
        admission->arena == arena && admission->domain == domain;
}
#include "xxir_storage_admission.inc.c"
#include "xxir_value_admission.inc.c"
#include "xxir_json_value.inc.c"
#include "xxir_nullable_value.inc.c"
#include "xxir_tuple_value.inc.c"
#include "xxir_fixed_array_value.inc.c"
XR_FUNC XrXirValueStatus xr_xir_function_new(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, const XrXirFunctionBinding *binding, XrXirValueAdmission *admission,
    XrXirValue *output) {
    if (!xr_xir_domain_current(domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!admission_domain_current(admission)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!admission_owner(admission, arena, domain) || !unit_value(output) ||
        !xr_xir_type_is_callable(xr_xir_compile_type_arena_types(arena), type) ||
        !binding) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirFunctionBinding received = *binding;
    binding = &received;
    if (!binding->owner || !binding->release ||
        (binding->capture_count && !binding->captures)) return XR_XIR_VALUE_BAD_ARGUMENT;
    size_t capture_bytes = binding->capture_count;
    if (capture_bytes > (SIZE_MAX - sizeof(XirFunction)) / sizeof(XrXirValue))
        return XR_XIR_VALUE_OVERFLOW;
    capture_bytes *= sizeof(XrXirValue);
    if (!admission->function) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValueStatus admitted = admission->function(admission->context, binding, type);
    if (admitted != XR_XIR_VALUE_OK) return admitted;
    for (uint32_t i = 0; i < binding->capture_count; ++i) {
        XrXirType capture_type=(XrXirType)binding->captures[i].type;
        const XrXirTypeArena *source=xr_xir_value_arena(&binding->captures[i]);
        if (source!=arena && (capture_type==XR_XIR_ERROR || (uint32_t)capture_type>=XR_XIR_CONSTRUCTED_TYPE_BASE))
            return XR_XIR_VALUE_BAD_ARGUMENT;
        if (xr_xir_compile_type_arena_borrowed(arena,(XrXirType)binding->captures[i].type))
            return XR_XIR_VALUE_BAD_ARGUMENT;
        if (xr_xir_type_is_cell(xr_xir_compile_type_arena_types(arena),
                capture_type) &&
            !xr_xir_cell_unborrowed(&binding->captures[i])) return XR_XIR_VALUE_BAD_ARGUMENT;
        XrXirValueStatus status = xr_xir_value_admit(&binding->captures[i],capture_type,admission);
        if (status != XR_XIR_VALUE_OK) return status;
    }
    XrXirValueStatus status = XR_XIR_VALUE_OK;
    size_t bytes = sizeof(XirFunction) + capture_bytes;
    XirFunction *function = (XirFunction *) constructed_allocate(domain, arena, type, bytes, &status);
    if (!function) return status;
    function->binding = *binding;
    XrXirValue *captures = (XrXirValue *) (function + 1);
    function->binding.captures = binding->capture_count ? captures : NULL;
    memset(captures, 0, capture_bytes);
    for (uint32_t i = 0; i < binding->capture_count; ++i) {
        status = xr_xir_value_copy(&binding->captures[i], &captures[i]);
        if (status != XR_XIR_VALUE_OK) {
            while (i) xr_xir_value_drop(&captures[--i]);
            constructed_discard(&function->object, bytes); return status;
        }
    }
    output->type = (uint32_t) type;
    memcpy(&output->payload, &function, sizeof(function));
    return XR_XIR_VALUE_OK;
}
XR_FUNC const XrXirFunctionBinding *xr_xir_function_binding(const XrXirValue *value) {
    if (!xr_xir_value_valid(value) || !owned_carrier_type((XrXirType) value->type)) return NULL;
    XirObject *object = object_pointer(value);
    return object->kind == XIR_OBJECT_FUNCTION ? &((XirFunction *) object)->binding : NULL;
}
static XirCell *cell_allocate_empty(XrXirDomain *domain,XrXirTypeArena *arena,
    XrXirType type,XrXirValueStatus *status) {
    XirCell *cell=(XirCell *)constructed_allocate(domain,arena,type,sizeof(*cell),status);
    if(!cell)return NULL;
    cell->value=(XrXirValue){0};cell->borrow_top=NULL;cell->prepared_loan=NULL;
    cell->read_loans=cell->prepared_read_loan=NULL;cell->read_reserved=0;
    cell->initialized=false;cell->projection_count=0;
    cell->allocation_bytes=sizeof(*cell);return cell;
}
XR_FUNC XrXirValueStatus xr_xir_cell_new(XrXirDomain *domain, XrXirTypeArena *arena,
    XrXirType type, const XrXirValue *initial, XrXirValueAdmission *admission,
    XrXirValue *output) {
    if (!xr_xir_domain_current(domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!admission_domain_current(admission)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!admission_owner(admission, arena, domain) || !unit_value(output) ||
        !xr_xir_type_is_cell(xr_xir_compile_type_arena_types(arena), type)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirType element = xr_xir_cell_element(xr_xir_compile_type_arena_types(arena), type);
    XrXirValueStatus status;
    if (element == XR_XIR_UNIT) {
        if (!unit_value(initial)) return XR_XIR_VALUE_BAD_ARGUMENT;
        status = XR_XIR_VALUE_OK;
    } else status = xr_xir_value_admit(initial, element, admission);
    if (status != XR_XIR_VALUE_OK) return status;
    XirCell *cell = cell_allocate_empty(domain,arena,type,&status);
    if (!cell) return status;
    status = xr_xir_value_copy(initial, &cell->value);
    if (status != XR_XIR_VALUE_OK) { constructed_discard(&cell->object, sizeof(*cell)); return status; }
    cell->initialized = true;
    output->type = (uint32_t) type;
    memcpy(&output->payload, &cell, sizeof(cell));
    return XR_XIR_VALUE_OK;
}
XR_FUNC bool xr_xir_cell_in_domain(const XrXirValue *cell, XrXirDomain *domain) {
    if (!xr_xir_domain_current(domain)) return false;
    if (!xr_xir_domain_current(domain)) return false;
    if (!xr_xir_value_valid(cell) || !owned_carrier_type((XrXirType) cell->type)) return false;
    XirObject *object = object_pointer(cell);
    return object->kind == XIR_OBJECT_CELL && object->domain == domain;
}
static XrXirValueStatus cell_write_storage(const XrXirValue *cell, const XrXirValue *value,
    XrXirValueAdmission *admission, const XrXirCellAuthority *authority) {
    if (!xr_xir_value_valid(cell) || !owned_carrier_type((XrXirType) cell->type) ||
        object_pointer(cell)->kind != XIR_OBJECT_CELL) return XR_XIR_VALUE_BAD_ARGUMENT;
    XirCell *target = (XirCell *) object_pointer(cell);
    if (!cell_write_access(target, authority) && !cell_empty_local(target)) return XR_XIR_VALUE_BAD_ARGUMENT;
    if (target->projection_count) return cell_projection_write(cell, authority, value, admission);
    if (!admission_owner(admission, target->object.arena, target->object.domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirType element = xr_xir_cell_element(xr_xir_compile_type_arena_types(target->object.arena), target->object.type);
    XrXirValueStatus status;
    if (element == XR_XIR_UNIT) {
        if (!unit_value(value)) return XR_XIR_VALUE_BAD_ARGUMENT;
        status = XR_XIR_VALUE_OK;
    } else status = xr_xir_value_admit(value, element, admission);
    if (status != XR_XIR_VALUE_OK) return status;
    XrXirValue replacement = {0};
    status = xr_xir_value_copy(value, &replacement);
    if (status != XR_XIR_VALUE_OK) return status;
    XrXirValue previous = target->value; target->value = replacement;target->initialized=true;
    xr_xir_value_drop(&previous);
    return XR_XIR_VALUE_OK;
}
static XrXirValueStatus cell_write_admitted(const XrXirValue *cell,const XrXirValue *value,
    XrXirValueAdmission *admission,const XrXirCellAuthority *authority) {
    const XrXirValueStatus status = storage_admit(cell, admission);
    return status == XR_XIR_VALUE_OK ? cell_write_storage(cell, value, admission, authority) : status;
}

#include "xxir_storage_pack.inc.c"
#include "xxir_storage_unpack.inc.c"
#include "xxir_storage_prepare.inc.c"
#include "xxir_array_prepare.inc.c"
#include "xxir_array_value.inc.c"
#include "xxir_value_string_owned.inc.c"
static XrXirValueStatus cell_value_place_storage(const XrXirValue *cell,
    XrXirValueAdmission *admission, XrXirValuePlace *output, const XrXirCellAuthority *authority) {
    if (!output || !cell || !admission || !admission->arena || !admission->domain)
        return XR_XIR_VALUE_BAD_ARGUMENT;
    if (!xr_xir_value_argument(cell, admission->arena, (XrXirType) cell->type) ||
        !xr_xir_cell_in_domain(cell, admission->domain)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XirCell *holder = (XirCell *) object_pointer(cell);
    if (holder->projection_count || !cell_write_access(holder, authority)) return XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirType type = xr_xir_cell_element(xr_xir_compile_type_arena_types(holder->object.arena),holder->object.type);
    const XrXirTypes *types = xr_xir_compile_type_arena_types(admission->arena);
    if (type != XR_XIR_STRING && !xr_xir_type_is_array(types, type) &&
        !xr_xir_type_is_nominal(types, type)) return XR_XIR_VALUE_BAD_ARGUMENT;
    *output = (XrXirValuePlace) {type, &holder->value.payload};
    return XR_XIR_VALUE_OK;
}
static XrXirValueStatus cell_value_place_admitted(const XrXirValue *cell,
    XrXirValueAdmission *admission,XrXirValuePlace *output,const XrXirCellAuthority *authority) {
    if (!output) return XR_XIR_VALUE_BAD_ARGUMENT;
    const XrXirValueStatus status = storage_admit(cell, admission);
    return status == XR_XIR_VALUE_OK ? cell_value_place_storage(cell, admission, output, authority) : status;
}

#include "xxir_cell_owner.inc.c"
#include "xxir_cell_read_loan.inc.c"
#include "xxir_class_value.inc.c"
#include "xxir_struct_value.inc.c"
#include "xxir_value_path.inc.c"
#include "xxir_cell_projection.inc.c"
#include "xxir_view_storage.inc.c"
#include "xxir_view_value.inc.c"
#include "xxir_class_access.inc.c"
#include "xxir_enum_value.inc.c"
#include "xxir_error_value.inc.c"
#include "xxir_value_equal.inc.c"

/* A compact cursor borrows a verified parent's exact storage span. It never
 * materializes an aggregate, retains a handle, or grants mutation authority. */
XR_FUNC bool xr_xir_value_format_cursor(const XrXirValue *value,XrXirFormatCursor *output) {
    if (!output || !xr_xir_value_valid(value)) return false;
    *output=(XrXirFormatCursor){value,xr_xir_value_arena(value),(XrXirType)value->type,false};
    return true;
}
XR_FUNC bool xr_xir_value_format_leaf(const XrXirFormatCursor *cursor,XrXirValue *output) {
    if (!cursor || !output) return false;
    XrXirValue value={0};
    if (cursor->compact && cursor->type==XR_XIR_UNIT) {*output=value;return true;}
    if (!cursor->compact) {
        if (!cursor->storage) return false;
        value=*(const XrXirValue *)cursor->storage;
        if (value.type!=(uint32_t)cursor->type || !xr_xir_value_valid(&value) ||
            cursor->arena!=xr_xir_value_arena(&value)) return false;
    } else {
        const XrXirTypes *types=xr_xir_compile_type_arena_types(cursor->arena);
        XrXirLayout layout={0};
        if (!cursor->arena || inline_nominal_type(types,cursor->type) ||
            !xr_xir_compile_type_arena_layout(cursor->arena,cursor->type,&layout) ||
            !layout.size || layout.size>sizeof(uint64_t) || !cursor->storage) return false;
        if (!storage_leaf_value(cursor->arena,cursor->type,cursor->storage,layout.size,&value) ||
            !xr_xir_value_argument(&value,cursor->arena,cursor->type)) return false;
    }
    *output=value;return true;
}
XR_FUNC bool xr_xir_value_format_unwrap(const XrXirFormatCursor *input,XrXirFormatCursor *output,bool *is_null) {
    if (!input || !output || !is_null) return false;
    XrXirFormatCursor cursor=*input;const XrXirTypeArena *segment=NULL;uint32_t steps=0;
    for (;;) {
        const XrXirTypes *types=xr_xir_compile_type_arena_types(cursor.arena);
        if(segment!=cursor.arena){segment=cursor.arena;steps=0;}
        const XrXirTypeNode *node=xr_xir_type_node(types,cursor.type);
        if (!node || node->kind!=XR_XIR_TYPE_NULLABLE) {*output=cursor;*is_null=false;return true;}
        /* A received payload can change owner and numbering. Only a run in
         * this actual pool is bounded by this pool's acyclic type graph. */
        if (++steps>types->count) return false;
        if (cursor.compact) {
            const XrXirStorageLayout *layout=xr_xir_compile_type_arena_storage(cursor.arena,cursor.type);
            if (!layout || !cursor.storage || *(const uint8_t *)cursor.storage>1) return false;
            if (!*(const uint8_t *)cursor.storage) {*output=cursor;*is_null=true;return true;}
            cursor=(XrXirFormatCursor){(const unsigned char *)cursor.storage+layout->value.alignment,cursor.arena,node->element,true};
        } else {
            XrXirValue value={0};if (!xr_xir_value_format_leaf(&cursor,&value)) return false;
            const XirNominalValue *nullable=(const XirNominalValue *)object_pointer(&value);
            if (!nullable->variant) {*output=cursor;*is_null=true;return true;}
            if (!xr_xir_value_format_cursor(&nullable->fields[0],&cursor)) return false;
        }
    }
}
typedef struct FormatEnumStorage {
    const XrXirTypeNode *node;
    const XrXirNominalIdentity *identity;
    const XrXirStorageLayout *layout;
    const XrXirValue *fields;
    uint32_t variant, begin, count;
} FormatEnumStorage;
static bool format_enum_storage(const XrXirFormatCursor *cursor,FormatEnumStorage *output) {
    if (!cursor || !cursor->arena || !output) return false;
    const XrXirTypeArena *arena=cursor->arena;XrXirType type=cursor->type;
    XrXirValue erased={0};bool error=type==XR_XIR_ERROR;
    if (error) {
        if (!xr_xir_value_format_leaf(cursor,&erased)) return false;
        const XirObject *object=object_pointer(&erased);arena=object->arena;type=object->type;
    }
    const XrXirTypes *types=xr_xir_compile_type_arena_types(arena);
    if (!xr_xir_type_is_enum(types,type)) return false;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    const XrXirNominalIdentity *identity=&types->nominals->identities[node->nominal.declaration];
    FormatEnumStorage result={.node=node,.identity=identity};
    if (cursor->compact && !error) {
        result.layout=xr_xir_compile_type_arena_storage(cursor->arena,cursor->type);
        if (!result.layout || (result.layout->value.size && !cursor->storage)) return false;
        if (result.layout->tag_bytes) memcpy(&result.variant,cursor->storage,result.layout->tag_bytes);
    } else {
        XrXirValue value={0};
        if (error) value=erased;
        else if (!xr_xir_value_format_leaf(cursor,&value)) return false;
        const XirNominalValue *record=(const XirNominalValue *)object_pointer(&value);
        result.variant=record->variant;result.fields=record->fields;
    }
    if (result.variant>=identity->variant_count) return false;
    result.begin=identity->variants[result.variant].field_begin;
    result.count=identity->variants[result.variant].field_count;
    *output=result;return true;
}
XR_FUNC bool xr_xir_value_format_aggregate(const XrXirFormatCursor *cursor,XrXirFormatAggregate *output) {
    if (!cursor || !output) return false;
    XrXirValue value={0};
    if (xr_xir_value_format_leaf(cursor,&value) &&
        xr_xir_type_is_array(xr_xir_compile_type_arena_types(cursor->arena),cursor->type)) {
        const XirArray *array=(const XirArray *)object_pointer(&value);
        *output=(XrXirFormatAggregate){.count=array->length,.array=true,.kind=XIR_FORMAT_ARRAY};return true;
    }
    if (xr_xir_value_format_leaf(cursor,&value)) {
        const XirObject *object=owned_carrier_type(cursor->type)?object_pointer(&value):NULL;
        if (object && object->kind==XR_XIR_TYPE_TUPLE) {
            const XirTuple *tuple=(const XirTuple *)object;
            *output=(XrXirFormatAggregate){.count=tuple->count,.kind=XIR_FORMAT_TUPLE};return true;
        }
    }
    FormatEnumStorage storage={0};
    if (!format_enum_storage(cursor,&storage)) return false;
    *output=(XrXirFormatAggregate){.name=storage.identity->name,.member=storage.identity->variants[storage.variant].name,
        .count=storage.count,.kind=XIR_FORMAT_ENUM};return true;
}
XR_FUNC bool xr_xir_value_format_child(const XrXirFormatCursor *cursor,uint32_t index,XrXirFormatCursor *output) {
    if (!cursor || !output) return false;
    XrXirValue value={0};
    if (xr_xir_value_format_leaf(cursor,&value) &&
        xr_xir_type_is_array(xr_xir_compile_type_arena_types(cursor->arena),cursor->type)) {
        const XirArray *array=(const XirArray *)object_pointer(&value);
        if (index>=array->length) return false;
        *output=(XrXirFormatCursor){array_slot(array,index),array->object.arena,array->element,true};return true;
    }
    if (xr_xir_value_format_leaf(cursor,&value)) {
        const XirObject *object=owned_carrier_type(cursor->type)?object_pointer(&value):NULL;
        if (object && object->kind==XR_XIR_TYPE_TUPLE) {
            const XirTuple *tuple=(const XirTuple *)object;
            return index<tuple->count && xr_xir_value_format_cursor(&tuple->fields[index],output);
        }
    }
    FormatEnumStorage storage={0};
    if (!format_enum_storage(cursor,&storage) || index>=storage.count) return false;
    if (!cursor->compact && !storage.fields) return false;
    if (storage.fields) return xr_xir_value_format_cursor(&storage.fields[index],output);
    XrXirType type=storage.node->nominal.fields[storage.begin+index];
    const void *field=storage.fields ? (const void *)&storage.fields[index] :
        cursor->storage ? (const unsigned char *)cursor->storage+storage.layout->field_offsets[storage.begin+index] : NULL;
    *output=(XrXirFormatCursor){field,cursor->arena,type,cursor->compact};return true;
}
#include "xxir_value_display.inc.c"
