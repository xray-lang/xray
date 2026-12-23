/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_body.h - Typed binding, place and call uses on one live type owner
 */
#ifndef XXIR_TYPED_BODY_H
#define XXIR_TYPED_BODY_H
#include "xxir.h"
#include "../base/xcompile_request.h"
#include "../shared/xr_param_mode.h"
#include "xxir_typed_collection.h"
#include "../hir/xhir_items.h"

typedef struct XrXirTypedBody XrXirTypedBody;
typedef struct XrXirTypedBodyUse {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedBodyUse;
typedef struct XrXirTypedBodyBinding {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedBodyBinding;
typedef struct XrXirTypedBodySignature {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedBodySignature;
typedef struct XrXirTypedBodyPlace {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedBodyPlace;
typedef struct XrXirTypedBodyScope {const XrXirTypedBody *owner;uint32_t index;} XrXirTypedBodyScope;
typedef struct XrXirTypedBodyOrigin {
    uint32_t function,module,node,binding;
    int line,column,end_line,end_column;
} XrXirTypedBodyOrigin;

typedef struct XrXirTypedCollectionValue {XrXirType type;uint32_t value;} XrXirTypedCollectionValue;
typedef struct XrXirTypedCollectionConstructInput {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedCollectionInput literal;
    const XrXirTypedCollectionValue *values;
    uint32_t count,ordinal;
    XrXirType result;
    const XrXirMapLiteral *provenance;
} XrXirTypedCollectionConstructInput;
/* Receives actual operands and provenance into the body owner. Projection
 * authenticates the emitted instruction against this immutable snapshot.
 * Array spread recipes use a typed empty seed and ordinary loop operations. */
XR_FUNC XrXirStatus xr_xir_typed_body_collection_construct(XrXirTypedBody *,const XrXirTypedCollectionConstructInput *,
    XrCompileRequestControl *,XrXirTypedBodyUse *,XrXirTypedCollectionError *);
typedef enum XrXirTypedBodyRule {XR_XIR_TYPED_BODY_IDENTITY,XR_XIR_TYPED_BODY_EQUAL,XR_XIR_TYPED_BODY_PROJECTION} XrXirTypedBodyRule;
typedef enum XrXirTypedBodyStorage {
    XR_XIR_TYPED_BODY_TEMPORARY,XR_XIR_TYPED_BODY_LOCAL,XR_XIR_TYPED_BODY_SLOT,XR_XIR_TYPED_BODY_UNIT_LOCAL,
    XR_XIR_TYPED_BODY_UNIT_SLOT
} XrXirTypedBodyStorage;
typedef struct XrXirTypedBodyInput {
    XrXirTypedBodyOrigin origin,definition;
    XrXirTypedBodyRule rule;
    XrXirType source,target,key;
    uint32_t formal,receiver_count;
    const char *failure; /* Static diagnostic spelling; never retained. */
} XrXirTypedBodyInput;
typedef struct XrXirTypedBodyAction {
    XrXirType source,target,key;
    XrXirOp operation;
    uint32_t formal,argument,receiver_count,argument_count,field;
    bool reference,consuming;
} XrXirTypedBodyAction;
typedef struct XrXirTypedBindingKey {uint32_t module,declaration,node,parent_declaration,function,storage;} XrXirTypedBindingKey;
typedef struct XrXirTypedBindingInput {
    const XrXirTypes *types;
    XrXirTypedBindingKey key;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    const char *name;
    size_t name_length;
    XrXirType logical,physical;
    XrXirType annotation;
    XrXirTypedBodyStorage storage;
    XrParamMode mode;
    uint32_t parameter,location,reader,writer;
    bool rebindable,construction,direct_borrowed,has_annotation,is_parameter,history;
} XrXirTypedBindingInput;
typedef enum XrXirTypedBindingUseKind {
    XR_XIR_TYPED_BINDING_READ,XR_XIR_TYPED_BINDING_ASSIGN,XR_XIR_TYPED_BINDING_WRITE,XR_XIR_TYPED_BINDING_CELL,
    XR_XIR_TYPED_BINDING_REFERENCE,XR_XIR_TYPED_BINDING_INITIALIZE,XR_XIR_TYPED_BINDING_PARAMETER,XR_XIR_TYPED_BINDING_CAPTURE,XR_XIR_TYPED_BINDING_COMPOUND,XR_XIR_TYPED_BINDING_INCREMENT,XR_XIR_TYPED_BINDING_PUBLISH,XR_XIR_TYPED_BINDING_TAKE
} XrXirTypedBindingUseKind;
typedef struct XrXirTypedBindingUseInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedBindingUseKind kind;
    XrXirType value,root_type;
    uint32_t value_id;
    bool projected;
    const char *type_failure;
} XrXirTypedBindingUseInput;
typedef enum XrXirTypedBindingRoute {
    XR_XIR_TYPED_BINDING_DIRECT,XR_XIR_TYPED_BINDING_UNIT,XR_XIR_TYPED_BINDING_LOCAL_CELL,
    XR_XIR_TYPED_BINDING_SLOT_VALUE,XR_XIR_TYPED_BINDING_SLOT_CELL
} XrXirTypedBindingRoute;
typedef struct XrXirTypedBindingAction {
    XrXirTypedBodyUse use;
    XrXirTypedBodyBinding binding;
    XrXirTypedBindingRoute route;
    XrXirType logical,physical;
    XrXirOp operation;
    uint32_t location,accessor;
    bool history;
} XrXirTypedBindingAction;
/* These views are the real surrounding construction's descriptors. They are
 * synchronous borrows and close with the type view; no numeric revision grants
 * declaration authority. Owned scopes and signatures snapshot received facts. */
struct XrXirTypedSignatureInput;
typedef struct XrXirTypedCallDeclarationNames {
    const XrXirLiteral *parameters;
    uint32_t count;
} XrXirTypedCallDeclarationNames;
/* The declaration owner resolves a verified signature identity, never a call's
 * supplied labels. Returned bytes are borrowed only during the receive. */
typedef XrXirStatus (*XrXirTypedCallNamesFn)(void *, const struct XrXirTypedSignatureInput *,
                                     XrXirTypedCallDeclarationNames *);

typedef struct XrXirTypedBodyDeclarations {
    XrXirFunction *const *functions;
    XrXirFunctionIdentity *const *identities;
    const uint32_t *function_count,*module_count;
    const XrXirDefaultTable *defaults;
    const XrXirInterfaceTable *interfaces;
    XrXirSlot *const *slots;
    const uint32_t *slot_count;
    XrXirTypedCallNamesFn call_names;
    void *call_names_data;
    XrHirItems *const *items;
} XrXirTypedBodyDeclarations;
typedef enum XrXirTypedPlaceKind {
    XR_XIR_TYPED_PLACE_ROOT,XR_XIR_TYPED_PLACE_BORROW_ROOT,XR_XIR_TYPED_PLACE_TEMPORARY,XR_XIR_TYPED_PLACE_MEMBER,XR_XIR_TYPED_PLACE_CONSTRUCTOR,
    XR_XIR_TYPED_PLACE_ROUTE,XR_XIR_TYPED_PLACE_FIELD,XR_XIR_TYPED_PLACE_INDEX,XR_XIR_TYPED_PLACE_INDEX_READ,XR_XIR_TYPED_PLACE_INDEX_WRITE,XR_XIR_TYPED_PLACE_SHAPE,XR_XIR_TYPED_PLACE_ARRAY_SHAPE,XR_XIR_TYPED_PLACE_HINT_SHAPE,XR_XIR_TYPED_PLACE_FIELD_BASE,XR_XIR_TYPED_PLACE_REF_LEAF,
    XR_XIR_TYPED_PLACE_SELECT,XR_XIR_TYPED_PLACE_RESOLVED_FIELD,XR_XIR_TYPED_PLACE_READ,XR_XIR_TYPED_PLACE_WRITE,XR_XIR_TYPED_PLACE_REFERENCE
} XrXirTypedPlaceKind;
typedef struct XrXirTypedPlaceInput {
    const XrXirTypes *types;
    XrXirTypedBodyOrigin origin;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyBinding root;
    XrXirTypedBodyPlace parent;
    XrXirTypedPlaceKind kind;
    XrXirType type,key,value;
    uint32_t field,access,selector,base,value_id;
    bool reference,narrowed,projected;
    const char *failure;
} XrXirTypedPlaceInput;
typedef struct XrXirTypedPlaceAction {
    XrXirTypedBodyPlace place;
    XrXirTypedBodyUse use;
    XrXirType type,key,declared;
    XrXirOp operation;
    uint32_t field,location;
    int64_t immediate;
    bool object_root;
} XrXirTypedPlaceAction;
typedef enum XrXirTypedCallFamily {
    XR_XIR_TYPED_CALL_FUNCTION,XR_XIR_TYPED_CALL_REQUIREMENT,XR_XIR_TYPED_CALL_CONSTRUCTOR,
    XR_XIR_TYPED_CALL_INDIRECT,XR_XIR_TYPED_CALL_NATIVE,XR_XIR_TYPED_CALL_VARIADIC_READ,XR_XIR_TYPED_CALL_NATIVE_CALLBACK
} XrXirTypedCallFamily;
typedef struct XrXirTypedNativeCallbackShape {
    XrXirType parameters[2],result,error;
    XrParamMode modes[2];
    uint32_t minimum,maximum;
    bool has_result;
} XrXirTypedNativeCallbackShape;
typedef struct XrXirTypedSignatureInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedCallFamily family;
    uint32_t function,count,receiver_count,parameter_offset,interface_declaration,interface_member,callee_value;
    XrXirType callable,receiver_type;
    const XrXirType *native_parameters;
    XrXirType collection_type,accumulator,callback_error;
    const struct XrNativeMemberDeclaration *native_member;
    uint32_t native_owner;
    uint32_t collection_value;
    XrXirTypedBodyBinding declaration_binding;
} XrXirTypedSignatureInput;
typedef enum XrXirTypedCallBindingFailure {
    XR_XIR_TYPED_CALL_BIND_OK, XR_XIR_TYPED_CALL_BIND_INDIRECT, XR_XIR_TYPED_CALL_BIND_UNKNOWN,
    XR_XIR_TYPED_CALL_BIND_DUPLICATE, XR_XIR_TYPED_CALL_BIND_POSITIONAL_AFTER_NAMED,
    XR_XIR_TYPED_CALL_BIND_NAMED_REST, XR_XIR_TYPED_CALL_BIND_NAMED_SPREAD,
    XR_XIR_TYPED_CALL_BIND_TOO_MANY, XR_XIR_TYPED_CALL_BIND_MISSING
} XrXirTypedCallBindingFailure;
typedef struct XrXirTypedCallBindingError {
    XrXirTypedCallBindingFailure kind;
    uint32_t argument, formal, previous_argument;
} XrXirTypedCallBindingError;
/* Immutable views after seal, owned by the signature until the body closes. */
typedef struct XrXirTypedCallBinding {
    const uint32_t *argument_formals, *formal_arguments;
    uint32_t argument_count, parameter_count;
} XrXirTypedCallBinding;
XR_FUNC XrXirStatus xr_xir_typed_body_call_bind_open(XrXirTypedBody *, XrXirTypedBodySignature,
    XrCompileRequestControl *, XrXirTypedCallBindingError *);
XR_FUNC XrXirStatus xr_xir_typed_body_call_bind_argument(XrXirTypedBody *, XrXirTypedBodySignature,
    const char *, uint32_t, uint32_t, bool, XrCompileRequestControl *, uint32_t *, XrXirTypedCallBindingError *);
XR_FUNC XrXirStatus xr_xir_typed_body_call_bind_seal(XrXirTypedBody *, XrXirTypedBodySignature,
    XrCompileRequestControl *, XrXirTypedCallBinding *, XrXirTypedCallBindingError *);
XR_FUNC bool xr_xir_typed_body_call_binding(const XrXirTypedBody *, XrXirTypedBodySignature, XrXirTypedCallBinding *);
XR_FUNC bool xr_xir_typed_body_call_default_owner(const XrXirTypedBody *, XrXirTypedBodySignature, uint32_t *);
XR_FUNC XrXirStatus xr_xir_typed_body_array_accumulator(XrXirTypedBody *, XrXirTypedBodySignature,
    XrXirType, XrCompileRequestControl *);

typedef enum XrXirTypedCallUseKind {XR_XIR_TYPED_CALL_PLAN,XR_XIR_TYPED_CALL_ACCESS,XR_XIR_TYPED_CALL_VALUE,XR_XIR_TYPED_CALL_EXACT,XR_XIR_TYPED_CALL_FINAL,XR_XIR_TYPED_CALL_SPREAD} XrXirTypedCallUseKind;
typedef struct XrXirTypedCallUseInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirTypedCallUseKind kind;
    uint32_t formal,argument,spread_field,default_function;
    uint32_t default_value,default_call;
    XrXirOp default_conversion;
    XrXirType type,expected;
    const XrXirType *substitution;
    uint32_t substitution_count;
    uint32_t value;
    bool spread,defaulted,check_type;
    XrCallArgAccess access;
    const char *failure;
    const char **reason; /* Synchronous diagnostic output; never retained. */
} XrXirTypedCallUseInput;
XR_FUNC XrXirStatus xr_xir_typed_body_signature(XrXirTypedBody *,const XrXirTypedSignatureInput *,
    XrCompileRequestControl *,XrXirTypedBodySignature *,const char **);
typedef struct XrXirTypedScopeArgument {XrXirType type;uint32_t value;} XrXirTypedScopeArgument;
/* One real implicit group operand; this descriptive use grants no scope authority. */
XR_FUNC XrXirStatus xr_xir_typed_body_call_scope(XrXirTypedBody *,XrXirTypedBodySignature,XrXirTypedScopeArgument,XrCompileRequestControl *);
/* Bind an already checked declaration call to its real captured method value. */
XR_FUNC XrXirStatus xr_xir_typed_body_call_method(XrXirTypedBody *,XrXirTypedBodySignature,
    XrXirType,uint32_t,XrCompileRequestControl *);
/* Display-only provenance from actual FINAL uses; no parameter names are matched. */
XR_FUNC XrXirStatus xr_xir_typed_body_call_argument_formals(const XrXirTypedBody *,XrXirTypedBodySignature,
    XrCompileRequestControl *,uint32_t *,uint32_t);
XR_FUNC XrXirStatus xr_xir_typed_body_call_finish(XrXirTypedBody *,XrXirTypedBodySignature,
    const XrXirInstruction *,XrCompileRequestControl *,XrXirTypedBodyUse *,XrXirTypedBodyAction *);
/* Match the public parser operands to its checked scanner or generated reader. */
XR_FUNC XrXirStatus xr_xir_typed_body_json_record_arguments(XrXirTypedBody *, XrXirTypedBodySignature,
    XrXirTypedBodySignature, XrXirType, XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_xir_typed_body_json_record_collection_arguments(XrXirTypedBody *, XrXirTypedBodySignature,
    XrXirTypedBodySignature, XrXirTypedBodySignature, XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_xir_typed_body_call_argument(XrXirTypedBody *,XrXirTypedBodySignature,
    const XrXirTypedCallUseInput *,XrCompileRequestControl *,XrXirTypedBodyUse *,XrXirTypedBodyAction *);
XR_FUNC XrXirStatus xr_xir_typed_body_callback_context(const XrXirTypedBody *,XrXirTypedBodySignature,XrXirType,uint32_t,XrXirTypedNativeCallbackShape *);
typedef struct XrXirTypedBodyProjection {
    uint32_t function,instruction,block,argument;
    uint32_t value,source_value,formal,source_operands[2];
    XrXirType type;
    XrXirOp operation;
    int64_t immediate;
    XrXirOp operand_operation;
    int64_t operand_immediate;
    XrXirType operand_type;
    XrXirInstruction call;
    bool has_call;
    const uint32_t *source_arguments;
    /* Real region value relocation, borrowed only while projecting a use. */
    const uint32_t *source_value_map;
    uint32_t source_value_count;
    uint32_t source_argument_count,default_owner,default_parameter;
    uint32_t default_value,default_call;
    XrXirOp default_conversion;
    const XrXirType *default_type_arguments;
    uint32_t default_type_argument_count;
    bool has_default;
    bool has_instruction,has_value;
    const XrXirDeclarations *collection_declarations;
} XrXirTypedBodyProjection;
/* The actual pool descriptor belongs to the same construction owner and may
 * grow. End closes every read before that owner replaces or retires the pool.
 * No request, AST, caller revision number or callback is stored in this owner. */
XR_FUNC XrXirStatus xr_xir_typed_body_new(XrCompileResources *,const XrXirTypes *,XrXirTypedBody **);
XR_FUNC XrXirStatus xr_xir_typed_body_declarations(XrXirTypedBody *,const XrXirTypedBodyDeclarations *);
XR_FUNC XrXirStatus xr_xir_typed_body_place(XrXirTypedBody *,const XrXirTypedPlaceInput *,
    XrCompileRequestControl *,XrXirTypedPlaceAction *,const char **);
XR_FUNC void xr_xir_typed_body_free(XrXirTypedBody *);
XR_FUNC XrXirStatus xr_xir_typed_body_return(XrXirTypedBody *,XrXirTypedBodyOrigin,uint32_t,
    XrCompileRequestControl *,XrXirTypedBodyUse *,XrXirTypedBodyAction *);
XR_FUNC XrXirStatus xr_xir_typed_body_emit(XrXirTypedBody *,XrXirTypedBodyUse,XrXirType,uint32_t);
XR_FUNC XrXirStatus xr_xir_typed_body_finish(XrXirTypedBody *,XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_xir_typed_body_retire(XrXirTypedBody *,XrXirTypedBodyUse);
XR_FUNC void xr_xir_typed_body_end(XrXirTypedBody *);
XR_FUNC bool xr_xir_typed_body_live(const XrXirTypedBody *);
XR_FUNC XrXirStatus xr_xir_typed_body_scope(XrXirTypedBody *,XrXirTypedBodyScope,
    XrXirTypedBodyOrigin,XrCompileRequestControl *,XrXirTypedBodyScope *);
/* The scope that another one stands in, or one without an owner, and the
 * source text that opened it. */
XR_FUNC bool xr_xir_typed_body_scope_origin(const XrXirTypedBody *, uint32_t scope, XrXirTypedBodyScope *parent, XrXirTypedBodyOrigin *);
/* The scope of the binding that this use gives its first value. It has no
 * owner when the use declares nothing, or nothing in a function. */
XR_FUNC bool xr_xir_typed_body_declared_scope(const XrXirTypedBody *, XrXirTypedBodyUse, XrXirTypedBodyScope *);
/* A declaration is received once; later uses retrieve its owned facts rather
 * than supplying fresh mutability, storage or parameter-mode assertions. */
XR_FUNC XrXirStatus xr_xir_typed_body_binding_find(const XrXirTypedBody *,XrXirTypedBindingKey,
    XrCompileRequestControl *,XrXirTypedBodyBinding *,bool *);
typedef struct XrXirTypedFunctionReferenceInput {
    const XrXirTypes *types;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirType callable;
    uint32_t function,value;
} XrXirTypedFunctionReferenceInput;
XR_FUNC XrXirStatus xr_xir_typed_body_function_reference(XrXirTypedBody *,const XrXirTypedFunctionReferenceInput *,
    XrCompileRequestControl *,XrXirTypedBodyUse *);
/* Declaration eligibility belongs to the initialized binding and its actual
 * FUNCTION_REF projection. Captures inherit only through a verified capture use. */
XR_FUNC XrXirStatus xr_xir_typed_body_binding_function(XrXirTypedBody *,XrXirTypedBodyBinding,
    XrXirTypedBodyUse,uint32_t,XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_xir_typed_body_binding_capture_function(XrXirTypedBody *,XrXirTypedBodyBinding,
    XrXirTypedBodyBinding,XrXirTypedBodyUse,XrCompileRequestControl *);
XR_FUNC bool xr_xir_typed_body_binding_function_info(const XrXirTypedBody *,XrXirTypedBodyBinding,
    uint32_t *,uint32_t *);
XR_FUNC bool xr_xir_typed_body_binding_info(const XrXirTypedBody *,XrXirTypedBodyBinding,XrXirTypedBindingInput *);
XR_FUNC XrXirStatus xr_xir_typed_body_binding_instance(XrXirTypedBody *,XrXirTypedBodyBinding,
    XrXirTypedBodyScope,XrCompileRequestControl *,XrXirTypedBodyBinding *);
XR_FUNC XrXirStatus xr_xir_typed_body_binding_declare(XrXirTypedBody *,const XrXirTypedBindingInput *,
    XrCompileRequestControl *,XrXirTypedBodyBinding *,const char **);
XR_FUNC XrXirStatus xr_xir_typed_body_binding_use(XrXirTypedBody *,XrXirTypedBodyBinding,
    const XrXirTypedBindingUseInput *,XrCompileRequestControl *,XrXirTypedBindingAction *,const char **);
/* Input borrows are synchronous. A successful use owns its origin and action;
 * failed checks and interrupted growth preserve the output and prior uses. */
XR_FUNC XrXirStatus xr_xir_typed_body_check(XrXirTypedBody *,const XrXirTypes *,
    const XrXirTypedBodyInput *,XrCompileRequestControl *,XrXirTypedBodyUse *,const char **);
/* Only a real handle from this owner can supply the emitter's typed action. */
XR_FUNC XrXirStatus xr_xir_typed_body_consume(XrXirTypedBody *,XrXirTypedBodyUse,XrXirTypedBodyAction *);
XR_FUNC XrXirStatus xr_xir_typed_body_project(XrXirTypedBody *,XrXirTypedBodyUse,const XrXirTypedBodyProjection *,XrCompileRequestControl *,const char **);
XR_FUNC uint32_t xr_xir_typed_body_use_count(const XrXirTypedBody *);
XR_FUNC bool xr_xir_typed_body_origin(const XrXirTypedBody *,uint32_t,XrXirTypedBodyOrigin *);
#endif // XXIR_TYPED_BODY_H
