/* Included only by the modern immutable Source/query implementation. */
#include "../../types/xty_nominal.h"
#include "../../types/xty_pool.h"
#include "../../shared/xr_param_mode.h"
#include "../../xir/xxir_type_text.h"

typedef struct LspHoverBuilder {
    const XlspSourceSnapshot *snapshot;
    char *text;
    size_t length, capacity;
    XrXirStatus status;
} LspHoverBuilder;
static void hover_bytes(LspHoverBuilder *b,const char *text,size_t length) {
    if(b->status!=XR_XIR_OK)return;
    if(!text||length>SIZE_MAX-b->length-1){b->status=XR_XIR_BAD_STRUCTURE;return;}
    size_t needed=b->length+length+1;
    if(needed>b->capacity) {
        size_t next=b->capacity?b->capacity:64;
        while(next<needed) {
            if(next>SIZE_MAX/2){next=needed;break;}next*=2;
        }
        b->status=xir_compile_resource_status(xr_compile_resources_resize(b->snapshot->resources,(void **)&b->text,next));
        if(b->status!=XR_XIR_OK)return;
        b->capacity=next;
    }
    if(b->status==XR_XIR_OK){memcpy(b->text+b->length,text,length);b->length+=length;b->text[b->length]=0;}
}
static void hover_text(LspHoverBuilder *b,const char *text) {
    if(b->status!=XR_XIR_OK)return;
    if(!text){b->status=XR_XIR_BAD_STRUCTURE;return;}
    size_t length=0;
    for(;;) {
        if(!text[length])break;
        if(length==SIZE_MAX-1){b->status=XR_XIR_BUDGET;return;}++length;
    }
    hover_bytes(b,text,length);
}
static const XrXirTypeNode *hover_node(const XrXirTreeFactsView *v,XrXirType type) {
    uint32_t raw=(uint32_t)type;
    return v->types&&raw>=XR_XIR_CONSTRUCTED_TYPE_BASE&&raw<XR_XIR_TYPE_PARAMETER_BASE&&
        raw-XR_XIR_CONSTRUCTED_TYPE_BASE<v->types->count?v->types->nodes+raw-XR_XIR_CONSTRUCTED_TYPE_BASE:NULL;
}
static void hover_mode(LspHoverBuilder *b,uint32_t mode) {
    if(b->status!=XR_XIR_OK)return;
    if(mode==XR_PARAM_REF)hover_text(b,"ref ");
    else if(mode==XR_PARAM_MOVE)hover_text(b,"move ");
    else if(mode!=XR_PARAM_READ)b->status=XR_XIR_BAD_TYPE;
}
static int hover_write(void *context,const void *bytes,size_t size) {
    LspHoverBuilder *b=context;
    hover_bytes(b,bytes,size);return b->status==XR_XIR_OK;
}
typedef struct LspHoverTypeNames {
    const char *const *names;
    uint32_t count;
} LspHoverTypeNames;
static const char *hover_type_parameter(void *context,uint32_t ordinal) {
    const LspHoverTypeNames *known=context;
    return known->names&&ordinal<known->count?known->names[ordinal]:NULL;
}
static XrXirTypeText hover_type_text(LspHoverBuilder *b,const XrXirTreeFactsView *v,LspHoverTypeNames *known) {
    return (XrXirTypeText){.types=v->types,.nominals=v->types?v->types->nominals:NULL,.sink={b,hover_write},
        .context=known,.parameter=hover_type_parameter};
}
/* The names belong to the declaration of their owner. */
static void hover_type_named(LspHoverBuilder *b,const XrXirTreeFactsView *v,XrXirSourceType source,
    const char *const *names,uint32_t name_count,uint32_t name_owner) {
    if(b->status!=XR_XIR_OK)return;
    if(!source.known){b->status=XR_XIR_UNRESOLVED;return;}
    LspHoverTypeNames known={names,source.generic_owner&&source.generic_owner==name_owner?name_count:0};
    const XrXirTypeText text=hover_type_text(b,v,&known);
    if(!xr_xir_type_text(&text,source.type)&&b->status==XR_XIR_OK)b->status=XR_XIR_UNSUPPORTED;
}
static void hover_type(LspHoverBuilder *b,const XrXirTreeFactsView *v,XrXirSourceType source) {
    if(b->status!=XR_XIR_OK)return;
    const XrXirSourceSyntaxView *syntax=xr_xir_tree_facts_syntax(b->snapshot->query);
    if(source.generic_owner) {
        if(!syntax||source.generic_owner>syntax->declaration_count){b->status=XR_XIR_UNRESOLVED;return;}
        const XrXirSourceDeclarationSyntax *owner=&syntax->declarations[source.generic_owner-1];
        hover_type_named(b,v,source,owner->type_parameters,owner->type_parameter_count,source.generic_owner);
    } else hover_type_named(b,v,source,NULL,0,0);
}
static void hover_qualified_name(LspHoverBuilder *b,const XrXirTreeFactsView *v,const XrXirTreeFactsDeclaration *d) {
    /* Only canonical member ancestry rooted in a type supplies a qualifier.
     * Rewalk the bounded chain to emit outer names without retaining pointers
     * in an unaccounted temporary allocation or using recursive stack depth. */
    uint32_t owner=d->parent,depth=0;
    while(owner&&b->status==XR_XIR_OK) {
        if(owner>v->declaration_count||depth>=v->declaration_count){b->status=XR_XIR_BAD_STRUCTURE;return;}
        const XrXirTreeFactsDeclaration *parent=&v->declarations[owner-1];
        ++depth;
        if(parent->kind==XR_XIR_SOURCE_TYPE)break;
        if(parent->kind!=XR_XIR_SOURCE_MEMBER){owner=0;break;}
        owner=parent->parent;
    }
    if(!owner)depth=0;
    while(depth&&b->status==XR_XIR_OK) {
        owner=d->parent;
        for(uint32_t i=1;i<depth;++i) {
            owner=v->declarations[owner-1].parent;
        }
        hover_text(b,v->declarations[owner-1].name);hover_text(b,".");--depth;
    }
    hover_text(b,d->name);
}
/* The type parameters that the declaration adds to those around it. */
static void hover_constraint(LspHoverBuilder *b,const XrXirTypeText *text,const XrXirConstraint *asks) {
    if(!asks->markers&&!asks->interface_count)return;
    hover_text(b,": ");
    if(!xr_xir_constraint_text(text,asks)&&b->status==XR_XIR_OK)b->status=XR_XIR_UNSUPPORTED;
}
static void hover_type_parameters(LspHoverBuilder *b,const XrXirTreeFactsView *v,const XrXirTreeFactsDeclaration *d,
    const XrXirSourceDeclarationSyntax *fact) {
    if(b->status!=XR_XIR_OK||d->generic_parameter_count<=d->generic_parent_count)return;
    LspHoverTypeNames known={fact->type_parameters,fact->type_parameter_count};
    const XrXirTypeText text=hover_type_text(b,v,&known);
    for(uint32_t p=d->generic_parent_count;p<d->generic_parameter_count;++p) {
        const char *name=hover_type_parameter(&known,p);
        if(!name){b->status=XR_XIR_UNSUPPORTED;return;}
        hover_text(b,p==d->generic_parent_count?"<":", ");hover_text(b,name);
        if(d->generic_constraints)hover_constraint(b,&text,&d->generic_constraints[p]);
    }
    hover_text(b,">");
}
/* What a type parameter asks for stands with the declaration around it. */
static void hover_type_parameter_declaration(LspHoverBuilder *b,const XrXirTreeFactsView *v,
    const XrXirSourceSyntaxView *syntax,const XrXirTreeFactsDeclaration *d) {
    const XrXirTreeFactsDeclaration *around=d->parent?&v->declarations[d->parent-1]:NULL;
    if(!around||!d->name){b->status=XR_XIR_UNSUPPORTED;return;}
    const XrXirSourceDeclarationSyntax *fact=&syntax->declarations[d->parent-1];
    LspHoverTypeNames known={fact->type_parameters,fact->type_parameter_count};
    const XrXirTypeText text=hover_type_text(b,v,&known);
    hover_text(b,"type parameter ");hover_text(b,d->name);
    for(uint32_t p=around->generic_parent_count;around->generic_constraints&&p<around->generic_parameter_count;++p) {
        const char *name=hover_type_parameter(&known,p);
        if(!name||strcmp(name,d->name))continue;
        hover_constraint(b,&text,&around->generic_constraints[p]);
        return;
    }
}
static XrXirStatus hover_parameter_mode(const XrXirSourceSyntaxView *syntax,const XrXirTreeFactsDeclaration *parameter,uint32_t *out) {
    uint32_t mode=XR_PARAM_READ;bool found=false;
    for(uint32_t i=0;i<syntax->marker_count;++i) {
        const XrXirSourceMarker *marker=&syntax->markers[i];
        if(marker->declaration!=parameter->id||
            (marker->role!=XR_XIR_SOURCE_MARKER_REF&&marker->role!=XR_XIR_SOURCE_MARKER_MOVE))continue;
        if(found)return XR_XIR_BAD_STRUCTURE;
        found=true;
        mode=marker->role==XR_XIR_SOURCE_MARKER_REF?XR_PARAM_REF:XR_PARAM_MOVE;
    }
    /* The function can also change what it took over. */
    if(mode!=XR_PARAM_MOVE&&parameter->mutable!=(mode==XR_PARAM_REF))return XR_XIR_BAD_STRUCTURE;
    *out=mode;return XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// Functions
// ---------------------------------------------------------------------------

typedef struct HoverParameter {
    const char *name;
    uint32_t ordinal, mode;
} HoverParameter;
static void hover_parameter(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d,
    HoverParameter parameter, bool first) {
    XrXirSourceType type = d->parameters[parameter.ordinal];
    const bool rest = d->flags & XR_XIR_SOURCE_DECL_REST && parameter.ordinal + 1 == d->parameter_count;
    /* The function takes the rest as an array; its caller writes the elements. */
    if (rest && type.known) type.type = xr_xir_array_element(v->types, type.type);
    hover_text(b, first ? "" : ", ");
    hover_text(b, rest ? "..." : "");
    hover_text(b, parameter.name);
    hover_text(b, ": ");
    hover_mode(b, parameter.mode);
    hover_type(b, v, type);
}
/* A function of a compiled library keeps the names and modes of its parameters
 * in its own declaration; one without a name is not written by a caller. */
static void hover_library_parameters(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d,
    uint32_t start) {
    bool first = true;
    if (!d->parameter_modes && b->status == XR_XIR_OK) b->status = XR_XIR_BAD_STRUCTURE;
    for (uint32_t p = start; p < d->parameter_count && b->status == XR_XIR_OK; ++p) {
        if (!d->parameter_names[p]) continue;
        hover_parameter(b, v, d, (HoverParameter){d->parameter_names[p], p, d->parameter_modes[p]}, first);
        first = false;
    }
}
/* The parameters from `start` on. */
static void hover_parameters(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirSourceSyntaxView *syntax,
    const XrXirTreeFactsDeclaration *d, uint32_t start) {
    if (d->parameter_count && !d->parameters) b->status = XR_XIR_BAD_STRUCTURE;
    if (d->parameter_names) {
        hover_library_parameters(b, v, d, start);
        return;
    }
    uint32_t ordinal = 0;
    bool first = true;
    for (uint32_t i = 0; i < v->declaration_count && b->status == XR_XIR_OK; ++i) {
        const XrXirTreeFactsDeclaration *parameter = &v->declarations[i];
        if (parameter->kind != XR_XIR_SOURCE_PARAMETER || parameter->parent != d->id) continue;
        if (ordinal >= d->parameter_count || parameter->type.type != d->parameters[ordinal].type ||
            parameter->type.generic_owner != d->parameters[ordinal].generic_owner) {
            b->status = XR_XIR_BAD_STRUCTURE;
            return;
        }
        HoverParameter shown = {parameter->name, ordinal++, XR_PARAM_READ};
        if (shown.ordinal < start || syntax->declarations[i].role == XR_XIR_SOURCE_SYNTAX_RECEIVER) continue;
        b->status = hover_parameter_mode(syntax, parameter, &shown.mode);
        hover_parameter(b, v, d, shown, first);
        first = false;
    }
    if (b->status == XR_XIR_OK && ordinal != d->parameter_count) b->status = XR_XIR_UNSUPPORTED;
}
/* What stands before `fn` of a method: how it is reached and what it does to its object. */
static void hover_receiver(LspHoverBuilder *b, const XrXirSourceSyntaxView *syntax, const XrXirTreeFactsDeclaration *d,
    const XrXirSourceDeclarationSyntax *fact) {
    if (fact->flags & XR_XIR_SOURCE_SYNTAX_STATIC) hover_text(b, "static ");
    for (uint32_t i = 0; i < syntax->marker_count && b->status == XR_XIR_OK; ++i) {
        const XrXirSourceMarker *marker = &syntax->markers[i];
        if (marker->declaration != d->id || marker->role == XR_XIR_SOURCE_MARKER_REF_PLACE) continue;
        hover_mode(b, marker->role == XR_XIR_SOURCE_MARKER_REF ? XR_PARAM_REF : XR_PARAM_MOVE);
    }
}
static void hover_results(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d, bool inferred) {
    hover_text(b, ")");
    if (d->failure.known && d->failure.type != XR_XIR_NEVER && !inferred) {
        hover_text(b, " throws(");
        hover_type(b, v, d->failure);
        hover_text(b, ")");
    }
    hover_text(b, " -> ");
    hover_type(b, v, d->type);
}
static void hover_function(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirSourceSyntaxView *syntax,
    const XrXirTreeFactsDeclaration *d) {
    const XrXirSourceDeclarationSyntax *fact = &syntax->declarations[d->id - 1];
    if (fact->flags & XR_XIR_SOURCE_SYNTAX_OPERATOR) {
        hover_text(b, "operator ");
        hover_text(b, d->name);
    } else {
        if (d->exported) hover_text(b, "export ");
        if (fact->role == XR_XIR_SOURCE_SYNTAX_METHOD) hover_receiver(b, syntax, d, fact);
        if (fact->flags & XR_XIR_SOURCE_SYNTAX_UNSAFE) hover_text(b, "unsafe ");
        hover_text(b, "fn");
        if (fact->role != XR_XIR_SOURCE_SYNTAX_CLOSURE) {
            hover_text(b, " ");
            hover_qualified_name(b, v, d);
            hover_type_parameters(b, v, d, fact);
        }
    }
    hover_text(b, "(");
    hover_parameters(b, v, syntax, d, 0);
    /* A closure without a written clause has the general error type as its limit. */
    hover_results(b, v, d, fact->role == XR_XIR_SOURCE_SYNTAX_CLOSURE && d->failure.type == XR_XIR_ERROR);
}
/* A member of a built-in type that a function of the library carries out. The
 * function may have another name, and that of a value takes the value first. */
static void hover_member(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d,
    const char *member, bool of_object) {
    const XrXirSourceSyntaxView *syntax = lsp_syntax(b->snapshot, v);
    if (!syntax) {
        b->status = XR_XIR_UNRESOLVED;
        return;
    }
    hover_text(b, "fn ");
    hover_text(b, member);
    hover_text(b, "(");
    hover_parameters(b, v, syntax, d, of_object);
    hover_results(b, v, d, false);
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

/* Whether the declaration is the one that a table of types has under this name. */
static bool hover_declares(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d,
    XrXirLiteral module, XrXirLiteral name) {
    if (d->range.module >= v->module_count || !v->modules[d->range.module].identity) {
        b->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    const char *identity = v->modules[d->range.module].identity;
    return strlen(d->name) == name.length && !memcmp(d->name, name.bytes, name.length) &&
        strlen(identity) == module.length && !memcmp(identity, module.bytes, module.length);
}
static const XrXirNominalDeclaration *hover_nominal(LspHoverBuilder *b, const XrXirTreeFactsView *v,
    const XrXirTreeFactsDeclaration *d) {
    const XrXirTypeNode *node = d->type.known ? hover_node(v, d->type.type) : NULL;
    const XrXirNominalTable *table = v->types ? v->types->nominals : NULL;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !table || node->nominal.declaration >= table->count) return NULL;
    const XrXirNominalDeclaration *nominal = &table->declarations[node->nominal.declaration];
    return hover_declares(b, v, d, nominal->module, nominal->name) ? nominal : NULL;
}
static bool hover_interface(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d) {
    const XrXirInterfaceTable *table = v->types ? v->types->interfaces : NULL;
    for (uint32_t i = 0; table && i < table->count && b->status == XR_XIR_OK; ++i)
        if (hover_declares(b, v, d, table->declarations[i].module, table->declarations[i].name)) return true;
    return false;
}
static void hover_type_declaration(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d,
    const XrXirSourceDeclarationSyntax *fact) {
    const XrXirNominalDeclaration *nominal = hover_nominal(b, v, d);
    const bool interface = !nominal && hover_interface(b, v, d);
    if (d->exported) hover_text(b, "export ");
    if (interface) hover_text(b, "interface ");
    else if (!nominal) hover_text(b, "type ");
    else if (nominal->kind == XR_XIR_NOMINAL_CLASS)
        hover_text(b, nominal->flags & XR_XIR_NOMINAL_OPEN ? "open class " : "class ");
    else {
        if (nominal->flags & XR_XIR_NOMINAL_MOVE_ONLY) hover_text(b, "move ");
        hover_text(b, nominal->kind == XR_XIR_NOMINAL_ENUM ? "enum " : "struct ");
    }
    hover_text(b, d->name);
    hover_type_parameters(b, v, d, fact);
    if (nominal || interface) return;
    hover_text(b, " = ");
    hover_type(b, v, d->type);
}
static void hover_declaration(LspHoverBuilder *b, const XrXirTreeFactsView *v, const XrXirTreeFactsDeclaration *d) {
    /* Governed native signature is already an owned Source fact. */
    if (d->signature && *d->signature) {
        if (*d->signature == '(' || *d->signature == '<') {
            hover_text(b, "fn ");
            hover_text(b, d->name);
        }
        hover_text(b, d->signature);
        return;
    }
    const XrXirSourceSyntaxView *syntax = lsp_syntax(b->snapshot, v);
    if (!syntax || !d->id || d->id > syntax->declaration_count) {
        b->status = XR_XIR_UNRESOLVED;
        return;
    }
    const XrXirSourceDeclarationSyntax *fact = &syntax->declarations[d->id - 1];
    if (fact->role == XR_XIR_SOURCE_SYNTAX_UNRESOLVED) {
        b->status = XR_XIR_UNSUPPORTED;
        return;
    }
    const bool member = d->kind == XR_XIR_SOURCE_MEMBER;
    if (d->kind == XR_XIR_SOURCE_FUNCTION || (member && fact->role == XR_XIR_SOURCE_SYNTAX_METHOD)) {
        hover_function(b, v, syntax, d);
        return;
    }
    if (d->kind == XR_XIR_SOURCE_TYPE) {
        hover_type_declaration(b, v, d, fact);
        return;
    }
    if (d->kind == XR_XIR_SOURCE_TYPE_PARAMETER) {
        hover_type_parameter_declaration(b, v, syntax, d);
        return;
    }
    if (d->kind == XR_XIR_SOURCE_MODULE) {
        hover_text(b, "module ");
        hover_text(b, d->name);
        return;
    }
    if (d->kind != XR_XIR_SOURCE_BINDING && d->kind != XR_XIR_SOURCE_PARAMETER && !member) {
        b->status = XR_XIR_UNSUPPORTED;
        return;
    }
    uint32_t mode = XR_PARAM_READ;
    const bool parameter = d->kind == XR_XIR_SOURCE_PARAMETER;
    if (parameter && fact->role != XR_XIR_SOURCE_SYNTAX_RECEIVER) b->status = hover_parameter_mode(syntax, d, &mode);
    if (d->exported) hover_text(b, "export ");
    if (fact->role != XR_XIR_SOURCE_SYNTAX_RECEIVER)
        hover_text(b, parameter ? "parameter " : d->mutable ? "var " : "const ");
    hover_qualified_name(b, v, d);
    hover_text(b, ": ");
    hover_mode(b, mode);
    hover_type(b, v, d->type);
}
XrXirStatus xlsp_source_hover(const XlspSourceSnapshot *s,const char *uri,size_t length,
    XrLspPosition position,XlspSourceHover *output) {
    if(!s||!uri||length==SIZE_MAX||!output||output->text||output->length)return XR_XIR_BAD_STRUCTURE;
    LspSymbol symbol={0};XrXirStatus status=lsp_symbol_named(s,uri,length,position,&symbol);if(status!=XR_XIR_OK)return status;
    const XrXirTreeFactsView *v=xr_xir_tree_facts_view(s->query);
    LspHoverBuilder builder={s,NULL,0,0,XR_XIR_OK};
    const XrXirTreeFactsDeclaration *declaration=&v->declarations[symbol.declaration-1];
    if(symbol.member)hover_member(&builder,v,declaration,symbol.member,symbol.of_object);
    else hover_declaration(&builder,v,declaration);
    if(builder.status==XR_XIR_OK){*output=(XlspSourceHover){builder.text,builder.length};return XR_XIR_OK;}
    xr_compile_resources_free(builder.text);return builder.status;
}
void xlsp_source_hover_free(XlspSourceHover *hover) {
    if(hover){xr_compile_resources_free(hover->text);*hover=(XlspSourceHover){0};}
}
