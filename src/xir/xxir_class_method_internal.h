/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_method_internal.h - Owned class slot target observations
 *
 * KEY CONCEPT:
 *   A selected target is derived from one complete module and the actual class.
 */
#ifndef XXIR_CLASS_METHOD_INTERNAL_H
#define XXIR_CLASS_METHOD_INTERNAL_H
#include "xxir.h"

/* Requires admitted declaration tables. Only checks the import of this call.
 * Member visibility and the declaration's calling convention are separate. */
XR_FUNC bool xir_imports_direct_call(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target);
/* Check the specialized receiver against the declaration at the matching
 * checked source instruction. The caller authenticates that source first. */
XR_FUNC bool xir_imports_class_instance(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target, const XrXirFunctionIdentity *declaration);

/* A call names its method in the instruction in front of it. That reference
 * makes no value and borrows its receiver. Any other CLASS_METHOD_REF is a
 * function value that keeps its receiver, and VALUE is its result. */
static inline bool xir_class_method_called(const XrXirInstruction *reference,
    const XrXirInstruction *next, uint32_t value) {
    return reference->op == XR_XIR_CLASS_METHOD_REF &&
        (next->op == XR_XIR_CALL_INDIRECT || next->op == XR_XIR_INVOKE_INDIRECT) && next->immediate == (int64_t)value;
}

typedef struct XirClassMethodTarget {
    uint32_t function;
    XrXirType receiver_type;
} XirClassMethodTarget;
typedef XrXirStatus (*XirClassMethodVisitor)(void *owner,const XirClassMethodTarget *target);

/* The members of every class of one module. An operation that asks about many
 * calls holds one, prepares it before the first question and frees it at its
 * end. Zero is an index that is not prepared; preparing it again is free. The
 * functions and classes of the module stay as they are in between. */
typedef struct XirClassMethodIndex {
    const XrXirFunction *functions;
    uint32_t function_count;
    uint8_t *has_child, *unique_member;
    uint32_t *slots;       /* methods by class and name, and the first of each name */
    uint32_t *next_named;  /* the next method of the same name, in function order */
    uint32_t *constructors, *field_helpers; /* by class; UINT32_MAX means several */
    size_t capacity;
} XirClassMethodIndex;
XR_FUNC XrXirStatus xir_compile_class_method_index_prepare(const XrXirCompileContext *context,
    const XrXirModule *module, XirClassMethodIndex *index, XrCompileRequestControl *control);
XR_FUNC void xir_compile_class_method_index_free(XirClassMethodIndex *index);

/* Check the producer, including the caller's scope and callable signature.
 * The slot and static receiver identify the enumeration within this module.
 * This alone does not select any actual target. */
typedef struct XirClassMethodSite {
    uint32_t slot;
    XrXirType receiver, anchor_receiver;
} XirClassMethodSite;
XR_FUNC XrXirStatus xir_compile_class_method_binding(const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XirClassMethodSite *site,XrCompileRequestControl *control);

/* The caller and instruction identify a checked CLASS_METHOD_REF producer.
 * The actual receiver must come from that Program's owning class arena. */
XR_FUNC XrXirStatus xir_compile_class_method_site(const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XrXirType actual_receiver,
    XirClassMethodTarget *output,XrCompileRequestControl *control);
/* Validate the binding and visit its static target followed by all overrides. */
XR_FUNC XrXirStatus xir_compile_class_method_site_candidates(const XrXirModule *module,
    const XirClassMethodIndex *index,uint32_t caller,uint32_t instruction,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_compile_class_method_candidates(const XrXirModule *module,
    const XirClassMethodIndex *index,XrXirType static_receiver,uint32_t slot,XirClassMethodVisitor visit,
    void *owner,XrCompileRequestControl *control);

/* The exact target of a producer whose receiver class has no descendants, or
 * UNRESOLVED. Call shape, lifetime and execution permission are separate. */
XR_FUNC XrXirStatus xir_compile_class_method_index_target(const XrXirModule *module,
    const XirClassMethodIndex *index, uint32_t caller, uint32_t instruction,
    XirClassMethodTarget *output, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_compile_class_method_declared_no_suspend(const XrXirModule *module,
    const XirClassMethodIndex *index, uint32_t slot, bool *output, XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_compile_class_dispatch_externally_open(const XrXirModule *module,
    XrXirType static_receiver, bool *output, XrCompileRequestControl *control);
/* The declaration that does not fit: a function, or a class. FIELD is its
 * position in the class when one field is the reason. What does not apply is
 * UINT32_MAX. */
typedef struct XirClassDeclarationSite {
    uint32_t function, nominal, field;
} XirClassDeclarationSite;
#define XIR_CLASS_DECLARATION_SITE_NONE ((XirClassDeclarationSite){UINT32_MAX, UINT32_MAX, UINT32_MAX})
XR_FUNC XrXirStatus xir_compile_class_declarations_verify(const XrXirModule *module,
    const XirClassMethodIndex *index, XirClassDeclarationSite *site, XrCompileRequestControl *control);

#endif // XXIR_CLASS_METHOD_INTERNAL_H
