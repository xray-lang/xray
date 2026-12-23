/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Nominal construction owns declaration shapes, helper identities and uses. */
#ifndef XXIR_TYPED_NOMINAL_H
#define XXIR_TYPED_NOMINAL_H
#include "xxir_typed_body.h"
#include "../types/xty_nominal.h"

typedef struct XrXirConstruction XrXirConstruction;
typedef struct XrXirTypedNominalShape {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedNominalShape;
typedef struct XrXirTypedNominalPlan {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedNominalPlan;
typedef XrXirStatus (*XrXirTypedNominalResolve)(void *,const XrXirType *,uint32_t,XrXirType,XrXirType *);
typedef struct XrXirTypedNominalPool {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    XrCompileRequestControl *control;
    void *resolve_owner;
    XrXirTypedNominalResolve resolve;
} XrXirTypedNominalPool;
/* This independent live-pool borrow creates no executable use. */
typedef struct XrXirTypedNominalView {
    const XrXirTypes *owner;
    XrXirType type;
    XrXirNominalKind kind;
    uint32_t declaration,flags,field_count,variant_count,argument_count;
} XrXirTypedNominalView;
typedef struct XrXirTypedNominalSelection {uint32_t index;bool present;} XrXirTypedNominalSelection;
typedef struct XrXirTypedNominalField {
    XrXirLiteral name;
    XrXirType declared,type;
    uint32_t flags;
    bool ready;
} XrXirTypedNominalField;
typedef struct XrXirTypedNominalInfo {
    XrXirType type;
    XrXirNominalKind kind;
    uint32_t declaration,module,flags,count,variant_count,argument_count;
    const XrXirTypedNominalField *fields;
    const XrXirNominalVariant *variants;
    const XrXirType *arguments;
} XrXirTypedNominalInfo;
typedef struct XrXirTypedNominalImport {
    const XrXirTypes *types;
    const XrXirConstruction *construction;
    uint32_t declaration;
} XrXirTypedNominalImport;
typedef struct XrXirTypedNominalDeclarationInput {
    const XrXirTypes *types;
    uint32_t declaration,module,source_declaration;
    const uint32_t *field_initializers;
    bool explicit_initializer;
    const XrXirTypedNominalImport *imported;
} XrXirTypedNominalDeclarationInput;
typedef enum XrXirTypedNominalFunctionKind {
    XR_XIR_TYPED_NOMINAL_EXPLICIT,XR_XIR_TYPED_NOMINAL_IMPLICIT,XR_XIR_TYPED_NOMINAL_FIELD_DEFAULT
} XrXirTypedNominalFunctionKind;
typedef struct XrXirTypedNominalFunction {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedNominalFunction;
typedef struct XrXirTypedNominalFunctionInput {
    uint32_t declaration,function,field,source_declaration;
    XrXirTypedNominalFunctionKind kind;
    XrXirTypedNominalFunction source;
} XrXirTypedNominalFunctionInput;
typedef struct XrXirTypedNominalDefaults {
    uint32_t constructor,implicit_initializer,count;
    const uint32_t *fields;
    bool available,imported;
} XrXirTypedNominalDefaults;
typedef struct XrXirTypedNominalValue {XrXirType type;uint32_t value;XrXirTypedBodyUse producer;} XrXirTypedNominalValue;
typedef enum XrXirTypedNominalSupplierKind {
    XR_XIR_TYPED_NOMINAL_DEFAULT, XR_XIR_TYPED_NOMINAL_EXPLICIT_VALUE, XR_XIR_TYPED_NOMINAL_SPREAD_VALUE
} XrXirTypedNominalSupplierKind;
typedef struct XrXirTypedNominalComponent {
    XrXirLiteral name;
    XrXirTypedNominalShape shape;
    XrXirType type;
    uint32_t value;
    XrXirTypedNominalSupplierKind kind;
} XrXirTypedNominalComponent;
/* Owned ordinals and values survive component buffers and shape-vector growth. */
typedef struct XrXirTypedNominalSupplier {
    XrXirTypedNominalShape shape;
    XrXirType type;
    uint32_t component,value,field;
    XrXirTypedNominalSupplierKind kind;
} XrXirTypedNominalSupplier;
typedef enum XrXirTypedNominalPlanKind {XR_XIR_TYPED_NOMINAL_STRUCT_LITERAL,XR_XIR_TYPED_NOMINAL_ENUM_LITERAL} XrXirTypedNominalPlanKind;
typedef struct XrXirTypedNominalPlanInput {
    XrXirTypedNominalShape shape;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    uint32_t variant,count;
    XrXirTypedNominalPlanKind kind;
    bool provided,application_pending;
} XrXirTypedNominalPlanInput;
typedef struct XrXirTypedNominalAction {
    XrXirTypedBodyUse use;
    XrXirTypedNominalShape shape;
    XrXirOp operation;
    XrXirType type;
    uint32_t field,variant,function,count;
    const XrXirTypedNominalValue *values;
    const XrXirType *arguments;
    uint32_t argument_count;
} XrXirTypedNominalAction;
typedef struct XrXirTypedNominalUseInput {
    const XrXirTypedNominalPool *pool;
    XrXirTypedNominalShape shape;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirType type;
    const XrXirTypedNominalValue *values;
    uint32_t count,variant,receiver,field;
} XrXirTypedNominalUseInput;

XR_FUNC XrXirStatus xr_xir_typed_nominal_view(const XrXirTypes *,XrXirType,XrCompileRequestControl *,XrXirTypedNominalView *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_nominal_field_type(const XrXirTypedNominalPool *,XrXirType,uint32_t,XrXirType *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_nominal_variant(const XrXirTypes *,XrXirType,uint32_t,XrCompileRequestControl *,XrXirNominalVariant *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_nominal_variant_find(const XrXirTypes *,XrXirType,XrXirLiteral,XrCompileRequestControl *,XrXirTypedNominalSelection *);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_modules(XrXirTypedBody *,XrXirSourceModule *const *,XrXirGeneric *const *);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_declare(XrXirTypedBody *,const XrXirTypedNominalDeclarationInput *,XrCompileRequestControl *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_schedule(XrXirTypedBody *,uint32_t,uint32_t,XrCompileRequestControl *,uint32_t *,uint32_t *);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_bind(XrXirTypedBody *,const XrXirTypedNominalFunctionInput *,XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_import_bind(XrXirTypedBody *,uint32_t,const uint32_t *,uint32_t,XrCompileRequestControl *);
XR_FUNC bool xr_xir_typed_body_nominal_defaults(const XrXirTypedBody *,uint32_t,XrXirTypedNominalDefaults *);
XR_FUNC bool xr_xir_typed_body_nominal_defaultable(const XrXirTypedBody *,XrXirType);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_receive(XrXirTypedBody *,const XrXirTypes *,XrXirType,XrCompileRequestControl *,XrXirTypedNominalShape *,const char **);
XR_FUNC bool xr_xir_typed_body_nominal_info(const XrXirTypedBody *,XrXirTypedNominalShape,XrXirTypedNominalInfo *);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_field(XrXirTypedBody *,XrXirTypedNominalShape,const XrXirTypedNominalPool *,uint32_t,XrXirTypedNominalField *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_begin(XrXirTypedBody *,const XrXirTypedNominalPlanInput *,XrCompileRequestControl *,XrXirTypedNominalPlan *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_apply(XrXirTypedBody *,XrXirTypedNominalPlan,XrXirTypedNominalShape,XrCompileRequestControl *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_compose(XrXirTypedBody *,XrXirTypedNominalPlan,const XrXirTypedNominalPool *,
    const XrXirTypedNominalComponent *,uint32_t,const XrXirTypedNominalSupplier **,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_find(const XrXirTypedBody *,XrXirTypedNominalShape,XrXirLiteral,XrCompileRequestControl *,uint32_t *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_select(XrXirTypedBody *,XrXirTypedNominalPlan,XrXirLiteral,XrCompileRequestControl *,uint32_t *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_supply(XrXirTypedBody *,XrXirTypedNominalPlan,const XrXirTypedNominalPool *,uint32_t,XrXirTypedNominalValue,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_missing(const XrXirTypedBody *,XrXirTypedNominalPlan,uint32_t,XrCompileRequestControl *,bool *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_complete(XrXirTypedBody *,XrXirTypedNominalPlan,const XrXirTypedNominalPool *,XrXirTypedNominalAction *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_construct(XrXirTypedBody *,const XrXirTypedNominalUseInput *,XrCompileRequestControl *,XrXirTypedNominalAction *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_get(XrXirTypedBody *,const XrXirTypedNominalUseInput *,XrCompileRequestControl *,XrXirTypedNominalAction *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_default(XrXirTypedBody *,const XrXirTypedNominalUseInput *,XrCompileRequestControl *,XrXirTypedNominalAction *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_helper(XrXirTypedBody *,const XrXirTypedNominalUseInput *,XrCompileRequestControl *,XrXirTypedNominalAction *,const char **);
#endif // XXIR_TYPED_NOMINAL_H
