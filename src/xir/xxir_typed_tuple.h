/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Ordered tuple facts belong to the actual type pool and construction body. */
#ifndef XXIR_TYPED_TUPLE_H
#define XXIR_TYPED_TUPLE_H
#include "xxir_typed_body.h"
#include "xxir_typed_conversion.h"

typedef enum XrXirTypedTupleKind {XR_XIR_TYPED_TUPLE_OTHER,XR_XIR_TYPED_TUPLE_UNIT,XR_XIR_TYPED_TUPLE_ORDERED} XrXirTypedTupleKind;
typedef XrXirStatus (*XrXirTypedTupleIntern)(void *,const XrXirTypeNode *,XrXirType *);
typedef struct XrXirTypedTuplePool {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    XrCompileRequestControl *control;
    void *intern_owner;
    XrXirTypedTupleIntern intern;
} XrXirTypedTuplePool;
/* A structural view is a synchronous borrow, never an executable use. */
typedef struct XrXirTypedTupleView {
    const XrXirTypes *owner;
    const XrXirCallableParameter *fields;
    XrXirType type;
    uint32_t count,physical_count;
} XrXirTypedTupleView;
typedef struct XrXirTypedTupleShape {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedTupleShape;
typedef struct XrXirTypedTupleContext {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedTupleContext;
typedef struct XrXirTypedTupleExpected {XrXirType type;bool present,infer_result,inferred;} XrXirTypedTupleExpected;
typedef enum XrXirTypedTupleContextKind {XR_XIR_TYPED_TUPLE_EXACT,XR_XIR_TYPED_TUPLE_PREFIX} XrXirTypedTupleContextKind;
typedef struct XrXirTypedTupleContextInput {
    const XrXirTypes *types;
    const XrXirTypedTupleExpected *fields;
    XrXirType type;
    uint32_t count;
    XrXirTypedTupleContextKind kind;
    bool from_type,inferred;
} XrXirTypedTupleContextInput;
typedef struct XrXirTypedTupleField {XrXirType type;uint32_t physical;} XrXirTypedTupleField;
typedef struct XrXirTypedTupleInfo {
    XrXirType type;
    const XrXirTypedTupleField *fields;
    const uint32_t *physical_fields;
    uint32_t count,physical_count;
} XrXirTypedTupleInfo;
typedef struct XrXirTypedTupleValue {XrXirType type;uint32_t value;} XrXirTypedTupleValue;
typedef struct XrXirTypedTupleConstructInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedTupleShape shape;
    XrXirTypedTupleContext context;
    const XrXirTypedTupleValue *values;
    const XrXirTypedConversionContext *conversion; /* Synchronous existing A2 owner. */
    uint32_t count,context_offset;
} XrXirTypedTupleConstructInput;
typedef struct XrXirTypedTupleFieldInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedTupleShape shape;
    XrXirType receiver_type;
    uint32_t receiver,field;
} XrXirTypedTupleFieldInput;
typedef struct XrXirTypedTupleAction {
    XrXirTypedBodyUse use;
    XrXirTypedTupleShape shape;
    XrXirTypedTupleInfo tuple;
    XrXirType type;
    XrXirOp operation;
    uint32_t field;
} XrXirTypedTupleAction;

XR_FUNC XrXirTypedTupleKind xr_xir_typed_tuple_kind(const XrXirTypes *,XrXirType);
XR_FUNC XrXirStatus xr_xir_typed_tuple_view(const XrXirTypes *,XrXirType,XrCompileRequestControl *,XrXirTypedTupleView *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_tuple_field_type(const XrXirTypes *,XrXirType,uint32_t,XrCompileRequestControl *,XrXirType *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_tuple_arity(const XrXirTypes *,XrXirType,uint32_t,XrCompileRequestControl *,const char **);
/* The interner is synchronous. The returned identity is checked in its actual
 * receiving pool; input fields are copied before a callback can grow it. */
XR_FUNC XrXirStatus xr_xir_typed_tuple_type(const XrXirTypedTuplePool *,const XrXirCallableParameter *,uint32_t,XrXirType *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_receive(XrXirTypedBody *,const XrXirTypes *,XrXirType,XrCompileRequestControl *,XrXirTypedTupleShape *,const char **);
XR_FUNC bool xr_xir_typed_body_tuple_info(const XrXirTypedBody *,XrXirTypedTupleShape,XrXirTypedTupleInfo *);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_context(XrXirTypedBody *,const XrXirTypedTupleContextInput *,XrCompileRequestControl *,XrXirTypedTupleContext *,const char **);
XR_FUNC bool xr_xir_typed_body_tuple_expected(const XrXirTypedBody *,XrXirTypedTupleContext,uint32_t,XrXirTypedTupleExpected *);
XR_FUNC bool xr_xir_typed_body_tuple_context_size(const XrXirTypedBody *,XrXirTypedTupleContext,uint32_t *);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_context_slice(XrXirTypedBody *,XrXirTypedTupleContext,uint32_t,uint32_t,XrCompileRequestControl *,XrXirTypedTupleContext *);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_arity(const XrXirTypedBody *,XrXirTypedTupleShape,uint32_t,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_construct(XrXirTypedBody *,const XrXirTypedTupleConstructInput *,XrCompileRequestControl *,XrXirTypedTupleAction *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_tuple_field(XrXirTypedBody *,const XrXirTypedTupleFieldInput *,XrCompileRequestControl *,XrXirTypedTupleAction *,const char **);
#endif // XXIR_TYPED_TUPLE_H
