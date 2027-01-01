/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_declarations.h - Module identities, literal bytes and instance slot types
 *
 * KEY CONCEPT:
 *   Compiler stages and sealed programs share one declaration schema.
 */
#ifndef XTY_DECLARATIONS_H
#define XTY_DECLARATIONS_H
#include "xty_interface.h"

typedef enum XrXirConstantKeyKind { XR_XIR_KEY_DYNAMIC,XR_XIR_KEY_SCALAR,XR_XIR_KEY_STRING,XR_XIR_KEY_ENUM } XrXirConstantKeyKind;
/* Eligibility comes from checked syntax, independently of optimizer folding.
 * A receiving declaration owner copies the complete String span. */
typedef struct XrXirConstantKey {
    XrXirConstantKeyKind kind;
    uint64_t bits;
    XrXirLiteral string;
} XrXirConstantKey;
typedef enum XrXirModuleStorage {
    XR_XIR_MODULE_FRESH_STORAGE,
    XR_XIR_MODULE_BIRTH_STORAGE
} XrXirModuleStorage;
typedef struct XrXirSourceModule {
    const char *name;
    uint32_t name_length;
    const uint32_t *dependencies;
    uint32_t dependency_count;
    uint32_t initializer;
    /* Zero owns a lexical scope; otherwise one plus its canonical module.
     * Storage and initialization retain this module's independent identity. */
    uint32_t lexical_scope;
    /* Birth storage cannot initialize in a fresh Instance. Actual receiving
     * must bind its published module and every slot before execution. This
     * requirement is independent of lexical visibility and Sendable. */
    uint32_t storage;
} XrXirSourceModule;
typedef enum XrXirMemberAccess {
    XR_XIR_MEMBER_PUBLIC, XR_XIR_MEMBER_PRIVATE, XR_XIR_MEMBER_PROTECTED
} XrXirMemberAccess;
typedef enum XrXirMethodKind {
    XR_XIR_NON_MEMBER, XR_XIR_READ_METHOD, XR_XIR_STATIC_METHOD,
    XR_XIR_CONSTRUCTOR, XR_XIR_MEMBER_HELPER, XR_XIR_MATERIALIZER,
    XR_XIR_CONSTRUCTOR_FIELDS
} XrXirMethodKind;
typedef enum XrXirTestRole {
    XR_XIR_TEST_ROLE_NONE, XR_XIR_TEST_ROLE_TEST, XR_XIR_TEST_ROLE_SKIP,
    XR_XIR_TEST_ROLE_BEFORE_ALL, XR_XIR_TEST_ROLE_AFTER_ALL,
    XR_XIR_TEST_ROLE_BEFORE_EACH, XR_XIR_TEST_ROLE_AFTER_EACH
} XrXirTestRole;
typedef struct XrXirImplementationBinding {
    XrXirInterfaceApplication requirement;
    uint32_t member, function;
} XrXirImplementationBinding;
typedef struct XrXirImplementation {
    uint32_t nominal_declaration;
    /* Not named after the interface: the Windows headers define that word as a macro. */
    XrXirInterfaceApplication application;
    const XrXirImplementationBinding *bindings;
    uint32_t binding_count;
} XrXirImplementation;
typedef struct XrXirImplementationTable {
    const XrXirImplementation *records;
    uint32_t count;
} XrXirImplementationTable;

typedef struct XrXirFunctionIdentity {
    uint32_t module, exported, nominal_owner, member_access;
    uint32_t promises;
    uint32_t method_kind;
    uint32_t test_role, test_timeout_milliseconds;
    /* Zero is ordinary code; otherwise the canonical callable selects the body. */
    uint32_t native_callable;
    /* Lexical environments are declaration-owned physical parameter prefixes.
     * Partial application of ordinary parameters never changes these fields. */
    uint32_t capture_owner, capture_count;
    /* Expected fatal diagnostic number for a child-process test. Zero means absent. */
    uint32_t test_panic_code;
} XrXirFunctionIdentity;

/* No call of the function may wait. The effects of the program prove it. */
#define XR_XIR_FUNCTION_NO_SUSPEND 1u
#define XR_XIR_FUNCTION_GENERATOR 2u
#define XR_XIR_FUNCTION_REST 4u
#define XR_XIR_FUNCTION_OVERRIDE 8u
/* A method written `suspend fn`: a subclass can replace it by one that waits. */
#define XR_XIR_FUNCTION_SUSPENDS 16u
/* A bodyless declaration owned by the source project's native package. */
#define XR_XIR_FUNCTION_PACKAGE_C 32u
/* The caller answers for a condition the callee cannot check, so every call
 * sits in an unsafe block and the function never becomes a value. */
#define XR_XIR_FUNCTION_UNSAFE 64u
/* Every caller has to be on the main thread of the program. */
#define XR_XIR_FUNCTION_MAIN 128u
#define XR_XIR_FUNCTION_PACKAGE_C_BLOCKS 256u
/* Every caller has to stay on one thread; never together with MAIN. */
#define XR_XIR_FUNCTION_PINNED 512u
/* No call of the function may allocate memory. The effects of the program prove it. */
#define XR_XIR_FUNCTION_NO_ALLOC 1024u
#define XR_XIR_FUNCTION_THREAD_FLAGS (XR_XIR_FUNCTION_MAIN | XR_XIR_FUNCTION_PINNED)
/* The flags of a function type for the thread that a function asks for. */
static inline uint32_t xir_thread_flags(uint32_t promises) {
    return promises & XR_XIR_FUNCTION_MAIN ? XR_XIR_CALLABLE_MAIN :
        promises & XR_XIR_FUNCTION_PINNED ? XR_XIR_CALLABLE_PINNED : 0u;
}
#define XR_XIR_FUNCTION_PACKAGE_C_FLAGS (XR_XIR_FUNCTION_PACKAGE_C | XR_XIR_FUNCTION_PACKAGE_C_BLOCKS)
typedef struct XrXirSlot {
    uint32_t module;
    XrXirType type;
    uint32_t mutable;
    /* A binding of the script, which the end of its body releases. What still
     * runs then keeps what it uses. Any other one stays with its module. */
    uint32_t scoped;
} XrXirSlot;

/* Literal provenance is typed metadata, independent of executable operands.
 * Kind zero is an explicit key/value pair; kind one is a Map spread. */
typedef struct XrXirMapLiteralOrigin { uint32_t kind,line,column; } XrXirMapLiteralOrigin;
typedef struct XrXirMapLiteral {
    XrXirLiteral file;
    const XrXirMapLiteralOrigin *items;
    uint32_t count,module;
} XrXirMapLiteral;
typedef enum XrXirParameterNameOwner {
    XR_XIR_PARAMETER_FUNCTION, XR_XIR_PARAMETER_REQUIREMENT
} XrXirParameterNameOwner;

/* Declaration names are API metadata, independently of callable type identity.
 * The public tail excludes physical receivers and lexical capture prefixes.
 * An empty name denotes a destructuring parameter without a callable label. */
typedef struct XrXirParameterNames {
    uint32_t kind, owner, member, parameter_offset;
    const XrXirLiteral *names;
    uint32_t count;
} XrXirParameterNames;

/* A candidate binds real nominal and method IDs. Receiving verification reads
 * the current function owner again; this row stores no proof result. */
typedef struct XrXirHashableWitness {
    XrXirType nominal_type;
    uint32_t equals_function, hash_function;
} XrXirHashableWitness;

/* A call of `function` runs `implementation` when its type arguments have
 * this form. The parameters of the implementation are those of the form. The
 * form of a function with several type arguments is their tuple. The row of a
 * function for itself has no form. It says that the declared body is only for
 * the types that no other row fits, and that a program can add such rows. */
typedef struct XrXirTypeSelection {
    uint32_t function, implementation;
    XrXirType form;
} XrXirTypeSelection;

/* The binding and selector are exact literal ordinals. A nonzero upstream
 * points one past an earlier export row in the same type family. Imports
 * grant access only to the named declaration, never to its entire owner. */
typedef enum XrXirBindingRole {
    XR_XIR_TYPE_FORWARD, XR_XIR_TYPE_SELECT, XR_XIR_TYPE_QUALIFY
} XrXirBindingRole;
typedef enum XrXirBindingFamily {
    XR_XIR_BIND_NOMINAL, XR_XIR_BIND_INTERFACE, XR_XIR_BIND_FAMILIES
} XrXirBindingFamily;
typedef struct XrXirTypeBinding {
    uint32_t module, from, owner, declaration;
    uint32_t role, name, selector, upstream;
} XrXirTypeBinding;
typedef struct XrXirTypeBindings {
    const XrXirTypeBinding *rows;
    uint32_t count;
} XrXirTypeBindings;

typedef struct XrXirDeclarations {
    const XrXirSourceModule *modules;
    uint32_t module_count;
    const XrXirFunctionIdentity *functions;
    const XrXirSlot *slots;
    uint32_t slot_count;
    const XrXirLiteral *literals;
    uint32_t literal_count;
    uint32_t root_module, entry_function;
    const XrXirImplementationTable *implementations;
    const XrXirMapLiteral *map_literals;
    uint32_t map_literal_count;
    const XrXirParameterNames *parameter_names;
    uint32_t parameter_name_count;
    const XrXirHashableWitness *hashable_witnesses;
    uint32_t hashable_witness_count;
    XrXirTypeBindings type_bindings[XR_XIR_BIND_FAMILIES];
    /* The rows of one function stand together; the first that fits counts. */
    const XrXirTypeSelection *type_selections;
    uint32_t type_selection_count;
} XrXirDeclarations;

/* The caller proves both rows in range. A module imports itself. */
XR_FUNC bool xr_xir_module_imports(const XrXirDeclarations *declarations, uint32_t from, uint32_t target);
XR_FUNC bool xr_xir_module_same_scope(const XrXirDeclarations *declarations, uint32_t from, uint32_t target);
XR_FUNC uint32_t xr_xir_first_type_import(const XrXirTypeBindings *table, uint32_t caller);
XR_FUNC bool xr_xir_imports_type(const XrXirDeclarations *scope,uint32_t caller,
    uint32_t owner,XrXirBindingFamily family,uint32_t declaration);
/* Receiver and method owner are one-based class identities. */
XR_FUNC bool xr_xir_imports_inherited_method(const XrXirDeclarations *scope, const XrXirNominalTable *table,
    uint32_t caller, uint32_t receiver, const XrXirFunctionIdentity *method);
XR_FUNC bool xr_xir_imports_inherited_default(const XrXirDeclarations *scope, const XrXirNominalTable *table,
    uint32_t caller, const XrXirFunctionIdentity *method);

/* The runtime ends this test at its deadline wherever the test has got to. */
static inline bool xr_xir_function_timed_test(const XrXirDeclarations *declarations, uint32_t function) {
    return declarations && declarations->functions && declarations->functions[function].test_timeout_milliseconds;
}

/* The receiving validator proves strict ordering before any lookup. */
static inline const XrXirParameterNames *xr_xir_parameter_names_find(
    const XrXirDeclarations *d, uint32_t kind, uint32_t owner, uint32_t member) {
    if (!d) return NULL;
    uint32_t low=0,high=d->parameter_name_count;
    while (low<high) {
        uint32_t mid=low+(high-low)/2;
        const XrXirParameterNames *row=&d->parameter_names[mid];
        int order=row->kind<kind?-1:row->kind>kind?1:row->owner<owner?-1:
            row->owner>owner?1:row->member<member?-1:row->member>member?1:0;
        if (!order) return row;
        if (order<0) low=mid+1; else high=mid;
    }
    return NULL;
}
#endif // XTY_DECLARATIONS_H
