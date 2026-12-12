/* Private shared Catalog/Source admission subset; common Checked verification runs first. */
#ifndef XXIR_LIBRARY_IMPORT_SHAPE_INC
#define XXIR_LIBRARY_IMPORT_SHAPE_INC
#include "xxir_nominal.h"
#include "xxir_interface.h"
#include "xxir_types.h"
#include "xxir_stringable_internal.h"
#include "xxir_construction.h"
#include "xxir_json_codec_selection.h"
#include "xxir_json_domain.h"
#include "xxir_library_governed.inc.c"

static XrXirStatus xir_library_range_text_verify(const XrXirModule *module, uint32_t function);

static XrXirStatus library_catalog_to_string(const XrXirModule *module, uint32_t function,
    const XrXirInstruction *op, XrCompileRequestControl *control) {
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    if (!identity->nominal_owner && identity->method_kind == XR_XIR_NON_MEMBER &&
        op->type == XR_XIR_STRING) {
        // Primitive casts in nonmember bodies have no nominal witness to relocate.
        XrXirType input = xr_xir_operand_type(&module->functions[function], op->args[0]);
        if (input == XR_XIR_BOOL || input == XR_XIR_RUNE || xr_xir_type_is_number(input))
            return xir_receive_poll(control);
    }
    XirStringableRead read = xir_stringable_read(control);
    if (xir_stringable_text_helper(module, function, &read)) return XR_XIR_OK;
    if (read.status != XR_XIR_OK) return read.status;
    return xir_library_range_text_verify(module, function);
}

/* This is an import subset, not a replacement for Checked verification.
 * Member and witness metadata below enter the same common verifiers. Complex
 * body operations and native state remain closed. Nominal metadata retains its kind. */
/* Common verification checks the exact value operand and writable place.
 * These Map families require an actual local Cell for set. */
static bool library_catalog_map_local_set(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op, uint32_t receiver) {
    if (op->op != XR_XIR_MAP_SET || receiver < function->parameter_count ||
        receiver - function->parameter_count >= function->instruction_count) return false;
    const XrXirInstruction *place = &function->instructions[receiver - function->parameter_count];
    if (place->op != XR_XIR_CELL_PLACE || place->args[0] < function->parameter_count ||
        place->args[0] - function->parameter_count >= function->instruction_count) return false;
    const XrXirInstruction *cell = &function->instructions[place->args[0] - function->parameter_count];
    return cell->op == XR_XIR_CELL_NEW && xr_xir_cell_element(types, cell->type) == place->type;
}

static bool library_catalog_record_map(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op, const XrXirTypeNode *map, uint32_t receiver) {
    if (map->parameter_span || !xr_xir_type_is_struct(types, map->result)) return false;
    const XrXirTypeNode *row = xr_xir_type_node(types, map->result);
    if (types->nominals->declarations[row->nominal.declaration].native.native_id) return false;
    return op->op == XR_XIR_MAP_NEW ? op->args[1] == 0 :
        library_catalog_map_local_set(types, function, op, receiver);
}

/* These operations carry no artifact-global ordinal outside their type.
 * Values, blocks, field ordinals and generic argument slices remain local to
 * the copied body. Calls, references, literals and requirements map separately. */
static bool library_catalog_local_instruction(const XrXirModule *module,
    const XrXirFunction *function, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_ASSERT_CONDITION:case XR_XIR_INVOKE_INDIRECT:
    case XR_XIR_INVOKE_DISCARD:case XR_XIR_PANIC_CATCH:
    case XR_XIR_PTR_NULL:case XR_XIR_PTR_READONLY:case XR_XIR_PTR_OFFSET:
    case XR_XIR_PTR_LOAD:case XR_XIR_PTR_STORE:case XR_XIR_PTR_COPY:case XR_XIR_PTR_EQ:
    case XR_XIR_CHANNEL_TRY_SEND: case XR_XIR_CHANNEL_TRY_RECV:
    case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR:
    case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT: case XR_XIR_CHANNEL_SELECT:
    case XR_XIR_CHANNEL_NEW: case XR_XIR_CHANNEL_CAPACITY: case XR_XIR_CHANNEL_IS_CLOSED: case XR_XIR_CHANNEL_CLOSE:
    case XR_XIR_CHANNEL_PRODUCE: case XR_XIR_CHANNEL_MERGE:
    case XR_XIR_PROTECTED_SLOT_REF: case XR_XIR_PROTECTED_SLOT_READ: case XR_XIR_PROTECTED_SLOT_NEW: case XR_XIR_ATOMIC_NEW:
    case XR_XIR_ATOMIC_LOAD:
    case XR_XIR_ATOMIC_STORE:
    case XR_XIR_ATOMIC_FETCH_ADD:
    /* Suspension has only local body state; common verification retains
     * control obligations and the copied function preserves its effects. */
    case XR_XIR_SUSPEND: case XR_XIR_TASK_YIELD:
    case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_AWAIT_RESULT: case XR_XIR_TASK_POLL: case XR_XIR_TASK_CANCEL: case XR_XIR_TASK_TIMEOUT:
    case XR_XIR_THREAD_JOIN: case XR_XIR_THREAD_DONE:
    case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE:
    case XR_XIR_GENERATOR_YIELD:
    case XR_XIR_INVOKE_RESULT:
    case XR_XIR_INVOKE_ERROR:
    case XR_XIR_ERROR_ERASE:
    case XR_XIR_ERROR_NARROW:
    case XR_XIR_THROW:
    case XR_XIR_INDEX_CHECK: /* two local scalar reads; common verification owns bounds shape */
    case XR_XIR_RETURN:
    case XR_XIR_CONST_INT:
    case XR_XIR_CONVERT_NUMBER:
    case XR_XIR_CONST_FLOAT:
    case XR_XIR_NEG_FLOAT:
    case XR_XIR_ADD_FLOAT:
    case XR_XIR_SUB_FLOAT:
    case XR_XIR_MUL_FLOAT:
    case XR_XIR_DIV_FLOAT:
    case XR_XIR_EQ_FLOAT:
    case XR_XIR_NE_FLOAT:
    case XR_XIR_LT_FLOAT:
    case XR_XIR_LE_FLOAT:
    case XR_XIR_GT_FLOAT:
    case XR_XIR_GE_FLOAT:
    case XR_XIR_I64_TRY_PARSE: case XR_XIR_F64_TRY_PARSE: case XR_XIR_BOOL_TRY_PARSE:
    case XR_XIR_ADD_INT:
    case XR_XIR_AND_INT:
    case XR_XIR_OR_INT:
    case XR_XIR_XOR_INT:
    case XR_XIR_SHL_INT:
    case XR_XIR_SHR_INT:
    case XR_XIR_CONST_BOOL:
    // Canonical intrinsic IDs do not belong to a module's function or type tables.
    case XR_XIR_CALL_INTRINSIC:
    case XR_XIR_CONCAT_STRING:
    case XR_XIR_STRING_COPY_BYTES: case XR_XIR_STRING_REPLACE:
    case XR_XIR_WRITE_STREAM:
    case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP:
    case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD:
    case XR_XIR_TASK_CHECK_CANCELLED:
    case XR_XIR_TASK_IS_MAIN:
    case XR_XIR_CLOCK_NANOS:
    case XR_XIR_UTC_OFFSET_AT:
    case XR_XIR_TIMER_AFTER_MS:
    case XR_XIR_ENUM_NEW:
    case XR_XIR_ENUM_TAG:
    case XR_XIR_ENUM_GET:
    case XR_XIR_PANIC_ERROR:
    case XR_XIR_MATCH_FAIL:
    case XR_XIR_CLASS_NEW:
    case XR_XIR_CLASS_GET:
    case XR_XIR_CLASS_SET:
    case XR_XIR_STRUCT_NEW:
    case XR_XIR_STRUCT_GET:
    case XR_XIR_STRUCT_SET:
    case XR_XIR_COPY:
    case XR_XIR_LOCAL_NEW:
    case XR_XIR_LOCAL_READ:
    case XR_XIR_LOCAL_WRITE:
    case XR_XIR_LOCAL_UNINIT:
    case XR_XIR_VIEW_NEW: case XR_XIR_VIEW_REBORROW:
    case XR_XIR_VIEW_LEN: case XR_XIR_VIEW_GET: case XR_XIR_VIEW_SET: case XR_XIR_VIEW_END:
    case XR_XIR_VIEW_CLEANUP: case XR_XIR_VIEW_MOVE:
    case XR_XIR_CELL_NEW:
    case XR_XIR_CELL_NEW_TAKE:
    case XR_XIR_CELL_WRITE_TAKE:
    case XR_XIR_CELL_TAKE:
    case XR_XIR_VALUE_TAKE:
    case XR_XIR_CELL_READ:
    case XR_XIR_CELL_WRITE:
    case XR_XIR_CELL_LOCAL_WRITE:
    case XR_XIR_CELL_PLACE:
    case XR_XIR_CELL_PROJECT:
    case XR_XIR_FIELD_PLACE:
    case XR_XIR_INDEX_PLACE:
    case XR_XIR_PLACE_READ:
    case XR_XIR_PLACE_WRITE:
    case XR_XIR_OBJECT_PLACE:
    case XR_XIR_ARRAY_NEW:
    case XR_XIR_ARRAY_GET:
    case XR_XIR_ARRAY_SET:
    case XR_XIR_CLASS_ARRAY_SHIFT: case XR_XIR_ARRAY_PUSH:
    case XR_XIR_ARRAY_LEN:
    case XR_XIR_ARRAY_REPEAT:
    case XR_XIR_ARRAY_CAPACITY:
    case XR_XIR_ARRAY_WITH_CAPACITY:
    case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_RESERVE:
    case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
    case XR_XIR_FIXED_ARRAY_UPDATE:
    case XR_XIR_TUPLE_NEW:
    case XR_XIR_TUPLE_FIELD:
    case XR_XIR_NULLABLE_NONE:
    case XR_XIR_DATA_UNION_INJECT:
    case XR_XIR_DATA_UNION_IS:
    case XR_XIR_DATA_UNION_GET:
    case XR_XIR_NULLABLE_SOME:
    case XR_XIR_NULLABLE_IS_SOME:
    case XR_XIR_NULLABLE_UNWRAP:
    case XR_XIR_CALL_INDIRECT:
    case XR_XIR_FUNCTION_WEAKEN:
    case XR_XIR_JUMP:
    case XR_XIR_BRANCH:
    case XR_XIR_PHI:
    case XR_XIR_EQ_INT:
    case XR_XIR_NE_INT:
    case XR_XIR_LT_INT:
    case XR_XIR_LE_INT:
    case XR_XIR_GT_INT:
    case XR_XIR_GE_INT:
    case XR_XIR_SUB_INT:
    case XR_XIR_MUL_INT:
    case XR_XIR_DIV_INT:
    case XR_XIR_REM_INT:
    case XR_XIR_STRING_LEN:
    case XR_XIR_EQ_STRING:
    case XR_XIR_NE_STRING:
    case XR_XIR_EQUAL:
    case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT: case XR_XIR_JSON_DECODE_SCALAR:
    case XR_XIR_JSON_DECODE_OBJECT: case XR_XIR_JSON_DECODE_VALUE: case XR_XIR_JSON_PARSE_WITH_REST:
        return true;
    case XR_XIR_HASH_LEN: {
        XrXirType receiver = xr_xir_operand_type(function, op->args[0]);
        return module->linkage_kind == XR_XIR_LIBRARY && op->type == XR_XIR_I64 &&
            (xr_xir_json_object_type(module->types, receiver) ||
             xr_xir_json_string_map_type(module->types, receiver, XR_XIR_BOOL) ||
             xr_xir_json_string_map_type(module->types, receiver, XR_XIR_F64));
    }
    case XR_XIR_MAP_INDEX: case XR_XIR_HASH_KEYS: case XR_XIR_HASH_VALUES: {
        if (module->linkage_kind != XR_XIR_LIBRARY) return false;
        XrXirType receiver = xr_xir_operand_type(function, op->args[0]);
        bool boolean = xr_xir_json_string_map_type(module->types, receiver, XR_XIR_BOOL);
        bool floating = xr_xir_json_string_map_type(module->types, receiver, XR_XIR_F64);
        XrXirType element = boolean ? XR_XIR_BOOL : floating ? XR_XIR_F64 : XR_XIR_JSON_VALUE;
        if (op->op == XR_XIR_HASH_VALUES)
            return (boolean || floating) && xr_xir_array_element(module->types, op->type) == element;
        if (!boolean && !floating && !xr_xir_json_object_type(module->types, receiver)) return false;
        return op->op == XR_XIR_MAP_INDEX ? op->type == element :
            xr_xir_array_element(module->types, op->type) == XR_XIR_STRING;
    }
    case XR_XIR_MAP_NEW: case XR_XIR_MAP_SET: case XR_XIR_MAP_GET:
    case XR_XIR_HASH_CONTAINS: case XR_XIR_HASH_DELETE: {
        /* Common verification owns operand shape and writable roots.
         * This subset follows the physical Map families of these operations. */
        if (module->linkage_kind != XR_XIR_LIBRARY) return false;
        XrXirType receiver = op->type;
        uint32_t id = 0;
        if (op->op != XR_XIR_MAP_NEW) {
            id = op->op == XR_XIR_MAP_SET ? function->operands[op->args[0]] : op->args[0];
            receiver = xr_xir_operand_type(function, id);
        }
        bool boolean = xr_xir_json_string_map_type(module->types, receiver, XR_XIR_BOOL);
        bool floating = xr_xir_json_string_map_type(module->types, receiver, XR_XIR_F64);
        if (boolean || floating) {
            XrXirType element = boolean ? XR_XIR_BOOL : XR_XIR_F64;
            if (op->op == XR_XIR_MAP_NEW)
                return !op->args[1] || (op->args[1] == 2 &&
                    xr_xir_array_element(module->types,
                        xr_xir_operand_type(function, function->operands[op->args[0]])) == XR_XIR_STRING &&
                    xr_xir_array_element(module->types,
                        xr_xir_operand_type(function, function->operands[op->args[0] + 1])) == element);
            return (op->op == XR_XIR_MAP_GET && xr_xir_nullable_element(module->types, op->type) == element) ||
                (op->op == XR_XIR_HASH_CONTAINS && op->type == XR_XIR_BOOL) ||
                library_catalog_map_local_set(module->types, function, op, id);
        }
        const XrXirTypeNode *map = xr_xir_type_node(module->types, receiver);
        return map && map->kind == XR_XIR_TYPE_MAP && map->element == XR_XIR_STRING &&
            (map->result == XR_XIR_I64 || library_catalog_record_map(module->types, function, op, map, id) ||
             (xr_xir_json_object_type(module->types, receiver) &&
              (op->op == XR_XIR_MAP_NEW || op->op == XR_XIR_MAP_SET ||
               ((op->op == XR_XIR_HASH_CONTAINS || op->op == XR_XIR_HASH_DELETE) && op->type == XR_XIR_BOOL))) ||
             (map->result == XR_XIR_STRING && (op->op == XR_XIR_MAP_GET ||
              (op->op == XR_XIR_MAP_NEW && op->args[1] == 2 &&
               xr_xir_array_element(module->types,
                   xr_xir_operand_type(function, function->operands[op->args[0]])) == XR_XIR_STRING))));
    }
    default: return false;
    }
}
static bool library_catalog_builtin(XrXirType type) {
    return type == XR_XIR_JSON_VALUE || type == XR_XIR_I64 || type == XR_XIR_BOOL ||
        type == XR_XIR_STRING || type == XR_XIR_F32 || type == XR_XIR_F64 || type == XR_XIR_RUNE;
}
/* Common verification validates access, ownership and every recursive type first.
 * Import admits only the ordinary value families whose full type and body
 * closure below is relocated. Atomic and Task state admit I64 handles only;
 * direct Cell state stays closed. Task boundaries retain their common proof. */
static bool library_catalog_state_type(const XrXirTypes *types,XrXirType type) {
    if (xr_xir_type_is_cell(types,type)) type=xr_xir_cell_element(types,type);
    /* Value types admitted in bodies do not extend module state. */
    if (type == XR_XIR_F32 || type == XR_XIR_F64 || type == XR_XIR_RUNE) return false;
    if (type==XR_XIR_UNIT || library_catalog_builtin(type)) return true;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ATOMIC:
    case XR_XIR_TYPE_TASK:return node->element==XR_XIR_I64;
    case XR_XIR_TYPE_NOMINAL:
    case XR_XIR_TYPE_CALLABLE:
    case XR_XIR_TYPE_ARRAY:
    case XR_XIR_TYPE_MAP:
    case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_TUPLE:
    case XR_XIR_TYPE_NULLABLE:
        return true;
    default:return false;
    }
}
/* Only a directly immutable floating or fixed-byte slot with complete ownership
 * facts is admitted; a logical Cell element cannot grant the same permission. */
static bool library_catalog_state_slot(const XrXirTypes *types,const XrXirDeclarations *declarations,
    const XrXirSlotFacts *facts,uint32_t ordinal) {
    if (!declarations || ordinal>=declarations->slot_count || !declarations->slots) return false;
    const XrXirSlot *slot=&declarations->slots[ordinal];
    const XrXirTypeNode *node=xr_xir_type_node(types,slot->type);
    if (node && node->kind==XR_XIR_TYPE_FIXED_ARRAY) {
        if (!xr_xir_fixed_array_element_admitted(node->element) || !node->parameter_count ||
            node->parameter_count>65535 || node->parameters || node->result!=XR_XIR_UNIT ||
            node->flags || node->parameter_span || node->nominal.declaration ||
            node->nominal.arguments || node->nominal.argument_count ||
            node->nominal.fields || node->nominal.field_count) return false;
    } else if (slot->type!=XR_XIR_F32 && slot->type!=XR_XIR_F64)
        return library_catalog_state_type(types,slot->type);
    if (slot->mutable || !facts || facts->count!=declarations->slot_count || !facts->rows) return false;
    const XrXirSlotFact *fact=&facts->rows[ordinal];
    return fact->slot==ordinal && fact->name && fact->name_length && fact->exported<=1;
}
static XrXirStatus library_catalog_closed_types(const XrXirModule *m) {
    const XrXirTypes *types = m->types;
    if (!types) return XR_XIR_OK;
    const XrXirNominalTable *nominals = types->nominals;
    if (nominals && nominals->count && !nominals->declarations) return XR_XIR_BAD_STAGE;
    for (uint32_t d=0; nominals && d<nominals->count; ++d) {

        const XrXirNominalDeclaration *record=&nominals->declarations[d];
        if ((record->kind!=XR_XIR_NOMINAL_STRUCT && record->kind!=XR_XIR_NOMINAL_ENUM &&
             record->kind!=XR_XIR_NOMINAL_CLASS) ||
            (record->native.native_id && record->native.native_id!=XR_NATIVE_DECLARATION_ORDERING &&
             record->native.native_id!=XR_NATIVE_DECLARATION_RECV && record->native.native_id!=XR_NATIVE_DECLARATION_SEND_RESULT &&
             record->native.native_id!=XR_NATIVE_DECLARATION_UTF8_ERROR &&
             record->native.native_id!=XR_NATIVE_DECLARATION_CANCELLED &&
             record->native.native_id!=XR_NATIVE_DECLARATION_TASK_RESULT))
            return XR_XIR_BAD_STAGE;
        for (uint32_t f=0; f<record->field_count; ++f) {

            /* Complete common verification authenticates this native family.
             * Its erased Error and PanicInfo payloads are owned relocatable
             * values; ordinary nominal fields retain the existing subset. */
            if (record->native.native_id==XR_NATIVE_DECLARATION_TASK_RESULT &&
                ((f==1 && record->fields[f].type==XR_XIR_ERROR) ||
                 (f==2 && record->fields[f].type==XR_XIR_PANIC_INFO))) continue;
            uint32_t parameter=(uint32_t)record->fields[f].type-XR_XIR_TYPE_PARAMETER_BASE;
            if (!library_catalog_builtin(record->fields[f].type) && record->fields[f].type!=XR_XIR_BUFFER_STORAGE &&
                !xr_xir_type_node(types,record->fields[f].type) &&
                !((uint32_t)record->fields[f].type>=XR_XIR_TYPE_PARAMETER_BASE &&
                  (uint32_t)record->fields[f].type<XR_XIR_TYPE_PARAMETER_LIMIT &&
                  parameter<record->parameter_count)) return XR_XIR_BAD_STAGE;
        }
    }
    const XrXirInterfaceTable *interfaces=types->interfaces;
    if (interfaces && interfaces->count && !interfaces->declarations) return XR_XIR_BAD_STAGE;
    for (uint32_t d=0; interfaces && d<interfaces->count; ++d) {

        const XrXirInterfaceDeclaration *record=&interfaces->declarations[d];
        /* Parent applications and both binder scopes are deeply remapped. */
        for (uint32_t member=0; member<record->method_count; ++member) {

            if (!xr_xir_callable_signature(types,record->methods[member].signature)) return XR_XIR_BAD_STAGE;
        }
    }
    for (uint32_t t=0; t<types->count; ++t) {

        const XrXirTypeNode *node=&types->nodes[t];
        if (node->kind!=XR_XIR_TYPE_FIXED_ARRAY && node->kind!=XR_XIR_TYPE_NOMINAL && node->kind!=XR_XIR_TYPE_CALLABLE &&
            node->kind!=XR_XIR_TYPE_ARRAY && node->kind!=XR_XIR_TYPE_MAP && node->kind!=XR_XIR_TYPE_SET &&
            node->kind!=XR_XIR_TYPE_TUPLE && node->kind!=XR_XIR_TYPE_UNION && node->kind!=XR_XIR_TYPE_DATA_UNION &&
            !(node->kind==XR_XIR_TYPE_SLICE && node->element==XR_XIR_U8) &&
            !(node->kind==XR_XIR_TYPE_MUT_SLICE &&
              (node->element==XR_XIR_U8 || node->element==XR_XIR_I64)) &&
            !((node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR) && node->element==XR_XIR_U8) &&
            node->kind!=XR_XIR_TYPE_NULLABLE && node->kind!=XR_XIR_TYPE_CELL && node->kind!=XR_XIR_TYPE_ITERATOR &&
            !((node->kind==XR_XIR_TYPE_ATOMIC || node->kind==XR_XIR_TYPE_TASK) &&
              node->element==XR_XIR_I64))
            return XR_XIR_BAD_STAGE;
    }
    return XR_XIR_OK;
}
static bool library_catalog_type(const XrXirModule *module, const XrXirGeneric *generic, XrXirType type) {
    if (library_catalog_builtin(type) || type==XR_XIR_U8 || type==XR_XIR_BUFFER_STORAGE) return true;
    if (xr_xir_type_node(module->types,type)) return true;
    uint32_t ordinal = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
    return generic && (uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE &&
        (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT && ordinal < generic->parameter_count;
}
static XrXirStatus library_catalog_generic(const XrXirModule *module, const XrXirGeneric *generic) {
    if (!generic) return XR_XIR_OK;
    for (uint32_t p = 0; p < generic->parameter_count; ++p) {

        const XrXirConstraint *constraint = &generic->constraints[p];
        uint32_t kind=xr_xir_binder_kind(generic,p);
        if ((kind!=XR_XIR_BINDER_TYPE && kind!=XR_XIR_BINDER_RESULT_VARIABLE) ||
            (constraint->markers & ~XR_XIR_CONSTRAINT_MASK)) return XR_XIR_BAD_STAGE;
    }
    for (uint32_t a = 0; a < generic->argument_count; ++a) {

        XrXirType type=generic->arguments[a];
        if (!library_catalog_type(module,generic,type) && !xr_xir_type_is_number(type))
            return XR_XIR_BAD_STAGE;
    }
    return XR_XIR_OK;
}
static XrXirStatus library_catalog_shape(const XrXirModule *m,
    const XrXirConstruction *construction) {
    const XrXirDeclarations *d=m->declarations;
    uint32_t nominal_count=m->types && m->types->nominals ? m->types->nominals->count : 0;
    if (!construction || xr_xir_compile_construction_count(construction)!=nominal_count) return XR_XIR_BAD_STRUCTURE;
    /* Common checking has verified metadata. Source import relocates every
     * selected site, complete ordered key and provider before publication. */
    const XrXirComptimeTable *comptime=xr_xir_compile_construction_comptime(construction);
    if (!comptime) return XR_XIR_BAD_STRUCTURE;
    if(m->linkage_kind!=XR_XIR_LIBRARY || m->stage!=XR_XIR_CHECKED) return XR_XIR_BAD_STAGE;
    if(!d || !d->module_count || !d->modules) return XR_XIR_BAD_STAGE;
    /* State remains lexically private. The shared checker has verified each
     * initializer and access; import bounds the owned relocation surface. */
    const XrXirSlotFacts *slot_facts=xr_xir_compile_construction_slots(construction);
    for (uint32_t s=0; s<d->slot_count; ++s) {

        const XrXirSlot *slot=&d->slots[s];
        if (slot->module>=d->module_count || slot->mutable>1 ||
            !library_catalog_state_slot(m->types,d,slot_facts,s))
            return XR_XIR_BAD_STAGE;
    }
    XrXirStatus typed_status = library_catalog_closed_types(m);
    if (typed_status != XR_XIR_OK) return typed_status;
    /* The reader has completely verified this evidence. Instances cannot
     * authorize declaration import, even when their body is scalar. */
    if (m->provenance) {

        if (m->provenance->kind != XR_XIR_EVIDENCE_TEMPLATE) return XR_XIR_BAD_STAGE;
    }
    for(uint32_t f=0;f<m->function_count;++f){

        const XrXirFunction *fn=&m->functions[f];
        const XrXirGeneric *generic = m->generics ? &m->generics[f] : NULL;
        XrXirStatus status = library_catalog_generic(m,generic);
        if (status != XR_XIR_OK) return status;
        if((fn->result!=XR_XIR_UNIT&&!library_catalog_type(m,generic,fn->result)) ||
            d->functions[f].cleanup_owner ||
            (!d->functions[f].nominal_owner && d->functions[f].method_kind!=XR_XIR_NON_MEMBER) ||
            (d->functions[f].nominal_owner && d->functions[f].method_kind!=XR_XIR_CONSTRUCTOR &&
             d->functions[f].method_kind!=XR_XIR_MEMBER_HELPER &&
             d->functions[f].method_kind!=XR_XIR_MATERIALIZER &&
             d->functions[f].method_kind!=XR_XIR_CONSTRUCTOR_FIELDS &&
             d->functions[f].method_kind!=XR_XIR_READ_METHOD &&
             d->functions[f].method_kind!=XR_XIR_STATIC_METHOD))
            return XR_XIR_BAD_STAGE;
        if (d->functions[f].method_kind==XR_XIR_MEMBER_HELPER) {
            bool bound=false;
            uint32_t owner=d->functions[f].nominal_owner-1;
            const XrXirNominalDeclaration *record=&m->types->nominals->declarations[owner];
            const XrXirConstructionRow *row=xr_xir_compile_construction_row(construction,owner);
            if (!row || row->field_count!=record->field_count || (row->field_count && !row->field_initializers))
                return XR_XIR_BAD_STRUCTURE;
            for (uint32_t field=0; field<record->field_count; ++field) {

                bound |= row->field_initializers[field]==f+1;
            }
            for (uint32_t a=0; m->defaults && a<m->defaults->count; ++a) {

                bound |= m->defaults->records[a].function==f;
            }
            for (uint32_t s=0;s<comptime->site_count;++s) {

                bound |= comptime->sites[s].helper==f;
            }
            for (uint32_t b=0;b<comptime->binding_count;++b) {

                bound |= comptime->bindings[b].provider==f;
            }
            /* Closed comptime thunks carry no generic site. They remain
             * private zero-argument functions with ordinary lexical checking;
             * import does not authorize their execution or field access. */
            if (!bound && (fn->parameter_count || (generic && generic->parameter_count) ||
                d->functions[f].exported || d->functions[f].member_access ||
                d->functions[f].test_role || d->functions[f].promises)) return XR_XIR_BAD_STAGE;
        }
        for (uint32_t p = 0; p < fn->parameter_count; ++p) {

            if (!library_catalog_type(m,generic,fn->parameters[p]))
                return XR_XIR_BAD_STAGE;
        }
        for(uint32_t i=0;i<fn->instruction_count;++i){

            const XrXirInstruction *op=&fn->instructions[i];
            if (op->op==XR_XIR_TO_STRING) {
                status = library_catalog_to_string(m, f, op, NULL);
                if (status != XR_XIR_OK) return status;
                continue;
            }
            if (op->op == XR_XIR_INVOKE_JSON_PARSE) {
                if (!xir_json_codec_site_at(construction, f, i)) return XR_XIR_BAD_STRUCTURE;
                continue;
            }
            if (!library_catalog_local_instruction(m, fn, op) &&
                op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE && op->op!=XR_XIR_GO && op->op!=XR_XIR_GO_MAIN &&
                op->op!=XR_XIR_GO_BACKGROUND && op->op!=XR_XIR_GO_MAIN_BACKGROUND &&
                op->op!=XR_XIR_GO_PINNED && op->op!=XR_XIR_GO_PINNED_BACKGROUND &&
                op->op!=XR_XIR_FUNCTION_REF && op->op!=XR_XIR_CLASS_METHOD_REF && op->op!=XR_XIR_GENERATOR_NEW &&
                op->op!=XR_XIR_CALL_REQUIREMENT && op->op!=XR_XIR_CALL_DEFAULT &&
                op->op!=XR_XIR_INVOKE_DEFAULT && op->op!=XR_XIR_ERROR_IS &&
                op->op!=XR_XIR_CONST_STRING && op->op!=XR_XIR_MAP_LITERAL && op->op!=XR_XIR_SLOT_LOAD &&
                op->op!=XR_XIR_SLOT_INIT && op->op!=XR_XIR_SLOT_STORE &&
                op->op!=XR_XIR_SLOT_PLACE && op->op!=XR_XIR_SLOT_GROUP_INIT)
                return XR_XIR_BAD_STAGE;
        }
    }
    return XR_XIR_OK;
}

#endif /* XXIR_LIBRARY_IMPORT_SHAPE_INC */
