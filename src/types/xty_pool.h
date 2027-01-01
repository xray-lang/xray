/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_pool.h - Canonical owned constructed-type identities
 *
 * KEY CONCEPT:
 *   A local type ID has a kind only in its verified owning descriptor pool.
 */
#ifndef XTY_POOL_H
#define XTY_POOL_H
#include "xcompile_context.h"
#include "xcompile_status.h"
#include "xty_node.h"
#include "../base/xcompile_request.h"
#include "xty_nominal.h"
#include "xty_description.h"
#include "../shared/xr_param_mode.h"
/* What a callable asks of the thread: nothing, one that stays the same, or the
 * main thread of the program, which also stays the same. */
static inline uint32_t xr_xir_callable_thread_level(uint32_t flags) {
    return flags & XR_XIR_CALLABLE_MAIN ? 2u : flags & XR_XIR_CALLABLE_PINNED ? 1u : 0u;
}
static inline bool xr_xir_callable_flags_valid(uint32_t flags) {
    const uint32_t thread = flags & XR_XIR_CALLABLE_THREAD;
    return !(flags & ~(XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_WAIT |
                      XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_SENDABLE |
                      XR_XIR_CALLABLE_LENDS_RECEIVER)) &&
        (!(flags & XR_XIR_CALLABLE_LENDS_RECEIVER) || !(flags & (XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_SENDABLE))) &&
        (flags & XR_XIR_CALLABLE_WAIT) != XR_XIR_CALLABLE_WAIT &&
        thread != XR_XIR_CALLABLE_THREAD && (!(flags & XR_XIR_CALLABLE_SENDABLE) || !thread) &&
        (!(flags & XR_XIR_CALLABLE_C_ABI) ||
            ((flags & XR_XIR_CALLABLE_NO_SUSPEND) && !(flags & XR_XIR_CALLABLE_REST)));
}
/* Whether a function of type SOURCE can stand where TARGET is asked for. The
 * target may promise less. What it says of the thread is not compared: a
 * function lent to a call runs with the code around the call, and only the
 * check of the program tree knows that code. A source that leaves its waiting
 * to the functions behind it fits every place; the effects of the program show
 * whether those functions keep what the place says. */
static inline bool xr_xir_callable_flags_compatible(uint32_t source, uint32_t target) {
    return xr_xir_callable_flags_valid(source) && xr_xir_callable_flags_valid(target) &&
        !((source ^ target) & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_LENDS_RECEIVER)) &&
        !((source & XR_XIR_CALLABLE_SUSPENDS) && (target & XR_XIR_CALLABLE_NO_SUSPEND)) &&
        !(target & ~source & XR_XIR_CALLABLE_SENDABLE);
}
XR_FUNC const XrXirTypeNode *xr_xir_type_node(const XrXirTypes *types, XrXirType type);
/* Whether two rows describe one type, by everything a type is known by. The
 * fields of a nominal type follow from its declaration and are left out. */
XR_FUNC bool xr_xir_type_node_same(const XrXirTypeNode *a, const XrXirTypeNode *b);
XR_FUNC uint32_t xr_xir_type_node_hash(const XrXirTypeNode *node);
XR_FUNC const XrXirTypeNode *xr_xir_callable_signature(const XrXirTypes *types, XrXirType type);
/* The function type of a value that is a function or may be one: TYPE itself, or
 * what the nullable TYPE holds. XR_XIR_NEVER for every other type. */
XR_FUNC XrXirType xr_xir_held_callable(const XrXirTypes *types, XrXirType type);
XR_FUNC const XrXirTypeNode *xr_xir_held_signature(const XrXirTypes *types, XrXirType type);
/* Whether a value of the type can bring a function of this program along, and
 * with it what that function captured. Having none changes nothing else. */
XR_FUNC bool xr_xir_type_holds_function(const XrXirTypes *types, XrXirType type);
/* Whether the type is a function type that leaves open whether a call waits. */
static inline bool xr_xir_callable_wait_open(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_held_signature(types, type);
    return node && !(node->flags & XR_XIR_CALLABLE_WAIT);
}
static inline bool xr_xir_callable_callback_open(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_held_signature(types, type);
    for (uint32_t p = 0; node && p < node->parameter_count; ++p)
        if (xr_xir_callable_wait_open(types, node->parameters[p].type)) return true;
    return false;
}
/* A function type inside another type is settled: it says whether a call of it
 * waits, and what each of its callback parameters does. Only the variable that
 * holds a known function, and a callback parameter that ends with the call,
 * leave the first to the functions behind them. */
static inline bool xr_xir_callable_settled(const XrXirTypes *types, XrXirType type) {
    return !xr_xir_callable_wait_open(types, type) && !xr_xir_callable_callback_open(types, type);
}
static inline bool xr_xir_callable_parameter_settled(const XrXirTypes *types, const XrXirCallableParameter *parameter) {
    const XrXirTypeNode *node = xr_xir_held_signature(types, parameter->type);
    return !node || (((node->flags & XR_XIR_CALLABLE_WAIT) ||
        (!parameter->escaping && !(node->flags & XR_XIR_CALLABLE_SENDABLE))) &&
        !xr_xir_callable_callback_open(types, parameter->type));
}
/* Whether a function whose parameter has the type HAS can take the place of
 * one whose parameter has the type GIVEN. A callback parameter of a function
 * with a body takes every callback of its shape, waiting or not. */
XR_FUNC bool xr_xir_callable_parameter_takes(const XrXirTypes *types, XrXirType has, XrXirType given);
/* CALLABLE.element is its required canonical error type. Unit denotes an
 * invalid query, never an omitted or inferred error bound. */
XR_FUNC XrXirType xr_xir_callable_error(const XrXirTypes *types, XrXirType type);
/* Error unions are metadata; their members have declaration-local Error proof.
 * The temporary normalized vector belongs to the caller and must be released
 * with xr_compile_resources_free. A nonempty vector needs an owned pool node;
 * otherwise scalar is the canonical Never, Error, or singleton expression. */
typedef struct XrXirErrorUnion {
    XrXirType scalar;
    XrXirCallableParameter *members;
    uint32_t count;
} XrXirErrorUnion;
XR_FUNC XrXirStatus xr_xir_compile_error_union(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirType *members, uint32_t count, XrXirErrorUnion *output);
/* Both expressions must already have their declaration-local Error proof. */
XR_FUNC bool xr_xir_error_bound_accepts(const XrXirTypes *types, XrXirType actual, XrXirType bound);
/* Source and receiving pools have authenticated declaration correspondence.
 * Argument expressions already belong to the receiving pool. */
typedef bool (*XrXirNominalMatch)(void *owner,const XrXirTypes *source,
    const XrXirTypeNode *from,const XrXirTypes *target,const XrXirTypeNode *to);
typedef struct XrXirErrorMatch {
    const XrXirTypes *source_types,*actual_types;
    const XrXirType *arguments;
    uint32_t argument_count;
    XrXirType bound,actual;
    void *owner;
    XrXirNominalMatch nominal_match;
} XrXirErrorMatch;
XR_FUNC XrXirStatus xr_xir_compile_error_substitution_accepts(const XrXirCompileContext *context,
    const XrXirErrorMatch *match);
/* Ordered tuple fields use mode-zero parameter storage; arity zero is Unit. */
XR_FUNC const XrXirTypeNode *xr_xir_tuple_signature(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_callable(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_c_callable(const XrXirTypes *types, XrXirType type);
/* The shared walker borrows an explicit work policy in either allocation domain. */
XR_FUNC XrXirStatus xr_xir_callable_weakening_admit(const XrXirTypes *types,
    XrXirType source, XrXirType target, void *work_owner, bool (*charge)(void *, uint64_t));
XR_FUNC XrXirStatus xr_xir_compile_callable_weakening(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirType source, XrXirType target);
/* Classification requires a verified pool and grants no operation authority. */
/* Structural classification grants no construction or execution authority. */
XR_FUNC bool xr_xir_type_is_sender(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_receiver(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_channel(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_channel_element(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_atomic(const XrXirTypes *types, XrXirType type);
/* Iterator identity does not prove Sendable or grant execution authority. */
XR_FUNC XrXirType xr_xir_iterator_element(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_task_element(const XrXirTypes *types, XrXirType type);
/* A Thread<T> handle; xr_xir_task_element names its T. */
XR_FUNC bool xr_xir_type_is_thread(const XrXirTypes *types, XrXirType type);
/* Executable parameter families still require definition-site Sendable proof. */
XR_FUNC bool xr_xir_task_parameter_supported(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_atomic_element(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_array(const XrXirTypes *types, XrXirType type);
/* Ordinary mutable view parameters use the unsigned window carriers. Local
 * mutable loans and read windows also support i64. Fixed storage does not
 * grant a borrowing ABI to any of its elements. */
static inline bool xr_xir_unsigned_window_element(XrXirType element) {
    return element == XR_XIR_U8 || element == XR_XIR_U32 || element == XR_XIR_U64;
}
static inline bool xr_xir_array_window_element(XrXirType element) {
    return element == XR_XIR_I64 || xr_xir_unsigned_window_element(element);
}
/* Fixed byte lengths are scalar metadata, never repeated parameter rows. */
static inline uint32_t xr_xir_type_parameter_slots(const XrXirTypeNode *node) {
    return node && node->kind!=XR_XIR_TYPE_FIXED_ARRAY ? node->parameter_count : 0;
}
XR_FUNC bool xr_xir_type_is_fixed_array(const XrXirTypes *types, XrXirType type);
XR_FUNC uint32_t xr_xir_fixed_array_length(const XrXirTypes *types, XrXirType type);
/* Raw byte packing is only defined for the four integer elements. Records
 * need their own field layout and the lifetime of every nested owner. */
static inline bool xr_xir_fixed_array_element_admitted(XrXirType element) {
    return element == XR_XIR_U8 || element == XR_XIR_U32 || element == XR_XIR_U64 || element == XR_XIR_I64;
}
/* A nullable payload and the repeated record of a fixed array each add one
 * inline dependency. Packed integer lanes have their complete layout already. */
static inline bool xr_xir_inline_element_node(const XrXirTypeNode *node) {
    return node->kind == XR_XIR_TYPE_NULLABLE ||
        (node->kind == XR_XIR_TYPE_FIXED_ARRAY && !xr_xir_fixed_array_element_admitted(node->element));
}
/* The parts needed to lay out a value. A class field is a handle, so a
 * caller following a field must stop at a class reference. */
static inline bool xr_xir_inline_value_node(const XrXirTypeNode *node) {
    return node->kind == XR_XIR_TYPE_NOMINAL || node->kind == XR_XIR_TYPE_TUPLE ||
        node->kind == XR_XIR_TYPE_DATA_UNION || xr_xir_inline_element_node(node);
}
static inline uint32_t xr_xir_inline_component_count(const XrXirTypeNode *node) {
    if (node->kind == XR_XIR_TYPE_NOMINAL) return node->nominal.field_count;
    if (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_DATA_UNION) return node->parameter_count;
    return xr_xir_inline_element_node(node) ? 1 : 0;
}
static inline XrXirType xr_xir_inline_component(const XrXirTypeNode *node, uint32_t index) {
    if (node->kind == XR_XIR_TYPE_NOMINAL) return node->nominal.fields[index];
    return xr_xir_inline_element_node(node) ? node->element : node->parameters[index].type;
}
static inline uint32_t xr_xir_fixed_array_element_size(XrXirType element) {
    return xr_xir_fixed_array_element_admitted(element) ? xr_xir_integer_bits(element) / 8 : 0;
}
/* The element type an admitted fixed array stores; Unit when it stores none. */
XR_FUNC XrXirType xr_xir_fixed_array_element(const XrXirTypes *types, XrXirType type);
/* Element eligibility for runtime values, including copyable records. */
XR_FUNC bool xr_xir_fixed_array_value_element(const XrXirTypes *types, XrXirType element);
/* Byte extent of packed integers, zero for any other storage. */
XR_FUNC uint64_t xr_xir_fixed_array_bytes(const XrXirTypes *types, XrXirType type);
/* What every use of a value that may still be null is told. */
#define XR_XIR_MAY_BE_NULL "E0379: this value may be null: check it for null or unwrap it with ! first"
XR_FUNC bool xr_xir_type_is_nullable(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_nullable_element(const XrXirTypes *types, XrXirType type);
/* Bounded closed class storage capability; grants no access or generic proof. */
XR_FUNC XrXirStatus xr_xir_compile_class_field_verify(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_cell(const XrXirTypes *types, XrXirType type);
/* This projection requires a completely validated declaration ordinal set.
 * It conveys no loan, lifetime or executable entry permission. */
static inline uint32_t xr_xir_declared_parameter_mode(const XrXirTypes *types,
    XrXirType type,const uint32_t *consumes,uint32_t count,uint32_t parameter) {
    uint32_t low=0,high=count;
    while(low<high) {
        uint32_t middle=low+(high-low)/2;
        if(consumes[middle]<parameter)low=middle+1;else high=middle;
    }
    return low<count&&consumes[low]==parameter?XR_PARAM_MOVE:
        xr_xir_type_is_cell(types,type)?XR_PARAM_REF:XR_PARAM_READ;
}
/* Physical storage validity does not establish the declared mode or authority. */
static inline bool xr_xir_callable_parameter_storage_valid(const XrXirTypes *types,
    const XrXirCallableParameter *parameter) {
    if (!parameter || parameter->escaping > 1u ||
        (parameter->escaping && (parameter->mode == XR_PARAM_REF ||
         !xr_xir_type_holds_function(types, parameter->type)))) return false;
    bool cell = xr_xir_type_is_cell(types, parameter->type);
    return parameter->mode == XR_PARAM_READ || parameter->mode == XR_PARAM_MOVE ? !cell :
        parameter->mode == XR_PARAM_REF && cell;
}
/* A function value given for a type parameter outlives the call. A substituted
 * parameter is therefore escaping although its declaration names no function. */
static inline bool xr_xir_substituted_parameter_escaping(const XrXirTypes *source_types,
    const XrXirCallableParameter *declared, const XrXirTypes *types, XrXirType substituted) {
    return declared->escaping || (!xr_xir_held_signature(source_types, declared->type) &&
        xr_xir_type_holds_function(types, substituted));
}
XR_FUNC bool xr_xir_type_is_nominal(const XrXirTypes *types, XrXirType type);
/* Classification grants neither descriptor validity nor operation authority. */
XR_FUNC bool xr_xir_type_is_struct(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_enum(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_class(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_owned(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_cell_element(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_array_element(const XrXirTypes *types, XrXirType type);
/* The first inner Array in a bounded Array chain ending in the exact leaf. */
XR_FUNC XrXirType xr_xir_nested_array_element_for_leaf(const XrXirTypes *, XrXirType type, XrXirType leaf);
XR_FUNC XrXirType xr_xir_nested_i64_array_element(const XrXirTypes *, XrXirType type);
XR_FUNC uint32_t xr_xir_type_span(const XrXirTypes *types, XrXirType type);
/* Structural admission precedes declaration-context constraint proofs. */
XR_FUNC XrXirStatus xr_xir_compile_type_expression_shape(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirType type, uint32_t parameter_count);
XR_FUNC XrXirStatus xr_xir_compile_type_descriptors_verify(const XrXirCompileContext *compile_context, const XrXirTypes *types);
/* Requires admitted descriptor indexes. Newly substituted fields receive the
 * visibility and finite inline-layout checks before their owner publishes them. */
XR_FUNC XrXirStatus xr_xir_compile_nominal_field_graph_verify(
    const XrXirCompileContext *compile_context, const XrXirTypes *types);
/* Where the field graph closed a by-value cycle: a nominal declaration on
 * the cycle and its field that continues it, or UINT32_MAX for both when the
 * graph failed some other way or holds no cycle. */
typedef struct XrXirFieldCycle { uint32_t declaration; uint32_t field; } XrXirFieldCycle;
/* The same check as the field graph verifier, locating a cycle it rejects. */
XR_FUNC XrXirStatus xr_xir_compile_nominal_field_cycle(const XrXirCompileContext *compile_context,
    const XrXirTypes *types, XrXirFieldCycle *cycle);
XR_FUNC XrXirStatus xr_xir_compile_type_substitution_matches(const XrXirCompileContext *compile_context, const XrXirTypes *types, const XrXirType *arguments, uint32_t count, XrXirType expected, XrXirType actual);
/* Pools share nominal declaration identities; arguments name destination types. */
XR_FUNC XrXirStatus xr_xir_compile_type_substitution_matches_between(const XrXirCompileContext *compile_context, const XrXirTypes *source_types, const XrXirTypes *types, const XrXirType *arguments, uint32_t count, XrXirType expected, XrXirType actual);
XR_FUNC XrXirStatus xr_xir_compile_types_structure_verify(const XrXirCompileContext *compile_context, const XrXirTypes *types);
/* Counts parameter slots in a structurally verified pool, bounded by its context. */
XR_FUNC XrXirStatus xr_xir_compile_types_parameter_count(const XrXirCompileContext *context,
    const XrXirTypes *types, uint32_t *output);
/* Shape only: neither answer proves that a key is Hashable. */
XR_FUNC bool xr_xir_type_is_map(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_type_is_set(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_map_key(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_map_element(const XrXirTypes *types, XrXirType type);
XR_FUNC XrXirType xr_xir_set_element(const XrXirTypes *types, XrXirType type);
/* Snapshot cloning requires successful descriptor-pool verification first.
 * Control is synchronously borrowed and never enters the result. Failure
 * releases initialized children and preserves the caller's output. */
XR_FUNC XrXirStatus xr_xir_compile_types_clone(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrCompileRequestControl *control, XrXirTypes **output);
XR_FUNC void xr_xir_compile_types_free(XrXirTypes *types);
#endif // XTY_POOL_H
