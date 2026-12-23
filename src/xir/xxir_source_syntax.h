/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_syntax.h - What the constructor reads of a program
 */
#ifndef XXIR_SOURCE_SYNTAX_H
#define XXIR_SOURCE_SYNTAX_H
#include "../frontend/parser/xast.h"
#include "../frontend/parser/xast_walk.h"
#include "../frontend/parser/xtype_ref.h"
#include <string.h>
typedef struct SourceContext SourceContext;

typedef struct SourceNode SourceNode;
typedef struct SourceTypeRef SourceTypeRef;
typedef struct SourceParameter SourceParameter;
typedef struct SourceCatchClause SourceCatchClause;
typedef struct SourceDestructure SourceDestructure;
typedef struct SourceGenericParameter SourceGenericParameter;
typedef struct SourceThrowsClause {
    XrThrowsSyntax syntax;
    SourceTypeRef *type;
    int line;
    int column;
} SourceThrowsClause;
typedef struct SourceImportMember {
    char *name;          
    char *alias;         
    uint32_t symbol_id;  
    bool has_private_target;
    int32_t private_target_spec_index;
    SourceNode *private_generic_decl;
    SourceNode *private_target_decl;
    XrNameSpan name_span;
    XrNameSpan alias_span;
} SourceImportMember;
typedef struct SourceProvideBinding {
    SourceNode *key, *value;
} SourceProvideBinding;
typedef struct SourceLiteralForm {
    LiteralKind kind;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
    size_t string_length;
    uint64_t int_bits;
    bool int_overflows_i64;
    const char *decimal_text;
    size_t decimal_length;
    bool is_template_chunk;
    union {
        int64_t int_val;
        double float_val;
        const char *bigint_val;
        const char *string_val;
        uint32_t rune_val;
        bool bool_val;
        struct {
            const char *pattern;
            const char *flags;
        } regex;
    } raw_value;
} SourceLiteralForm;
_Static_assert(sizeof(SourceLiteralForm)==sizeof(LiteralNode),"LiteralNode");
typedef struct SourceFixedBytesLiteralForm {
    const uint8_t *payload;
    size_t payload_length;
    bool append_nul;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
} SourceFixedBytesLiteralForm;
_Static_assert(sizeof(SourceFixedBytesLiteralForm)==sizeof(FixedBytesLiteralNode),"FixedBytesLiteralNode");
typedef struct SourceBinaryForm {
    SourceNode *left;
    SourceNode *right;
} SourceBinaryForm;
_Static_assert(sizeof(SourceBinaryForm)==sizeof(BinaryNode),"BinaryNode");
typedef struct SourceUnaryForm {
    SourceNode *operand;
} SourceUnaryForm;
_Static_assert(sizeof(SourceUnaryForm)==sizeof(UnaryNode),"UnaryNode");
typedef struct SourceBlockForm {
    SourceNode **statements;
    int count;
    int capacity;
    bool is_canon_value_block;
} SourceBlockForm;
_Static_assert(sizeof(SourceBlockForm)==sizeof(BlockNode),"BlockNode");
typedef struct SourceVarDeclForm {
    char *name;
    SourceNode *initializer;
    bool is_const;
    SourceTypeRef *type_annotation;
    XrAttribute **attributes;
    int attr_count;
    uint32_t symbol_id; 
} SourceVarDeclForm;
_Static_assert(sizeof(SourceVarDeclForm)==sizeof(VarDeclNode),"VarDeclNode");
typedef struct SourceVariableForm {
    char *name;
    XrNameSpan access_marker_span;
    uint32_t symbol_id; 
} SourceVariableForm;
_Static_assert(sizeof(SourceVariableForm)==sizeof(VariableNode),"VariableNode");
typedef struct SourceAssignmentForm {
    char *name;
    SourceNode *value;
    uint32_t symbol_id; 
} SourceAssignmentForm;
_Static_assert(sizeof(SourceAssignmentForm)==sizeof(AssignmentNode),"AssignmentNode");
typedef struct SourceCompoundAssignmentForm {
    char *name;
    XrNameSpan name_span;
    XrTokenType op;
    SourceNode *value;
    SourceNode *object;
    uint32_t symbol_id; 
} SourceCompoundAssignmentForm;
_Static_assert(sizeof(SourceCompoundAssignmentForm)==sizeof(CompoundAssignmentNode),"CompoundAssignmentNode");
typedef struct SourceIncDecForm {
    char *name;
    uint32_t symbol_id; 
} SourceIncDecForm;
_Static_assert(sizeof(SourceIncDecForm)==sizeof(IncDecNode),"IncDecNode");
typedef struct SourceIfStmtForm {
    SourceNode *condition;
    SourceNode *then_branch;
    SourceNode *else_branch;
} SourceIfStmtForm;
_Static_assert(sizeof(SourceIfStmtForm)==sizeof(IfStmtNode),"IfStmtNode");
typedef struct SourceWhileStmtForm {
    char *label;
    SourceNode *condition;
    SourceNode *body;
} SourceWhileStmtForm;
_Static_assert(sizeof(SourceWhileStmtForm)==sizeof(WhileStmtNode),"WhileStmtNode");
typedef struct SourceForStmtForm {
    char *label;
    SourceNode *initializer;
    SourceNode *condition;
    SourceNode *increment;
    SourceNode *body;
} SourceForStmtForm;
_Static_assert(sizeof(SourceForStmtForm)==sizeof(ForStmtNode),"ForStmtNode");
typedef struct SourceForInStmtForm {
    char *label;
    XrNameSpan keyword_span;
    char *item_name;
    char *value_name;
    bool is_keyvalue;
    bool is_tuple_head; 
    SourceTypeRef *item_type;
    SourceNode *collection;
    SourceNode *body;
    uint32_t item_symbol_id;     
    uint32_t value_symbol_id;    
    uint32_t enum_symbol_id;     
    uint32_t enum_variant_count; 
    uint8_t domain_kind;         
} SourceForInStmtForm;
_Static_assert(sizeof(SourceForInStmtForm)==sizeof(ForInStmtNode),"ForInStmtNode");
typedef struct SourceBreakStmtForm {
    char *label;
} SourceBreakStmtForm;
_Static_assert(sizeof(SourceBreakStmtForm)==sizeof(BreakStmtNode),"BreakStmtNode");
typedef struct SourceContinueStmtForm {
    char *label;
} SourceContinueStmtForm;
_Static_assert(sizeof(SourceContinueStmtForm)==sizeof(ContinueStmtNode),"ContinueStmtNode");
typedef struct SourceFunctionDeclForm {
    char *name;
    SourceParameter **params;
    int param_count;
    int required_count;  
    SourceTypeRef *return_type;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    SourceNode *body;
    bool is_generator;
    bool is_extern;          
    const XrAttribute *native;  
    const char *extern_abi;  
    uint32_t extern_flags;
    XrAttribute **attributes;
    int attr_count;
    SourceGenericParameter **type_params;
    int type_param_count;
    uint32_t symbol_id;        
    SourceThrowsClause throws_clause;
    const XrFunctionModifiers *modifiers;
} SourceFunctionDeclForm;
_Static_assert(sizeof(SourceFunctionDeclForm)==sizeof(FunctionDeclNode),"FunctionDeclNode");
typedef struct SourceCallExprForm {
    SourceNode *callee;
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    int supplied_arg_count;
    int default_arg_count;
    int default_arg_param_count;
    int required_arg_count;
    SourceTypeRef **type_args;
    int type_arg_count;
    uint32_t semantic_type_id;
    SourceTypeRef **semantic_type_args;
    int semantic_type_arg_count;
} SourceCallExprForm;
_Static_assert(sizeof(SourceCallExprForm)==sizeof(CallExprNode),"CallExprNode");
typedef struct SourceFunctionRefForm {
    SourceNode *callee;
    SourceTypeRef **type_args;
    int type_arg_count;
} SourceFunctionRefForm;
_Static_assert(sizeof(SourceFunctionRefForm)==sizeof(FunctionRefNode),"FunctionRefNode");
typedef struct SourceReturnStmtForm {
    SourceNode **values;
    int value_count;
} SourceReturnStmtForm;
_Static_assert(sizeof(SourceReturnStmtForm)==sizeof(ReturnStmtNode),"ReturnStmtNode");
typedef struct SourceIsExprForm {
    SourceNode *expr;
    SourceTypeRef *type;
} SourceIsExprForm;
_Static_assert(sizeof(SourceIsExprForm)==sizeof(IsExprNode),"IsExprNode");
typedef struct SourceAsExprForm {
    SourceNode *expr;
    SourceTypeRef *type;
    bool is_safe;  
} SourceAsExprForm;
_Static_assert(sizeof(SourceAsExprForm)==sizeof(AsExprNode),"AsExprNode");
typedef struct SourceComptimeExprForm {
    SourceNode *expr;
} SourceComptimeExprForm;
_Static_assert(sizeof(SourceComptimeExprForm)==sizeof(ComptimeExprNode),"ComptimeExprNode");
typedef struct SourceArrayLiteralForm {
    SourceNode **elements;
    XrExpressionSpan *element_spans;
    int count;
    SourceNode *repeat_value;
    SourceNode *repeat_count;
    bool is_repeat;
} SourceArrayLiteralForm;
_Static_assert(sizeof(SourceArrayLiteralForm)==sizeof(ArrayLiteralNode),"ArrayLiteralNode");
typedef struct SourceTupleLiteralForm {
    SourceNode **elements;
    int count;
} SourceTupleLiteralForm;
_Static_assert(sizeof(SourceTupleLiteralForm)==sizeof(TupleLiteralNode),"TupleLiteralNode");
typedef struct SourceSpreadExprForm {
    SourceNode *expr;
} SourceSpreadExprForm;
_Static_assert(sizeof(SourceSpreadExprForm)==sizeof(SpreadExprNode),"SpreadExprNode");
typedef struct SourceIndexGetForm {
    SourceNode *array;
    SourceNode *index;
} SourceIndexGetForm;
_Static_assert(sizeof(SourceIndexGetForm)==sizeof(IndexGetNode),"IndexGetNode");
typedef struct SourceIndexSetForm {
    SourceNode *array;
    SourceNode *index;
    SourceNode *value;
} SourceIndexSetForm;
_Static_assert(sizeof(SourceIndexSetForm)==sizeof(IndexSetNode),"IndexSetNode");
typedef struct SourceSliceExprForm {
    SourceNode *source;
    SourceNode *start;
    SourceNode *end;
} SourceSliceExprForm;
_Static_assert(sizeof(SourceSliceExprForm)==sizeof(SliceExprNode),"SliceExprNode");
typedef struct SourceMemberAccessForm {
    SourceNode *object;
    char *name;
    XrNameSpan name_span;
} SourceMemberAccessForm;
_Static_assert(sizeof(SourceMemberAccessForm)==sizeof(MemberAccessNode),"MemberAccessNode");
typedef struct SourceTemplateStringForm {
    SourceNode **parts;
    int part_count;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
} SourceTemplateStringForm;
_Static_assert(sizeof(SourceTemplateStringForm)==sizeof(TemplateStringNode),"TemplateStringNode");
typedef struct SourceMapLiteralForm {
    SourceNode **keys;
    SourceNode **values;
    XrMapLiteralEntrySpan *entry_spans;
    int count;
} SourceMapLiteralForm;
_Static_assert(sizeof(SourceMapLiteralForm)==sizeof(MapLiteralNode),"MapLiteralNode");
typedef struct SourceClassDeclForm {
    char *name;
    char *super_name;
    char *super_module;      
    SourceTypeRef **interfaces;  
    int interface_count;
    SourceNode **fields;
    int field_count;
    SourceNode **methods;
    int method_count;
    bool explicit_final;       
    bool is_packed;            
    uint32_t explicit_align;   
    XrAttribute **attributes;  
    int attr_count;
    SourceGenericParameter **type_params;  
    int type_param_count;
    uint32_t symbol_id;  
    bool is_monomorphized;             
    bool is_generic_skeleton;          
    bool mono_types_rewritten;         
    char *generic_origin_name;         
    char *display_name;                
    const char **mono_type_arg_names;  
    int mono_type_arg_count;           
} SourceClassDeclForm;
_Static_assert(sizeof(SourceClassDeclForm)==sizeof(ClassDeclNode),"ClassDeclNode");
typedef struct SourceStructLiteralForm {
    SourceNode *type_path;
    char *struct_name;
    char **field_names;
    XrNameSpan *field_name_spans;
    SourceNode **field_values;
    int field_count;
    SourceTypeRef **type_args;  
    int type_arg_count;
} SourceStructLiteralForm;
_Static_assert(sizeof(SourceStructLiteralForm)==sizeof(StructLiteralNode),"StructLiteralNode");
typedef struct SourceEnumConstructForm {
    SourceNode *variant_path;
    char **field_names;
    XrNameSpan *field_name_spans;
    SourceNode **field_values;
    int field_count;
} SourceEnumConstructForm;
_Static_assert(sizeof(SourceEnumConstructForm)==sizeof(EnumConstructNode),"EnumConstructNode");
typedef struct SourceInterfaceDeclForm {
    char *name;
    SourceTypeRef **extends;  
    int extends_count;
    SourceNode **methods;  
    int method_count;
    SourceNode **properties;  
    int property_count;
    SourceGenericParameter **type_params;  
    int type_param_count;
    uint32_t symbol_id;  
} SourceInterfaceDeclForm;
_Static_assert(sizeof(SourceInterfaceDeclForm)==sizeof(InterfaceDeclNode),"InterfaceDeclNode");
typedef struct SourceInterfaceMethodForm {
    char *name;
    SourceParameter **params;
    int param_count;
    SourceTypeRef *return_type;
    SourceThrowsClause throws_clause;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    XrAttribute **attributes;
    int attr_count;
    SourceGenericParameter **type_params;  
    int type_param_count;
    XrNameSpan receiver_mode_span;
    XrParamMode receiver_mode;  
    const XrFunctionModifiers *modifiers;
} SourceInterfaceMethodForm;
_Static_assert(sizeof(SourceInterfaceMethodForm)==sizeof(InterfaceMethodNode),"InterfaceMethodNode");
typedef struct SourceInterfacePropertyForm {
    char *name;
    SourceTypeRef *prop_type;
    bool is_readonly;
} SourceInterfacePropertyForm;
_Static_assert(sizeof(SourceInterfacePropertyForm)==sizeof(InterfacePropertyNode),"InterfacePropertyNode");
typedef struct SourceFieldDeclForm {
    char *name;
    SourceTypeRef *field_type;
    bool is_private;
    bool is_protected;
    bool is_static;
    bool is_final;
    bool is_const;     
    bool is_flexible;  
    bool is_weak;
    SourceNode *initializer;
} SourceFieldDeclForm;
_Static_assert(sizeof(SourceFieldDeclForm)==sizeof(FieldDeclNode),"FieldDeclNode");
typedef struct SourceMethodDeclForm {
    char *name;
    SourceParameter **params;
    SourceTypeRef *return_type;
    SourceThrowsClause throws_clause;
    AstBorrowOriginRef *borrow_origins;
    SourceNode *body;
    XrAttribute **attributes;
    SourceNode **base_args;
    SourceGenericParameter **type_params;  
    SourceGenericParameter **conditions;  
    const XrFunctionModifiers *modifiers;
    XrNameSpan receiver_mode_span;
    XrParamMode receiver_mode;
    OperatorType op_type;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    int param_count;
    int required_count;
    int borrow_origin_count;
    int attr_count;
    int base_arg_count;
    int type_param_count;
    int condition_count;
    bool is_constructor;
    bool is_override;
    bool is_static;
    bool is_private;
    bool is_protected;
    bool is_getter;
    bool is_setter;
    bool is_static_constructor;
    bool is_variadic;
    bool is_operator;
} SourceMethodDeclForm;
_Static_assert(sizeof(SourceMethodDeclForm)==sizeof(MethodDeclNode),"MethodDeclNode");
typedef struct SourceNewExprForm {
    char *module_name;
    char *class_name;
    uint32_t class_symbol_id;
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    SourceTypeRef **type_args;
    int type_arg_count;
    bool is_type_namespace;
} SourceNewExprForm;
_Static_assert(sizeof(SourceNewExprForm)==sizeof(NewExprNode),"NewExprNode");
typedef struct SourceThisExprForm {
    XrNameSpan access_marker_span;
} SourceThisExprForm;
_Static_assert(sizeof(SourceThisExprForm)==sizeof(ThisExprNode),"ThisExprNode");
typedef struct SourceSuperCallForm {
    char *method_name;
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
} SourceSuperCallForm;
_Static_assert(sizeof(SourceSuperCallForm)==sizeof(SuperCallNode),"SuperCallNode");
typedef struct SourceMemberSetForm {
    SourceNode *object;
    char *member;
    XrNameSpan name_span;
    SourceNode *value;
} SourceMemberSetForm;
_Static_assert(sizeof(SourceMemberSetForm)==sizeof(MemberSetNode),"MemberSetNode");
typedef struct SourceEnumDeclForm {
    char *name;
    SourceNode **members; 
    int member_count;
    SourceNode **methods; 
    int method_count;
    XrAttribute **attributes; 
    int attr_count;
    SourceGenericParameter **type_params; 
    int type_param_count;
    SourceTypeRef **interfaces; 
    int interface_count;
    uint32_t symbol_id; 
} SourceEnumDeclForm;
_Static_assert(sizeof(SourceEnumDeclForm)==sizeof(EnumDeclNode),"EnumDeclNode");
typedef struct SourceEnumMemberForm {
    char *name;
    char **payload_names;
    XrNameSpan *payload_name_spans;
    SourceTypeRef **payload_types; 
    int payload_count;         
} SourceEnumMemberForm;
_Static_assert(sizeof(SourceEnumMemberForm)==sizeof(EnumMemberNode),"EnumMemberNode");
typedef struct SourceEnumAccessForm {
    char *enum_name;
    char *member_name;
} SourceEnumAccessForm;
_Static_assert(sizeof(SourceEnumAccessForm)==sizeof(EnumAccessNode),"EnumAccessNode");
typedef struct SourceEnumIndexForm {
    SourceNode *collection;  
    SourceNode *index_expr;  
} SourceEnumIndexForm;
_Static_assert(sizeof(SourceEnumIndexForm)==sizeof(EnumIndexNode),"EnumIndexNode");
typedef struct SourceTryCatchForm {
    SourceNode *try_body;
    SourceCatchClause **catch_clauses;  
    int catch_count;                
} SourceTryCatchForm;
_Static_assert(sizeof(SourceTryCatchForm)==sizeof(TryCatchNode),"TryCatchNode");
typedef struct SourceTryExprForm {
    SourceNode *operand;
    XrTryMode mode;
} SourceTryExprForm;
_Static_assert(sizeof(SourceTryExprForm)==sizeof(TryExprNode),"TryExprNode");
typedef struct SourceThrowStmtForm {
    SourceNode *expression;
} SourceThrowStmtForm;
_Static_assert(sizeof(SourceThrowStmtForm)==sizeof(ThrowStmtNode),"ThrowStmtNode");
typedef struct SourceImportStmtForm {
    char *module_name;      
    char *alias;            
    bool is_quoted;         
    SourceImportMember *members;  
    int member_count;       
    uint32_t symbol_id;     
    XrNameSpan alias_span;
    XrNameSpan module_name_span; 
    XrNameSpan specifier_end;    
} SourceImportStmtForm;
_Static_assert(sizeof(SourceImportStmtForm)==sizeof(ImportStmtNode),"ImportStmtNode");
typedef struct SourceExportStmtForm {
    char *from_path;      
    bool from_is_quoted;  
    ReexportMember *reexport_members;
    int reexport_count;
    bool is_reexport_all;  
} SourceExportStmtForm;
_Static_assert(sizeof(SourceExportStmtForm)==sizeof(ExportStmtNode),"ExportStmtNode");
typedef struct SourceGlobalAsmForm {
    char *text;  
} SourceGlobalAsmForm;
_Static_assert(sizeof(SourceGlobalAsmForm)==sizeof(GlobalAsmNode),"GlobalAsmNode");
typedef struct SourceDestructureDeclForm {
    SourceDestructure *pattern;
    SourceNode *initializer;
    bool is_const;
} SourceDestructureDeclForm;
_Static_assert(sizeof(SourceDestructureDeclForm)==sizeof(DestructureDeclNode),"DestructureDeclNode");
typedef struct SourceDestructureAssignForm {
    SourceDestructure *pattern;
    SourceNode *value;
} SourceDestructureAssignForm;
_Static_assert(sizeof(SourceDestructureAssignForm)==sizeof(DestructureAssignNode),"DestructureAssignNode");
typedef struct SourceMatchExprForm {
    SourceNode *expr;
    SourceNode **arms;
    int arm_count;
} SourceMatchExprForm;
_Static_assert(sizeof(SourceMatchExprForm)==sizeof(MatchExprNode),"MatchExprNode");
typedef struct SourceMatchArmForm {
    SourceNode *pattern;
    SourceNode *guard;
    SourceNode *body;
} SourceMatchArmForm;
_Static_assert(sizeof(SourceMatchArmForm)==sizeof(MatchArmNode),"MatchArmNode");
typedef struct SourcePatternLiteralForm {
    SourceNode *value;
} SourcePatternLiteralForm;
_Static_assert(sizeof(SourcePatternLiteralForm)==sizeof(PatternLiteralNode),"PatternLiteralNode");
typedef struct SourcePatternRangeForm {
    SourceNode *start;
    SourceNode *end;
    bool inclusive_end;
} SourcePatternRangeForm;
_Static_assert(sizeof(SourcePatternRangeForm)==sizeof(PatternRangeNode),"PatternRangeNode");
typedef struct SourcePatternWildcardForm {
    int placeholder;
} SourcePatternWildcardForm;
_Static_assert(sizeof(SourcePatternWildcardForm)==sizeof(PatternWildcardNode),"PatternWildcardNode");
typedef struct SourcePatternMultiForm {
    SourceNode **patterns;
    int count;
} SourcePatternMultiForm;
_Static_assert(sizeof(SourcePatternMultiForm)==sizeof(PatternMultiNode),"PatternMultiNode");
typedef struct SourcePatternTupleForm {
    SourceNode **patterns;
    int count;
} SourcePatternTupleForm;
_Static_assert(sizeof(SourcePatternTupleForm)==sizeof(PatternTupleNode),"PatternTupleNode");
typedef struct SourcePatternAdtForm {
    SourceNode *variant;
    char **field_names;
    XrNameSpan *field_name_spans;
    SourceNode **patterns;
    int count;
} SourcePatternAdtForm;
_Static_assert(sizeof(SourcePatternAdtForm)==sizeof(PatternAdtNode),"PatternAdtNode");
typedef struct SourcePatternArrayForm {
    SourceNode **patterns;
    int count;
    bool has_rest;
    char *rest_name;
    uint32_t rest_symbol_id;  
    SourceNode *rest_binding;  
} SourcePatternArrayForm;
_Static_assert(sizeof(SourcePatternArrayForm)==sizeof(PatternArrayNode),"PatternArrayNode");
typedef struct SourcePatternTypeForm {
    SourceTypeRef *type;
    const char *binding_name;
    uint32_t symbol_id;
} SourcePatternTypeForm;
_Static_assert(sizeof(SourcePatternTypeForm)==sizeof(PatternTypeNode),"PatternTypeNode");
typedef struct SourceTernaryForm {
    SourceNode *condition;
    SourceNode *true_expr;
    SourceNode *false_expr;
} SourceTernaryForm;
_Static_assert(sizeof(SourceTernaryForm)==sizeof(TernaryNode),"TernaryNode");
typedef struct SourceOptionalChainForm {
    SourceNode *object;
    char *name;
    SourceNode *index;
    int chain_type;
    bool implicit_link;
    bool value_nullable;
} SourceOptionalChainForm;
_Static_assert(sizeof(SourceOptionalChainForm)==sizeof(OptionalChainNode),"OptionalChainNode");
typedef struct SourceRangeForm {
    SourceNode *start;
    SourceNode *end;
    bool inclusive_end;
} SourceRangeForm;
_Static_assert(sizeof(SourceRangeForm)==sizeof(RangeNode),"RangeNode");
typedef struct SourceTypeAliasForm {
    char *name;
    uint32_t symbol_id; 
    SourceGenericParameter **type_params;
    int type_param_count;
    char **field_names;
    SourceTypeRef **field_types;
    int field_count;
    SourceTypeRef *resolved_type;
} SourceTypeAliasForm;
_Static_assert(sizeof(SourceTypeAliasForm)==sizeof(TypeAliasNode),"TypeAliasNode");
typedef struct SourceGoExprForm {
    SourceNode *expr;       
    const char *name;    
    uint8_t link_mode;   
    uint8_t spawn_kind;  
    bool explicit_discard; 
    bool main_domain;   
    bool background;    
    bool pinned;        
} SourceGoExprForm;
_Static_assert(sizeof(SourceGoExprForm)==sizeof(GoExprNode),"GoExprNode");
typedef struct SourceAwaitExprForm {
    SourceNode *expr;
    SourceNode *timeout;
    SourceNode *into;
    bool is_any;
    bool is_all;
    bool is_any_success;
} SourceAwaitExprForm;
_Static_assert(sizeof(SourceAwaitExprForm)==sizeof(AwaitExprNode),"AwaitExprNode");
typedef struct SourceChannelNewForm {
    SourceNode *buffer_size;
} SourceChannelNewForm;
_Static_assert(sizeof(SourceChannelNewForm)==sizeof(ChannelNewNode),"ChannelNewNode");
typedef struct SourceSelectStmtForm {
    SourceNode **cases;
    int case_count;
} SourceSelectStmtForm;
_Static_assert(sizeof(SourceSelectStmtForm)==sizeof(SelectStmtNode),"SelectStmtNode");
typedef struct SourceSelectCaseForm {
    char *var_name;
    SourceNode *channel;
    SourceNode *value;
    SourceNode *body;
    XrSelectArmKind kind;
    uint32_t var_symbol_id; 
} SourceSelectCaseForm;
_Static_assert(sizeof(SourceSelectCaseForm)==sizeof(SelectCaseNode),"SelectCaseNode");
typedef struct SourceYieldStmtForm {
    SourceNode *value;
} SourceYieldStmtForm;
_Static_assert(sizeof(SourceYieldStmtForm)==sizeof(YieldStmtNode),"YieldStmtNode");
typedef struct SourceDeferStmtForm {
    SourceNode *body;
} SourceDeferStmtForm;
_Static_assert(sizeof(SourceDeferStmtForm)==sizeof(DeferStmtNode),"DeferStmtNode");
typedef struct SourceScopeBlockForm {
    SourceNode *body;
    uint8_t scope_mode;  
} SourceScopeBlockForm;
_Static_assert(sizeof(SourceScopeBlockForm)==sizeof(ScopeBlockNode),"ScopeBlockNode");
typedef struct SourceProvideBlockForm {
    SourceProvideBinding *bindings;
    int count;
    SourceNode *body;
} SourceProvideBlockForm;
_Static_assert(sizeof(SourceProvideBlockForm)==sizeof(ProvideBlockNode),"ProvideBlockNode");
typedef struct SourceCancelledExprForm {
    int placeholder;
} SourceCancelledExprForm;
_Static_assert(sizeof(SourceCancelledExprForm)==sizeof(CancelledExprNode),"CancelledExprNode");
typedef struct SourceMoveExprForm {
    SourceNode *expr;  
    uint32_t move_evidence_id;
    uint32_t move_root_id;
    uint32_t move_source_symbol_id;
    uint32_t move_storage_plan_id;
    uint32_t move_evidence_bits;
    uint8_t move_capability;
    uint8_t move_storage_domain;
} SourceMoveExprForm;
_Static_assert(sizeof(SourceMoveExprForm)==sizeof(MoveExprNode),"MoveExprNode");
typedef struct SourceUnsafeExprForm {
    SourceNode *operand;
} SourceUnsafeExprForm;
_Static_assert(sizeof(SourceUnsafeExprForm)==sizeof(UnsafeExprNode),"UnsafeExprNode");
typedef struct SourceProgramForm {
    SourceNode **statements;
    int count;
    int capacity;
    struct XrArena *arena;
    bool owns_arena;
} SourceProgramForm;
_Static_assert(sizeof(SourceProgramForm)==sizeof(ProgramNode),"ProgramNode");
typedef struct SourceTypeRefForm {
    uint8_t kind;      
    int nchildren; 
    int line;
    int column;
    uint8_t scalar_rep;                
    bool requires_nothrow;             
    bool function_rest;               
    bool parameter_escaping;           
    bool requires_nosuspend;           
    XrCallableRootSyntax callable_root; 
    SourceThrowsClause throws_clause;      
    int fixed_length;                  
    SourceNode *fixed_length_expr; 
    const char *name;                  
    XrParamMode *function_param_modes; 
    const char **function_param_names; 
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    SourceTypeRef **children;       
    XrTypeNameSpan name_span;
} SourceTypeRefForm;
_Static_assert(sizeof(SourceTypeRefForm)==sizeof(XrTypeRef),"XrTypeRef");
typedef struct SourceParameterForm {
    char *name;                     
    int line;                       
    int column;                     
    XrParamMode passing_mode;       
    XrNameSpan mode_span;           
    SourceTypeRef *type;                
    SourceNode *default_value;         
    SourceDestructure *pattern;  
    bool is_rest;                   
    uint32_t symbol_id;             
} SourceParameterForm;
_Static_assert(sizeof(SourceParameterForm)==sizeof(XrParamNode),"XrParamNode");
typedef struct SourceCatchClauseForm {
    char *var_name;
    int var_line;      
    int var_column;    
    SourceTypeRef *type;   
    SourceNode *pattern;  
    SourceNode *body;
    uint32_t symbol_id;  
    bool forbidden_header;  
} SourceCatchClauseForm;
_Static_assert(sizeof(SourceCatchClauseForm)==sizeof(XrCatchClause),"XrCatchClause");
typedef struct SourceDestructureForm {
    PatternType type;
    union {
        struct {
            SourceDestructure **elements;
            int element_count;
        } array;
        struct {
            char *name;
            SourceTypeRef *type;
            uint32_t symbol_id;
        } identifier;
    } as;
    int line, column, end_line, end_column;
} SourceDestructureForm;
_Static_assert(sizeof(SourceDestructureForm)==sizeof(XrDestructurePattern),"XrDestructurePattern");
typedef struct SourceGenericParameterForm {
    char *name;               
    SourceTypeRef **constraints;  
    int constraint_count;     
} SourceGenericParameterForm;
_Static_assert(sizeof(SourceGenericParameterForm)==sizeof(XrGenericParam),"XrGenericParam");
static inline SourceTypeRefForm source_type_ref_form(const SourceContext *ctx, const SourceTypeRef *row) {
    SourceTypeRefForm form; (void)ctx; memcpy(&form, row, sizeof(form)); return form;
}
static inline SourceParameterForm source_parameter_form(const SourceContext *ctx, const SourceParameter *row) {
    SourceParameterForm form; (void)ctx; memcpy(&form, row, sizeof(form)); return form;
}
static inline SourceCatchClauseForm source_catch_clause_form(const SourceContext *ctx, const SourceCatchClause *row) {
    SourceCatchClauseForm form; (void)ctx; memcpy(&form, row, sizeof(form)); return form;
}
static inline SourceDestructureForm source_destructure_form(const SourceContext *ctx, const SourceDestructure *row) {
    SourceDestructureForm form; (void)ctx; memcpy(&form, row, sizeof(form)); return form;
}
static inline SourceGenericParameterForm source_generic_parameter_form(const SourceContext *ctx, const SourceGenericParameter *row) {
    SourceGenericParameterForm form; (void)ctx; memcpy(&form, row, sizeof(form)); return form;
}
typedef struct SourceSpan { int line, column, end_line, end_column; } SourceSpan;
static inline AstNodeType source_form(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx; return ((const AstNode *)node)->type;
}
static inline SourceSpan source_span(const SourceContext *ctx, const SourceNode *node) {
    const AstNode *syntax = (const AstNode *)node; (void)ctx;
    return (SourceSpan){syntax->line, syntax->column, syntax->end_line, syntax->end_column};
}
static inline uint32_t source_origin(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx; return ((const AstNode *)node)->node_id;
}
static inline bool source_is_exported(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx; return ((const AstNode *)node)->is_exported;
}
typedef bool (*SourceChildFn)(SourceNode *child, void *owner);
typedef bool (*SourceTypeRefFn)(const SourceTypeRef *type, void *owner);
static inline bool source_each_child(const SourceContext *ctx, const SourceNode *node, SourceChildFn fn, void *owner) {
    (void)ctx; return xr_ast_for_each_child((const AstNode *)node, (XrAstChildFn)fn, owner);
}
static inline bool source_each_type_ref(const SourceContext *ctx, const SourceNode *node, SourceTypeRefFn fn, void *owner) {
    (void)ctx; return xr_ast_for_each_type_ref((const AstNode *)node, (XrAstTypeRefFn)fn, owner);
}
static inline SourceLiteralForm source_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.literal, sizeof(form)); return form;
}
static inline SourceFixedBytesLiteralForm source_fixed_bytes_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFixedBytesLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.fixed_bytes_literal, sizeof(form)); return form;
}
static inline SourceBinaryForm source_binary_form(const SourceContext *ctx, const SourceNode *node) {
    SourceBinaryForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.binary, sizeof(form)); return form;
}
static inline SourceUnaryForm source_unary_form(const SourceContext *ctx, const SourceNode *node) {
    SourceUnaryForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.unary, sizeof(form)); return form;
}
static inline SourceNode *source_grouping_form(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx; return (SourceNode *)((const AstNode *)node)->as.grouping;
}
static inline SourceNode *source_expr_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx; return (SourceNode *)((const AstNode *)node)->as.expr_stmt;
}
static inline SourceBlockForm source_block_form(const SourceContext *ctx, const SourceNode *node) {
    SourceBlockForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.block, sizeof(form)); return form;
}
static inline SourceVarDeclForm source_var_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceVarDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.var_decl, sizeof(form)); return form;
}
static inline SourceVariableForm source_variable_form(const SourceContext *ctx, const SourceNode *node) {
    SourceVariableForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.variable, sizeof(form)); return form;
}
static inline SourceAssignmentForm source_assignment_form(const SourceContext *ctx, const SourceNode *node) {
    SourceAssignmentForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.assignment, sizeof(form)); return form;
}
static inline SourceCompoundAssignmentForm source_compound_assignment_form(const SourceContext *ctx, const SourceNode *node) {
    SourceCompoundAssignmentForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.compound_assignment, sizeof(form)); return form;
}
static inline SourceIncDecForm source_inc_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIncDecForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.inc, sizeof(form)); return form;
}
static inline SourceIncDecForm source_dec_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIncDecForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.dec, sizeof(form)); return form;
}
static inline SourceIfStmtForm source_if_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIfStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.if_stmt, sizeof(form)); return form;
}
static inline SourceWhileStmtForm source_while_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceWhileStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.while_stmt, sizeof(form)); return form;
}
static inline SourceForStmtForm source_for_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceForStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.for_stmt, sizeof(form)); return form;
}
static inline SourceForInStmtForm source_for_in_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceForInStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.for_in_stmt, sizeof(form)); return form;
}
static inline SourceBreakStmtForm source_break_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceBreakStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.break_stmt, sizeof(form)); return form;
}
static inline SourceContinueStmtForm source_continue_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceContinueStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.continue_stmt, sizeof(form)); return form;
}
static inline SourceFunctionDeclForm source_function_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFunctionDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.function_decl, sizeof(form)); return form;
}
static inline SourceFunctionDeclForm source_function_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFunctionDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.function_expr, sizeof(form)); return form;
}
static inline SourceCallExprForm source_call_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceCallExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.call_expr, sizeof(form)); return form;
}
static inline SourceFunctionRefForm source_function_ref_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFunctionRefForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.function_ref, sizeof(form)); return form;
}
static inline SourceReturnStmtForm source_return_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceReturnStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.return_stmt, sizeof(form)); return form;
}
static inline SourceIsExprForm source_is_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIsExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.is_expr, sizeof(form)); return form;
}
static inline SourceAsExprForm source_as_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceAsExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.as_expr, sizeof(form)); return form;
}
static inline SourceComptimeExprForm source_comptime_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceComptimeExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.comptime_expr, sizeof(form)); return form;
}
static inline SourceArrayLiteralForm source_array_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceArrayLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.array_literal, sizeof(form)); return form;
}
static inline SourceTupleLiteralForm source_tuple_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTupleLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.tuple_literal, sizeof(form)); return form;
}
static inline SourceSpreadExprForm source_spread_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceSpreadExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.spread_expr, sizeof(form)); return form;
}
static inline SourceIndexGetForm source_index_get_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIndexGetForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.index_get, sizeof(form)); return form;
}
static inline SourceIndexSetForm source_index_set_form(const SourceContext *ctx, const SourceNode *node) {
    SourceIndexSetForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.index_set, sizeof(form)); return form;
}
static inline SourceSliceExprForm source_slice_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceSliceExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.slice_expr, sizeof(form)); return form;
}
static inline SourceMemberAccessForm source_member_access_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMemberAccessForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.member_access, sizeof(form)); return form;
}
static inline SourceTemplateStringForm source_template_str_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTemplateStringForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.template_str, sizeof(form)); return form;
}
static inline SourceMapLiteralForm source_map_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMapLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.map_literal, sizeof(form)); return form;
}
static inline SourceClassDeclForm source_class_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceClassDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.class_decl, sizeof(form)); return form;
}
static inline SourceClassDeclForm source_struct_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceClassDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.struct_decl, sizeof(form)); return form;
}
static inline SourceClassDeclForm source_union_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceClassDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.union_decl, sizeof(form)); return form;
}
static inline SourceStructLiteralForm source_struct_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceStructLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.struct_literal, sizeof(form)); return form;
}
static inline SourceEnumConstructForm source_enum_construct_form(const SourceContext *ctx, const SourceNode *node) {
    SourceEnumConstructForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.enum_construct, sizeof(form)); return form;
}
static inline SourceInterfaceDeclForm source_interface_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceInterfaceDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.interface_decl, sizeof(form)); return form;
}
static inline SourceInterfaceMethodForm source_interface_method_form(const SourceContext *ctx, const SourceNode *node) {
    SourceInterfaceMethodForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.interface_method, sizeof(form)); return form;
}
static inline SourceInterfacePropertyForm source_interface_property_form(const SourceContext *ctx, const SourceNode *node) {
    SourceInterfacePropertyForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.interface_property, sizeof(form)); return form;
}
static inline SourceFieldDeclForm source_field_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFieldDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.field_decl, sizeof(form)); return form;
}
static inline SourceMethodDeclForm source_method_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMethodDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.method_decl, sizeof(form)); return form;
}
static inline SourceNewExprForm source_new_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceNewExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.new_expr, sizeof(form)); return form;
}
static inline SourceThisExprForm source_this_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceThisExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.this_expr, sizeof(form)); return form;
}
static inline SourceSuperCallForm source_super_call_form(const SourceContext *ctx, const SourceNode *node) {
    SourceSuperCallForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.super_call, sizeof(form)); return form;
}
static inline SourceMemberSetForm source_member_set_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMemberSetForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.member_set, sizeof(form)); return form;
}
static inline SourceEnumDeclForm source_enum_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceEnumDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.enum_decl, sizeof(form)); return form;
}
static inline SourceEnumMemberForm source_enum_member_form(const SourceContext *ctx, const SourceNode *node) {
    SourceEnumMemberForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.enum_member, sizeof(form)); return form;
}
static inline SourceEnumAccessForm source_enum_access_form(const SourceContext *ctx, const SourceNode *node) {
    SourceEnumAccessForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.enum_access, sizeof(form)); return form;
}
static inline SourceEnumIndexForm source_enum_index_form(const SourceContext *ctx, const SourceNode *node) {
    SourceEnumIndexForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.enum_index, sizeof(form)); return form;
}
static inline SourceTryCatchForm source_try_catch_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTryCatchForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.try_catch, sizeof(form)); return form;
}
static inline SourceTryExprForm source_try_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTryExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.try_expr, sizeof(form)); return form;
}
static inline SourceThrowStmtForm source_throw_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceThrowStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.throw_stmt, sizeof(form)); return form;
}
static inline SourceImportStmtForm source_import_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceImportStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.import_stmt, sizeof(form)); return form;
}
static inline SourceExportStmtForm source_export_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceExportStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.export_stmt, sizeof(form)); return form;
}
static inline SourceGlobalAsmForm source_global_asm_form(const SourceContext *ctx, const SourceNode *node) {
    SourceGlobalAsmForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.global_asm, sizeof(form)); return form;
}
static inline SourceDestructureDeclForm source_destructure_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceDestructureDeclForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.destructure_decl, sizeof(form)); return form;
}
static inline SourceDestructureAssignForm source_destructure_assign_form(const SourceContext *ctx, const SourceNode *node) {
    SourceDestructureAssignForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.destructure_assign, sizeof(form)); return form;
}
static inline SourceMatchExprForm source_match_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMatchExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.match_expr, sizeof(form)); return form;
}
static inline SourceMatchArmForm source_match_arm_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMatchArmForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.match_arm, sizeof(form)); return form;
}
static inline SourcePatternLiteralForm source_pattern_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternLiteralForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_literal, sizeof(form)); return form;
}
static inline SourcePatternRangeForm source_pattern_range_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternRangeForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_range, sizeof(form)); return form;
}
static inline SourcePatternWildcardForm source_pattern_wildcard_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternWildcardForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_wildcard, sizeof(form)); return form;
}
static inline SourcePatternMultiForm source_pattern_multi_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternMultiForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_multi, sizeof(form)); return form;
}
static inline SourcePatternTupleForm source_pattern_tuple_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternTupleForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_tuple, sizeof(form)); return form;
}
static inline SourcePatternAdtForm source_pattern_adt_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternAdtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_adt, sizeof(form)); return form;
}
static inline SourcePatternArrayForm source_pattern_array_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternArrayForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_array, sizeof(form)); return form;
}
static inline SourcePatternTypeForm source_pattern_type_form(const SourceContext *ctx, const SourceNode *node) {
    SourcePatternTypeForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.pattern_type, sizeof(form)); return form;
}
static inline SourceTernaryForm source_ternary_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTernaryForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.ternary, sizeof(form)); return form;
}
static inline SourceOptionalChainForm source_optional_chain_form(const SourceContext *ctx, const SourceNode *node) {
    SourceOptionalChainForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.optional_chain, sizeof(form)); return form;
}
static inline SourceRangeForm source_range_form(const SourceContext *ctx, const SourceNode *node) {
    SourceRangeForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.range, sizeof(form)); return form;
}
static inline SourceTypeAliasForm source_type_alias_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTypeAliasForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.type_alias, sizeof(form)); return form;
}
static inline SourceGoExprForm source_go_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceGoExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.go_expr, sizeof(form)); return form;
}
static inline SourceAwaitExprForm source_await_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceAwaitExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.await_expr, sizeof(form)); return form;
}
static inline SourceChannelNewForm source_channel_new_form(const SourceContext *ctx, const SourceNode *node) {
    SourceChannelNewForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.channel_new, sizeof(form)); return form;
}
static inline SourceSelectStmtForm source_select_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceSelectStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.select_stmt, sizeof(form)); return form;
}
static inline SourceSelectCaseForm source_select_case_form(const SourceContext *ctx, const SourceNode *node) {
    SourceSelectCaseForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.select_case, sizeof(form)); return form;
}
static inline SourceYieldStmtForm source_yield_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceYieldStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.yield_stmt, sizeof(form)); return form;
}
static inline SourceDeferStmtForm source_defer_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    SourceDeferStmtForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.defer_stmt, sizeof(form)); return form;
}
static inline SourceScopeBlockForm source_scope_block_form(const SourceContext *ctx, const SourceNode *node) {
    SourceScopeBlockForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.scope_block, sizeof(form)); return form;
}
static inline SourceProvideBlockForm source_provide_block_form(const SourceContext *ctx, const SourceNode *node) {
    SourceProvideBlockForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.provide_block, sizeof(form)); return form;
}
static inline SourceCancelledExprForm source_cancelled_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceCancelledExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.cancelled_expr, sizeof(form)); return form;
}
static inline SourceMoveExprForm source_move_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceMoveExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.move_expr, sizeof(form)); return form;
}
static inline SourceUnsafeExprForm source_unsafe_expr_form(const SourceContext *ctx, const SourceNode *node) {
    SourceUnsafeExprForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.unsafe_expr, sizeof(form)); return form;
}
static inline SourceProgramForm source_program_form(const SourceContext *ctx, const SourceNode *node) {
    SourceProgramForm form; (void)ctx; memcpy(&form, &((const AstNode *)node)->as.program, sizeof(form)); return form;
}
#endif // XXIR_SOURCE_SYNTAX_H
