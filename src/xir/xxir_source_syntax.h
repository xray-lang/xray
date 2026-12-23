/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_syntax.h - What the constructor reads of a program
 *
 * KEY CONCEPT:
 *   A program is a tree with resolved names. A SourceNode is one row of it, or
 *   a row the constructor made. A form says what one kind of row holds.
 */
#ifndef XXIR_SOURCE_SYNTAX_H
#define XXIR_SOURCE_SYNTAX_H
#include "../frontend/parser/xast.h"
#include "../frontend/parser/xtype_ref.h"
#include "../hir/xhir_tree.h"
typedef struct SourceContext SourceContext;
typedef struct SourceNode { XrHirNode row; } SourceNode;
typedef SourceNode SourceParameter, SourceCatchClause, SourceDestructure;
typedef struct SourceTypeRef { XrHirTypeSyntax row; } SourceTypeRef;
typedef struct SourceGenericParameter { XrHirDefinition row; } SourceGenericParameter;
typedef struct SourceSpan { int line, column, end_line, end_column; } SourceSpan;
#define SOURCE_MADE (1u << 31) /* flags of a row that no program text wrote */

typedef struct SourceThrowsClause {
    XrThrowsSyntax syntax;
    SourceTypeRef *type;
    int line, column;
} SourceThrowsClause;
typedef struct SourceImportMember {
    const char *name, *alias;
    XrNameSpan name_span, alias_span;
} SourceImportMember;
typedef struct SourceProvideBinding { SourceNode *key, *value; } SourceProvideBinding;
typedef struct SourceLiteralForm {
    size_t string_length;
    uint64_t int_bits;
    bool int_overflows_i64;
    const char *decimal_text;
    size_t decimal_length;
    union {
        double float_val;
        const char *bigint_val, *string_val;
        uint32_t rune_val;
        struct { const char *pattern, *flags; } regex;
    } raw_value;
} SourceLiteralForm;
typedef struct SourceFixedBytesLiteralForm {
    const uint8_t *payload;
    size_t payload_length;
    bool append_nul;
} SourceFixedBytesLiteralForm;
typedef struct SourceBinaryForm { SourceNode *left, *right; } SourceBinaryForm;
typedef struct SourceUnaryForm { SourceNode *operand; } SourceUnaryForm;
typedef struct SourceBlockForm { SourceNode **statements; int count; } SourceBlockForm;
typedef SourceBlockForm SourceProgramForm;
typedef struct SourceVarDeclForm {
    const char *name;
    SourceNode *initializer;
    bool is_const;
    SourceTypeRef *type_annotation;
    int attr_count;
} SourceVarDeclForm;
typedef struct SourceVariableForm { const char *name; XrNameSpan access_marker_span; } SourceVariableForm;
typedef struct SourceAssignmentForm { const char *name; SourceNode *value; } SourceAssignmentForm;
typedef struct SourceCompoundAssignmentForm {
    const char *name;
    XrNameSpan name_span;
    XrTokenType op;
    SourceNode *value, *object;
} SourceCompoundAssignmentForm;
typedef struct SourceIncDecForm { const char *name; } SourceIncDecForm;
typedef struct SourceIfStmtForm { SourceNode *condition, *then_branch, *else_branch; } SourceIfStmtForm;
typedef struct SourceWhileStmtForm { const char *label; SourceNode *condition, *body; } SourceWhileStmtForm;
typedef struct SourceForStmtForm {
    const char *label;
    SourceNode *initializer, *condition, *increment, *body;
} SourceForStmtForm;
typedef struct SourceForInStmtForm {
    const char *label, *item_name, *value_name;
    XrNameSpan keyword_span;
    bool is_keyvalue, is_tuple_head, is_typed;
    SourceTypeRef *item_type;
    SourceNode *collection, *body;
} SourceForInStmtForm;
typedef struct SourceBreakStmtForm { const char *label; } SourceBreakStmtForm;
typedef SourceBreakStmtForm SourceContinueStmtForm;
typedef struct SourceFunctionDeclForm {
    const char *name;
    SourceParameter **params;
    int param_count;
    SourceTypeRef *return_type;
    const XrHirBorrowOrigin *borrow_origins;
    int borrow_origin_count;
    SourceNode *body;
    bool is_extern, is_unsafe, is_nosuspend;
    const XrHirAttribute *native, *attributes;
    int attr_count;
    const char *extern_abi;
    uint32_t extern_flags;
    SourceGenericParameter **type_params;
    int type_param_count;
    SourceThrowsClause throws_clause;
} SourceFunctionDeclForm;
typedef struct SourceCallExprForm {
    SourceNode *callee, **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    SourceTypeRef **type_args;
    int type_arg_count;
} SourceCallExprForm;
typedef struct SourceFunctionRefForm {
    SourceNode *callee;
    SourceTypeRef **type_args;
    int type_arg_count;
} SourceFunctionRefForm;
typedef struct SourceReturnStmtForm { SourceNode **values; int value_count; } SourceReturnStmtForm;
typedef struct SourceIsExprForm { SourceNode *expr; SourceTypeRef *type; } SourceIsExprForm;
typedef struct SourceAsExprForm { SourceNode *expr; SourceTypeRef *type; bool is_safe; } SourceAsExprForm;
typedef struct SourceComptimeExprForm { SourceNode *expr; } SourceComptimeExprForm;
typedef struct SourceArrayLiteralForm {
    SourceNode **elements;
    const XrHirSpan *element_spans;
    int count;
    SourceNode *repeat_value, *repeat_count;
    bool is_repeat;
} SourceArrayLiteralForm;
typedef struct SourceTupleLiteralForm { SourceNode **elements; int count; } SourceTupleLiteralForm;
typedef struct SourceSpreadExprForm { SourceNode *expr; } SourceSpreadExprForm;
typedef struct SourceIndexGetForm { SourceNode *array, *index; } SourceIndexGetForm;
typedef struct SourceIndexSetForm { SourceNode *array, *index, *value; } SourceIndexSetForm;
typedef struct SourceSliceExprForm { SourceNode *source, *start, *end; } SourceSliceExprForm;
typedef struct SourceMemberAccessForm {
    SourceNode *object;
    const char *name;
    XrNameSpan name_span;
} SourceMemberAccessForm;
typedef struct SourceTemplateStringForm { SourceNode **parts; int part_count; } SourceTemplateStringForm;
typedef struct SourceMapLiteralForm {
    SourceNode **keys, **values;
    const XrHirSpan *entry_spans; /* key and value of each entry */
    int count;
} SourceMapLiteralForm;
typedef struct SourceClassDeclForm {
    const char *name, *super_name, *super_module;
    SourceTypeRef **interfaces;
    int interface_count;
    SourceNode **fields, **methods;
    int field_count, method_count;
    bool explicit_final, is_packed;
    uint32_t explicit_align;
    const XrHirAttribute *attributes;
    int attr_count;
    SourceGenericParameter **type_params;
    int type_param_count;
} SourceClassDeclForm;
typedef struct SourceFieldsForm { /* struct literal, variant value */
    SourceNode *type_path, **field_values;
    const char *const *field_names;
    const XrNameSpan *field_name_spans;
    int field_count;
    SourceTypeRef **type_args;
    int type_arg_count;
} SourceStructLiteralForm, SourceEnumConstructForm;
typedef struct SourceInterfaceDeclForm {
    const char *name;
    SourceTypeRef **extends;
    int extends_count;
    SourceNode **methods, **properties;
    int method_count, property_count;
    SourceGenericParameter **type_params;
    int type_param_count;
} SourceInterfaceDeclForm;
typedef struct SourceInterfacePropertyForm { SourceTypeRef *prop_type; } SourceInterfacePropertyForm;
typedef struct SourceFieldDeclForm {
    const char *name;
    SourceTypeRef *field_type;
    bool is_private, is_protected, is_static, is_final, is_const, is_flexible, is_weak;
    SourceNode *initializer;
} SourceFieldDeclForm;
typedef struct SourceMethodDeclForm {
    const char *name;
    SourceParameter **params;
    SourceTypeRef *return_type;
    SourceThrowsClause throws_clause;
    const XrHirBorrowOrigin *borrow_origins;
    SourceNode *body, **base_args;
    SourceGenericParameter **type_params;
    SourceTypeRef **conditions; /* a type parameter and its bounds */
    XrNameSpan receiver_mode_span;
    XrParamMode receiver_mode;
    OperatorType op_type;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    int param_count, borrow_origin_count, attr_count, base_arg_count, type_param_count, condition_count;
    bool is_constructor, is_override, is_static, is_private, is_protected, is_getter, is_setter;
    bool is_variadic, is_static_constructor, is_operator, is_unsafe, is_nosuspend;
} SourceMethodDeclForm;
typedef SourceMethodDeclForm SourceInterfaceMethodForm;
typedef struct SourceNewExprForm {
    const char *module_name, *class_name;
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    SourceTypeRef **type_args;
    int type_arg_count;
    bool is_type_namespace;
} SourceNewExprForm;
typedef struct SourceThisExprForm { XrNameSpan access_marker_span; } SourceThisExprForm;
typedef struct SourceSuperCallForm {
    const char *method_name;
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
} SourceSuperCallForm;
typedef struct SourceMemberSetForm {
    SourceNode *object, *value;
    const char *member;
    XrNameSpan name_span;
} SourceMemberSetForm;
typedef struct SourceEnumDeclForm {
    const char *name;
    SourceNode **members, **methods;
    int member_count, method_count, attr_count;
    SourceGenericParameter **type_params;
    int type_param_count;
    SourceTypeRef **interfaces;
    int interface_count;
} SourceEnumDeclForm;
typedef struct SourceEnumMemberForm {
    const char *name;
    const XrHirDefinition *payload; /* one row for each field */
    int payload_count;
} SourceEnumMemberForm;
typedef struct SourceTryCatchForm {
    SourceNode *try_body;
    SourceCatchClause **catch_clauses;
    int catch_count;
} SourceTryCatchForm;
typedef struct SourceTryExprForm { SourceNode *operand; XrTryMode mode; } SourceTryExprForm;
typedef struct SourceThrowStmtForm { SourceNode *expression; } SourceThrowStmtForm;
typedef struct SourceImportStmtForm {
    const char *module_name, *alias;
    const XrHirImport *row;
    int member_count;
    XrNameSpan alias_span, module_name_span, specifier_end;
} SourceImportStmtForm;
typedef struct SourceExportStmtForm {
    const char *from_path;
    const XrHirImport *row;
    int reexport_count;
    bool is_reexport_all;
} SourceExportStmtForm;
typedef struct SourceDestructureDeclForm {
    SourceDestructure *pattern;
    SourceNode *initializer;
    bool is_const;
} SourceDestructureDeclForm;
typedef struct SourceDestructureAssignForm { SourceDestructure *pattern; SourceNode *value; } SourceDestructureAssignForm;
typedef struct SourceMatchExprForm { SourceNode *expr, **arms; int arm_count; } SourceMatchExprForm;
typedef struct SourceMatchArmForm { SourceNode *pattern, *guard, *body; } SourceMatchArmForm;
typedef struct SourcePatternLiteralForm { SourceNode *value; } SourcePatternLiteralForm;
typedef struct SourceRangeForm { SourceNode *start, *end; bool inclusive_end; } SourceRangeForm;
typedef SourceRangeForm SourcePatternRangeForm;
typedef struct SourcePatternMultiForm { SourceNode **patterns; int count; } SourcePatternMultiForm;
typedef SourcePatternMultiForm SourcePatternTupleForm;
typedef struct SourcePatternAdtForm {
    SourceNode *variant, **patterns;
    const char *const *field_names;
    const XrNameSpan *field_name_spans;
    int count;
} SourcePatternAdtForm;
typedef struct SourcePatternArrayForm {
    SourceNode **patterns, *rest_binding;
    int count;
    bool has_rest;
    const char *rest_name;
} SourcePatternArrayForm;
typedef struct SourcePatternTypeForm { SourceTypeRef *type; const char *binding_name; } SourcePatternTypeForm;
typedef struct SourceTernaryForm { SourceNode *condition, *true_expr, *false_expr; } SourceTernaryForm;
typedef struct SourceOptionalChainForm {
    SourceNode *object, *index;
    const char *name;
    int chain_type; /* zero for a field */
    bool implicit_link;
} SourceOptionalChainForm;
typedef struct SourceTypeAliasForm {
    const char *name;
    SourceGenericParameter **type_params;
    int type_param_count;
    SourceTypeRef *resolved_type;
} SourceTypeAliasForm;
typedef struct SourceGoExprForm {
    SourceNode *expr;
    const char *name;
    uint8_t link_mode, spawn_kind;
    bool explicit_discard, main_domain, background, pinned;
} SourceGoExprForm;
typedef struct SourceAwaitExprForm {
    SourceNode *expr, *timeout, *into;
    bool is_any, is_all, is_any_success;
} SourceAwaitExprForm;
typedef struct SourceChannelNewForm { SourceNode *buffer_size; } SourceChannelNewForm;
typedef struct SourceSelectStmtForm { SourceNode **cases; int case_count; } SourceSelectStmtForm;
typedef struct SourceSelectCaseForm {
    const char *var_name;
    SourceNode *channel, *value, *body;
    XrSelectArmKind kind;
} SourceSelectCaseForm;
typedef struct SourceYieldStmtForm { SourceNode *value; } SourceYieldStmtForm;
typedef struct SourceDeferStmtForm { SourceNode *body; } SourceDeferStmtForm;
typedef struct SourceScopeBlockForm { SourceNode *body; uint8_t scope_mode; } SourceScopeBlockForm;
typedef struct SourceProvideBlockForm {
    const SourceProvideBinding *bindings;
    int count;
    SourceNode *body;
} SourceProvideBlockForm;
typedef struct SourceMoveExprForm { SourceNode *expr; } SourceMoveExprForm;
typedef struct SourceUnsafeExprForm { SourceNode *operand; } SourceUnsafeExprForm;
typedef struct SourceTypeRefForm {
    uint8_t kind, scalar_rep;
    int nchildren;
    int line, column;
    bool function_rest, parameter_escaping, requires_nosuspend, lends;
    XrCallableRootSyntax callable_root;
    SourceThrowsClause throws_clause;
    int fixed_length;
    SourceNode *fixed_length_expr;
    const char *name;
    const XrHirArgument *function_params; /* the mode of each is its access */
    SourceTypeRef **children;
    XrTypeNameSpan name_span;
} SourceTypeRefForm;
typedef struct SourceParameterForm {
    const char *name;
    int line, column;
    XrParamMode passing_mode;
    XrNameSpan mode_span;
    SourceTypeRef *type;
    SourceNode *default_value;
    SourceDestructure *pattern;
    bool is_rest;
} SourceParameterForm;
typedef struct SourceCatchClauseForm {
    const char *var_name;
    int var_line, var_column;
    SourceTypeRef *type;
    SourceNode *pattern, *body;
    bool forbidden_header;
} SourceCatchClauseForm;
typedef struct SourceDestructureForm {
    PatternType type;
    struct {
        struct { SourceDestructure **elements; int element_count; } array;
        struct { const char *name; SourceTypeRef *type; } identifier;
    } as;
    int line, column, end_line, end_column;
} SourceDestructureForm;
typedef struct SourceGenericParameterForm {
    const char *name;
    SourceTypeRef **constraints;
    int constraint_count;
} SourceGenericParameterForm;

/* The rows of one program with the pointers that its forms hand out. */
typedef struct SourceTree {
    XrCompileResources *resources;
    XrHirTree *tree;
    XrHirTreeView view;
    void *links;                 /* a SourceNode or SourceTypeRef pointer for each link */
    SourceGenericParameter **parameters; /* one for each definition */
    XrCallArgAccess *accesses;   /* one for each argument row */
    XrCallArgLabel *labels;
    const char **names;          /* one for each member row */
    XrNameSpan *name_spans;
} SourceTree;
typedef bool (*SourceChildFn)(SourceNode *child, void *owner);
typedef bool (*SourceTypeRefFn)(const SourceTypeRef *type, void *owner);

/* Rows that the constructor makes. Each starts with the row it stands for. */
typedef struct SourceMade {
    SourceNode node;
    SourceSpan span;
    SourceNode **children;             /* as many as the row counts */
    const char *name;                  /* of a member or a definition */
    const XrHirDefinition *definition; /* in place of the one that the row names */
    uint64_t bits;                     /* of an integer */
} SourceMade;
typedef struct SourceMadeType { SourceTypeRef type; const char *name; SourceTypeRef **children; } SourceMadeType;
typedef struct SourceMadeParameter { SourceGenericParameter parameter; const char *name; } SourceMadeParameter;
#endif // XXIR_SOURCE_SYNTAX_H
