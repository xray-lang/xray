/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_body.h - Typed binding, place and call uses on one live type owner
 */
#ifndef XHIR_BODY_H
#define XHIR_BODY_H
#include "../xir/xxir.h"
#include "../base/xcompile_request.h"
#include "../shared/xr_param_mode.h"
#include "xhir_collection.h"
#include "xhir_items.h"

typedef struct XrHirBody XrHirBody;
typedef struct XrHirBodyUse {const XrHirBody *owner;uint32_t index;} XrHirBodyUse;
typedef struct XrHirBodyBinding {const XrHirBody *owner;uint32_t index;} XrHirBodyBinding;
typedef struct XrHirBodySignature {const XrHirBody *owner;uint32_t index;} XrHirBodySignature;
typedef struct XrHirBodyPlace {const XrHirBody *owner;uint32_t index;} XrHirBodyPlace;
typedef struct XrHirBodyScope {const XrHirBody *owner;uint32_t index;} XrHirBodyScope;
typedef struct XrHirBodyOrigin {
    uint32_t function,module,node,binding;
    int line,column,end_line,end_column;
} XrHirBodyOrigin;

typedef struct XrHirCollectionValue {XrXirType type;uint32_t value;} XrHirCollectionValue;
typedef struct XrHirCollectionConstructInput {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    XrHirCollectionInput literal;
    const XrHirCollectionValue *values;
    uint32_t count,ordinal;
    XrXirType result;
    const XrXirMapLiteral *provenance;
} XrHirCollectionConstructInput;
/* Receives actual operands and provenance into the body owner. Projection
 * authenticates the emitted instruction against this immutable snapshot.
 * Array spread recipes use a typed empty seed and ordinary loop operations. */
XR_FUNC XrXirStatus xr_hir_body_collection_construct(XrHirBody *,const XrHirCollectionConstructInput *,
    XrCompileRequestControl *,XrHirBodyUse *,XrHirCollectionError *);
typedef enum XrHirBodyRule {XR_HIR_BODY_IDENTITY,XR_HIR_BODY_EQUAL,XR_HIR_BODY_PROJECTION} XrHirBodyRule;
typedef enum XrHirBodyStorage {
    XR_HIR_BODY_TEMPORARY,XR_HIR_BODY_LOCAL,XR_HIR_BODY_SLOT,XR_HIR_BODY_UNIT_LOCAL,
    XR_HIR_BODY_UNIT_SLOT
} XrHirBodyStorage;
typedef struct XrHirBodyInput {
    XrHirBodyOrigin origin,definition;
    XrHirBodyRule rule;
    XrXirType source,target,key;
    uint32_t formal,receiver_count;
    const char *failure; /* Static diagnostic spelling; never retained. */
} XrHirBodyInput;
typedef struct XrHirBodyAction {
    XrXirType source,target,key;
    XrXirOp operation;
    uint32_t formal,argument,receiver_count,argument_count,field;
    bool reference,consuming;
} XrHirBodyAction;
typedef struct XrHirBindingKey {uint32_t module,declaration,node,parent_declaration,function,storage;} XrHirBindingKey;
typedef struct XrHirBindingInput {
    const XrXirTypes *types;
    XrHirBindingKey key;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    const char *name;
    size_t name_length;
    XrXirType logical,physical;
    XrXirType annotation;
    XrHirBodyStorage storage;
    XrParamMode mode;
    uint32_t parameter,location,reader,writer;
    bool rebindable,construction,direct_borrowed,has_annotation,is_parameter,history;
} XrHirBindingInput;
typedef enum XrHirBindingUseKind {
    XR_HIR_BINDING_READ,XR_HIR_BINDING_ASSIGN,XR_HIR_BINDING_WRITE,XR_HIR_BINDING_CELL,
    XR_HIR_BINDING_REFERENCE,XR_HIR_BINDING_INITIALIZE,XR_HIR_BINDING_PARAMETER,XR_HIR_BINDING_CAPTURE,XR_HIR_BINDING_COMPOUND,XR_HIR_BINDING_INCREMENT,XR_HIR_BINDING_PUBLISH,XR_HIR_BINDING_TAKE,
    XR_HIR_BINDING_INITIALIZE_TAKE,XR_HIR_BINDING_WRITE_TAKE
} XrHirBindingUseKind;
typedef struct XrHirBindingUseInput {
    const XrXirTypes *types;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    XrHirBindingUseKind kind;
    XrXirType value,root_type;
    uint32_t value_id;
    bool projected;
    const char *type_failure;
} XrHirBindingUseInput;
typedef enum XrHirBindingRoute {
    XR_HIR_BINDING_DIRECT,XR_HIR_BINDING_UNIT,XR_HIR_BINDING_LOCAL_CELL,
    XR_HIR_BINDING_SLOT_VALUE,XR_HIR_BINDING_SLOT_CELL
} XrHirBindingRoute;
typedef struct XrHirBindingAction {
    XrHirBodyUse use;
    XrHirBodyBinding binding;
    XrHirBindingRoute route;
    XrXirType logical,physical;
    XrXirOp operation;
    uint32_t location,accessor;
    bool history;
} XrHirBindingAction;
/* These views are the real surrounding construction's descriptors. They are
 * synchronous borrows and close with the type view; no numeric revision grants
 * declaration authority. Owned scopes and signatures snapshot received facts. */
struct XrHirSignatureInput;
typedef struct XrHirCallDeclarationNames {
    const XrXirLiteral *parameters;
    uint32_t count;
} XrHirCallDeclarationNames;
/* The declaration owner resolves a verified signature identity, never a call's
 * supplied labels. Returned bytes are borrowed only during the receive. */
typedef XrXirStatus (*XrHirCallNamesFn)(void *, const struct XrHirSignatureInput *,
                                     XrHirCallDeclarationNames *);

typedef struct XrHirBodyDeclarations {
    XrXirFunction *const *functions;
    XrXirFunctionIdentity *const *identities;
    const uint32_t *function_count,*module_count;
    const XrXirDefaultTable *defaults;
    const XrXirInterfaceTable *interfaces;
    XrXirSlot *const *slots;
    const uint32_t *slot_count;
    XrHirCallNamesFn call_names;
    void *call_names_data;
    XrHirItems *const *items;
} XrHirBodyDeclarations;
typedef enum XrHirPlaceKind {
    XR_HIR_PLACE_ROOT,XR_HIR_PLACE_BORROW_ROOT,XR_HIR_PLACE_TEMPORARY,XR_HIR_PLACE_MEMBER,XR_HIR_PLACE_CONSTRUCTOR,
    XR_HIR_PLACE_ROUTE,XR_HIR_PLACE_FIELD,XR_HIR_PLACE_INDEX,XR_HIR_PLACE_INDEX_READ,XR_HIR_PLACE_INDEX_WRITE,XR_HIR_PLACE_SHAPE,XR_HIR_PLACE_ARRAY_SHAPE,XR_HIR_PLACE_HINT_SHAPE,XR_HIR_PLACE_FIELD_BASE,XR_HIR_PLACE_REF_LEAF,
    XR_HIR_PLACE_SELECT,XR_HIR_PLACE_RESOLVED_FIELD,XR_HIR_PLACE_READ,XR_HIR_PLACE_WRITE,XR_HIR_PLACE_REFERENCE
} XrHirPlaceKind;
typedef struct XrHirPlaceInput {
    const XrXirTypes *types;
    XrHirBodyOrigin origin;
    XrHirBodyScope scope;
    XrHirBodyBinding root;
    XrHirBodyPlace parent;
    XrHirPlaceKind kind;
    XrXirType type,key,value;
    uint32_t field,access,selector,base,value_id;
    bool reference,narrowed,projected;
    const char *failure;
} XrHirPlaceInput;
typedef struct XrHirPlaceAction {
    XrHirBodyPlace place;
    XrHirBodyUse use;
    XrXirType type,key,declared;
    XrXirOp operation;
    uint32_t field,location;
    int64_t immediate;
    bool object_root;
} XrHirPlaceAction;
typedef enum XrHirCallFamily {
    XR_HIR_CALL_FUNCTION,XR_HIR_CALL_REQUIREMENT,XR_HIR_CALL_CONSTRUCTOR,
    XR_HIR_CALL_INDIRECT,XR_HIR_CALL_NATIVE,XR_HIR_CALL_VARIADIC_READ,XR_HIR_CALL_NATIVE_CALLBACK
} XrHirCallFamily;
typedef struct XrHirNativeCallbackShape {
    XrXirType parameters[2],result,error;
    XrParamMode modes[2];
    uint32_t minimum,maximum;
    bool has_result;
} XrHirNativeCallbackShape;
typedef struct XrHirSignatureInput {
    const XrXirTypes *types;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    XrHirCallFamily family;
    uint32_t function,count,receiver_count,parameter_offset,interface_declaration,interface_member,callee_value;
    XrXirType callable,receiver_type;
    const XrXirType *native_parameters;
    XrXirType collection_type,accumulator,callback_error;
    const struct XrNativeMemberDeclaration *native_member;
    uint32_t native_owner;
    uint32_t collection_value;
    XrHirBodyBinding declaration_binding;
} XrHirSignatureInput;
typedef enum XrHirCallBindingFailure {
    XR_HIR_CALL_BIND_OK, XR_HIR_CALL_BIND_INDIRECT, XR_HIR_CALL_BIND_UNKNOWN,
    XR_HIR_CALL_BIND_DUPLICATE, XR_HIR_CALL_BIND_POSITIONAL_AFTER_NAMED,
    XR_HIR_CALL_BIND_NAMED_REST, XR_HIR_CALL_BIND_NAMED_SPREAD,
    XR_HIR_CALL_BIND_TOO_MANY, XR_HIR_CALL_BIND_MISSING
} XrHirCallBindingFailure;
typedef struct XrHirCallBindingError {
    XrHirCallBindingFailure kind;
    uint32_t argument, formal, previous_argument;
} XrHirCallBindingError;
/* Immutable views after seal, owned by the signature until the body closes. */
typedef struct XrHirCallBinding {
    const uint32_t *argument_formals, *formal_arguments;
    uint32_t argument_count, parameter_count;
} XrHirCallBinding;
XR_FUNC XrXirStatus xr_hir_body_call_bind_open(XrHirBody *, XrHirBodySignature,
    XrCompileRequestControl *, XrHirCallBindingError *);
XR_FUNC XrXirStatus xr_hir_body_call_bind_argument(XrHirBody *, XrHirBodySignature,
    const char *, uint32_t, uint32_t, bool, XrCompileRequestControl *, uint32_t *, XrHirCallBindingError *);
XR_FUNC XrXirStatus xr_hir_body_call_bind_seal(XrHirBody *, XrHirBodySignature,
    XrCompileRequestControl *, XrHirCallBinding *, XrHirCallBindingError *);
XR_FUNC bool xr_hir_body_call_binding(const XrHirBody *, XrHirBodySignature, XrHirCallBinding *);
XR_FUNC bool xr_hir_body_call_default_owner(const XrHirBody *, XrHirBodySignature, uint32_t *);
XR_FUNC XrXirStatus xr_hir_body_array_accumulator(XrHirBody *, XrHirBodySignature,
    XrXirType, XrCompileRequestControl *);

typedef enum XrHirCallUseKind {XR_HIR_CALL_PLAN,XR_HIR_CALL_ACCESS,XR_HIR_CALL_VALUE,XR_HIR_CALL_EXACT,XR_HIR_CALL_FINAL,XR_HIR_CALL_SPREAD} XrHirCallUseKind;
typedef struct XrHirCallUseInput {
    const XrXirTypes *types;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    XrHirCallUseKind kind;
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
} XrHirCallUseInput;
XR_FUNC XrXirStatus xr_hir_body_signature(XrHirBody *,const XrHirSignatureInput *,
    XrCompileRequestControl *,XrHirBodySignature *,const char **);
typedef struct XrHirScopeArgument {XrXirType type;uint32_t value;} XrHirScopeArgument;
/* One real implicit group operand; this descriptive use grants no scope authority. */
XR_FUNC XrXirStatus xr_hir_body_call_scope(XrHirBody *,XrHirBodySignature,XrHirScopeArgument,XrCompileRequestControl *);
/* Bind an already checked declaration call to its real captured method value. */
XR_FUNC XrXirStatus xr_hir_body_call_method(XrHirBody *,XrHirBodySignature,
    XrXirType,uint32_t,XrCompileRequestControl *);
/* Display-only provenance from actual FINAL uses; no parameter names are matched. */
XR_FUNC XrXirStatus xr_hir_body_call_argument_formals(const XrHirBody *,XrHirBodySignature,
    XrCompileRequestControl *,uint32_t *,uint32_t);
XR_FUNC XrXirStatus xr_hir_body_call_finish(XrHirBody *,XrHirBodySignature,
    const XrXirInstruction *,XrCompileRequestControl *,XrHirBodyUse *,XrHirBodyAction *);
/* Match the public parser operands to its checked scanner or generated reader. */
XR_FUNC XrXirStatus xr_hir_body_json_record_arguments(XrHirBody *, XrHirBodySignature,
    XrHirBodySignature, XrXirType, XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_hir_body_json_record_collection_arguments(XrHirBody *, XrHirBodySignature,
    XrHirBodySignature, XrHirBodySignature, XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_hir_body_call_argument(XrHirBody *,XrHirBodySignature,
    const XrHirCallUseInput *,XrCompileRequestControl *,XrHirBodyUse *,XrHirBodyAction *);
XR_FUNC XrXirStatus xr_hir_body_callback_context(const XrHirBody *,XrHirBodySignature,XrXirType,uint32_t,XrHirNativeCallbackShape *);
typedef struct XrHirBodyProjection {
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
} XrHirBodyProjection;
/* The actual pool descriptor belongs to the same construction owner and may
 * grow. End closes every read before that owner replaces or retires the pool.
 * No request, AST, caller revision number or callback is stored in this owner. */
XR_FUNC XrXirStatus xr_hir_body_new(XrCompileResources *,const XrXirTypes *,XrHirBody **);
XR_FUNC XrXirStatus xr_hir_body_declarations(XrHirBody *,const XrHirBodyDeclarations *);
XR_FUNC XrXirStatus xr_hir_body_place(XrHirBody *,const XrHirPlaceInput *,
    XrCompileRequestControl *,XrHirPlaceAction *,const char **);
XR_FUNC void xr_hir_body_free(XrHirBody *);
XR_FUNC XrXirStatus xr_hir_body_return(XrHirBody *,XrHirBodyOrigin,uint32_t,
    XrCompileRequestControl *,XrHirBodyUse *,XrHirBodyAction *);
XR_FUNC XrXirStatus xr_hir_body_emit(XrHirBody *,XrHirBodyUse,XrXirType,uint32_t);
XR_FUNC XrXirStatus xr_hir_body_finish(XrHirBody *,XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_hir_body_retire(XrHirBody *,XrHirBodyUse);
XR_FUNC void xr_hir_body_end(XrHirBody *);
XR_FUNC bool xr_hir_body_live(const XrHirBody *);
XR_FUNC XrXirStatus xr_hir_body_scope(XrHirBody *,XrHirBodyScope,
    XrHirBodyOrigin,XrCompileRequestControl *,XrHirBodyScope *);
/* The scope that another one stands in, or one without an owner, and the
 * source text that opened it. */
XR_FUNC bool xr_hir_body_scope_origin(const XrHirBody *, uint32_t scope, XrHirBodyScope *parent, XrHirBodyOrigin *);
/* The scope of the binding that this use gives its first value. It has no
 * owner when the use declares nothing, or nothing in a function. */
XR_FUNC bool xr_hir_body_declared_scope(const XrHirBody *, XrHirBodyUse, XrHirBodyScope *);
/* A declaration is received once; later uses retrieve its owned facts rather
 * than supplying fresh mutability, storage or parameter-mode assertions. */
XR_FUNC XrXirStatus xr_hir_body_binding_find(const XrHirBody *,XrHirBindingKey,
    XrCompileRequestControl *,XrHirBodyBinding *,bool *);
typedef struct XrHirFunctionReferenceInput {
    const XrXirTypes *types;
    XrHirBodyScope scope;
    XrHirBodyOrigin origin;
    XrXirType callable;
    uint32_t function,value;
} XrHirFunctionReferenceInput;
XR_FUNC XrXirStatus xr_hir_body_function_reference(XrHirBody *,const XrHirFunctionReferenceInput *,
    XrCompileRequestControl *,XrHirBodyUse *);
/* Declaration eligibility belongs to the initialized binding and its actual
 * FUNCTION_REF projection. Captures inherit only through a verified capture use. */
XR_FUNC XrXirStatus xr_hir_body_binding_function(XrHirBody *,XrHirBodyBinding,
    XrHirBodyUse,uint32_t,XrCompileRequestControl *);
XR_FUNC XrXirStatus xr_hir_body_binding_capture_function(XrHirBody *,XrHirBodyBinding,
    XrHirBodyBinding,XrHirBodyUse,XrCompileRequestControl *);
XR_FUNC bool xr_hir_body_binding_function_info(const XrHirBody *,XrHirBodyBinding,
    uint32_t *,uint32_t *);
XR_FUNC bool xr_hir_body_binding_info(const XrHirBody *,XrHirBodyBinding,XrHirBindingInput *);
XR_FUNC XrXirStatus xr_hir_body_binding_instance(XrHirBody *,XrHirBodyBinding,
    XrHirBodyScope,XrCompileRequestControl *,XrHirBodyBinding *);
XR_FUNC XrXirStatus xr_hir_body_binding_declare(XrHirBody *,const XrHirBindingInput *,
    XrCompileRequestControl *,XrHirBodyBinding *,const char **);
XR_FUNC XrXirStatus xr_hir_body_binding_use(XrHirBody *,XrHirBodyBinding,
    const XrHirBindingUseInput *,XrCompileRequestControl *,XrHirBindingAction *,const char **);
/* Input borrows are synchronous. A successful use owns its origin and action;
 * failed checks and interrupted growth preserve the output and prior uses. */
XR_FUNC XrXirStatus xr_hir_body_check(XrHirBody *,const XrXirTypes *,
    const XrHirBodyInput *,XrCompileRequestControl *,XrHirBodyUse *,const char **);
/* Only a real handle from this owner can supply the emitter's typed action. */
XR_FUNC XrXirStatus xr_hir_body_consume(XrHirBody *,XrHirBodyUse,XrHirBodyAction *);
XR_FUNC XrXirStatus xr_hir_body_project(XrHirBody *,XrHirBodyUse,const XrHirBodyProjection *,XrCompileRequestControl *,const char **);
XR_FUNC uint32_t xr_hir_body_use_count(const XrHirBody *);
XR_FUNC bool xr_hir_body_origin(const XrHirBody *,uint32_t,XrHirBodyOrigin *);
#endif // XHIR_BODY_H
