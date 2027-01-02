/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree.h - Desugared program tree with resolved names
 *
 * KEY CONCEPT:
 *   The tree owns everything it names. It covers the whole language, keeps the
 *   syntax node each part came from, and stays readable after the syntax tree,
 *   its arena and the source text are gone. Building never stops at a program
 *   error: an unknown name or shape becomes a poisoned node with a reason.
 *
 *   Every cross reference is a one-based ordinal into a table of the same
 *   tree, and zero means absent. Tables may move while the tree is built, so
 *   nothing outside the builder holds an element address before it is done.
 */
#ifndef XHIR_TREE_H
#define XHIR_TREE_H

#include "../base/xcompile_request.h"
#include "../base/xcompile_resources.h"
#include "../base/xdefs.h"
#include "../shared/xr_source_words.h"
#include "../types/xty_declarations.h"

struct AstNode;

typedef uint32_t XrHirId;       /* node */
typedef uint32_t XrHirDefId;    /* definition */
typedef uint32_t XrHirSyntaxId; /* written type */
typedef uint32_t XrHirTextId;   /* interned bytes */
typedef uint32_t XrHirTypeId;   /* one more than a type of the pool; zero is not known */

typedef enum XrHirNodeClass {
    XR_HIR_CLASS_EXPRESSION,
    XR_HIR_CLASS_STATEMENT,
    XR_HIR_CLASS_PATTERN,
    XR_HIR_CLASS_ITEM
} XrHirNodeClass;

/* Kind, class and spelling. The comment gives the children in order and what
 * `data` names; a child written [x] is zero when the source leaves it out. */
#define XR_HIR_NODE_KINDS(X) \
    X(POISON, EXPRESSION, "poison")                  /* what could be built; reason and the kind it would be */ \
    X(NULL, EXPRESSION, "null") \
    X(BOOL, EXPRESSION, "bool")                      /* zero or one */ \
    X(INT, EXPRESSION, "int")                        /* literal */ \
    X(FLOAT, EXPRESSION, "float")                    /* literal */ \
    X(RUNE, EXPRESSION, "rune")                      /* literal */ \
    X(STRING, EXPRESSION, "string")                  /* literal */ \
    X(REGEX, EXPRESSION, "regex")                    /* literal */ \
    X(BYTES, EXPRESSION, "bytes")                    /* literal */ \
    X(CONCAT, EXPRESSION, "concat")                  /* STRING or FORMAT parts */ \
    X(FORMAT, EXPRESSION, "format")                  /* value */ \
    X(BINARY, EXPRESSION, "binary")                  /* left, right; operator */ \
    X(LOGICAL, EXPRESSION, "logical")                /* left, right; operator */ \
    X(UNARY, EXPRESSION, "unary")                    /* value; operator */ \
    X(CONDITIONAL, EXPRESSION, "conditional")        /* condition, then, else */ \
    X(OPTIONAL_SCOPE, EXPRESSION, "optional-scope")  /* value; binds inside leave it */ \
    X(OPTIONAL_BIND, EXPRESSION, "optional-bind")    /* value */ \
    X(OPTIONAL_ELSE, EXPRESSION, "optional-else")    /* value, fallback */ \
    X(OPTIONAL_FORCE, EXPRESSION, "optional-force")  /* value */ \
    X(CAST, EXPRESSION, "cast")                      /* value; written type */ \
    X(TYPE_TEST, EXPRESSION, "type-test")            /* value; written type */ \
    X(COMPTIME, EXPRESSION, "comptime")              /* value or block */ \
    X(RANGE, EXPRESSION, "range")                    /* start, end */ \
    X(REFERENCE, EXPRESSION, "reference")            /* [qualifier]; definition */ \
    X(TYPE_NAME, EXPRESSION, "type-name")            /* written type */ \
    X(SPECIALIZE, EXPRESSION, "specialize")          /* callee; written type list */ \
    X(THIS, EXPRESSION, "this")                      /* receiver definition */ \
    X(SUPER, EXPRESSION, "super")                    /* the member row names a method */ \
    X(FIELD, EXPRESSION, "field")                    /* object; the member row names it */ \
    X(INDEX, EXPRESSION, "index")                    /* object, index */ \
    X(SLICE, EXPRESSION, "slice")                    /* object, [start], [end] */ \
    X(CALL, EXPRESSION, "call")                      /* callee, arguments; call row */ \
    X(CLOSURE, EXPRESSION, "closure")                /* FUNCTION item; definition */ \
    X(ARRAY, EXPRESSION, "array")                    /* elements; first range row, one for each */ \
    X(ARRAY_REPEAT, EXPRESSION, "array-repeat")      /* value, count */ \
    X(TUPLE, EXPRESSION, "tuple")                    /* elements */ \
    X(MAP, EXPRESSION, "map")                        /* key and value pairs; first range row, one for each */ \
    X(SPREAD, EXPRESSION, "spread")                  /* value */ \
    X(AGGREGATE, EXPRESSION, "aggregate")            /* type, field values; first member row */ \
    X(VARIANT, EXPRESSION, "variant")                /* variant, field values; first member row */ \
    X(HELD, EXPRESSION, "held")                      /* the node that evaluated the value once */ \
    X(PROJECT, EXPRESSION, "project")                /* value; element ordinal */ \
    X(MATCH, EXPRESSION, "match")                    /* value, arms */ \
    X(GO, EXPRESSION, "go")                          /* call; task name */ \
    X(AWAIT, EXPRESSION, "await")                    /* value, [timeout], [into] */ \
    X(CHANNEL, EXPRESSION, "channel")                /* [capacity] */ \
    X(MOVE, EXPRESSION, "move")                      /* value */ \
    X(COPY, EXPRESSION, "copy")                      /* value */ \
    X(CONVERT, EXPRESSION, "convert")                /* value; `type` is what its place needs */ \
    X(UNSAFE, EXPRESSION, "unsafe")                  /* value or block */ \
    X(TRY, EXPRESSION, "try")                        /* value */ \
    X(BLOCK, STATEMENT, "block")                     /* statements */ \
    X(EVALUATE, STATEMENT, "evaluate")               /* value */ \
    X(DISCARD, STATEMENT, "discard")                 /* value; written _ = value */ \
    X(ASSIGN, STATEMENT, "assign")                   /* place, value */ \
    X(UPDATE, STATEMENT, "update")                   /* place, value built from HELD */ \
    X(BIND, STATEMENT, "bind")                       /* [initial value]; definition */ \
    X(DESTRUCTURE, STATEMENT, "destructure")         /* value, then a BIND, ASSIGN, DESTRUCTURE or zero for each element; written type */ \
    X(IF, STATEMENT, "if")                           /* condition, then, [else] */ \
    X(LOOP, STATEMENT, "loop")                       /* [condition], body, [step]; label */ \
    X(FOR_IN, STATEMENT, "for-in")                   /* first BIND, [second BIND], collection, body; label */ \
    X(BREAK, STATEMENT, "break")                     /* loop node */ \
    X(CONTINUE, STATEMENT, "continue")               /* loop node */ \
    X(RETURN, STATEMENT, "return")                   /* values */ \
    X(THROW, STATEMENT, "throw")                     /* value */ \
    X(YIELD, STATEMENT, "yield")                     /* value */ \
    X(DEFER, STATEMENT, "defer")                     /* body */ \
    X(HANDLE, STATEMENT, "handle")                   /* protected body, CATCH arms */ \
    X(CATCH, STATEMENT, "catch")                     /* [BIND or pattern], body; written type */ \
    X(SELECT, STATEMENT, "select")                   /* arms */ \
    X(SELECT_ARM, STATEMENT, "select-arm")           /* [channel], [value], [BIND], body; arm kind */ \
    X(TASK_SCOPE, STATEMENT, "task-scope")           /* body; scope mode */ \
    X(PROVIDE, STATEMENT, "provide")                 /* body, then key (zero to spread) and value pairs */ \
    X(DECLARE, STATEMENT, "declare")                 /* item */ \
    X(ARM, PATTERN, "arm")                           /* pattern, [guard], body */ \
    X(ANY, PATTERN, "any") \
    X(NAME, PATTERN, "name")                         /* definition */ \
    X(VALUE, PATTERN, "value")                       /* expression */ \
    X(INTERVAL, PATTERN, "interval")                 /* start, end */ \
    X(ALTERNATIVES, PATTERN, "alternatives")         /* patterns */ \
    X(TUPLE_SHAPE, PATTERN, "tuple-shape")           /* patterns */ \
    X(ARRAY_SHAPE, PATTERN, "array-shape")           /* patterns, then the tail when REST is set */ \
    X(VARIANT_SHAPE, PATTERN, "variant-shape")       /* variant, field patterns; first member row */ \
    X(TYPE_SHAPE, PATTERN, "type-shape")             /* [NAME]; written type */ \
    X(MODULE, ITEM, "module")                        /* items and statements; definition */ \
    X(FUNCTION, ITEM, "function")                    /* [body], [base call], parameters; definition */ \
    X(PARAMETER, ITEM, "parameter")                  /* [default], [DESTRUCTURE]; definition */ \
    X(TYPE, ITEM, "type")                            /* members; definition */ \
    X(MEMBER, ITEM, "member")                        /* [initial value]; definition */ \
    X(IMPORT, ITEM, "import")                        /* import row */ \
    X(EXPORT, ITEM, "export")                        /* import row */ \
    X(ASSEMBLY, ITEM, "assembly")                    /* text */

typedef enum XrHirNodeKind {
#define X(name, class, spelling) XR_HIR_NODE_##name,
    XR_HIR_NODE_KINDS(X)
#undef X
    XR_HIR_NODE_KIND_COUNT
} XrHirNodeKind;

typedef enum XrHirOperator {
    XR_HIR_ADD, XR_HIR_SUBTRACT, XR_HIR_MULTIPLY, XR_HIR_DIVIDE, XR_HIR_REMAINDER,
    XR_HIR_BIT_AND, XR_HIR_BIT_OR, XR_HIR_BIT_XOR, XR_HIR_SHIFT_LEFT, XR_HIR_SHIFT_RIGHT,
    XR_HIR_EQUAL, XR_HIR_UNEQUAL, XR_HIR_LESS, XR_HIR_LESS_EQUAL, XR_HIR_GREATER, XR_HIR_GREATER_EQUAL,
    XR_HIR_AND, XR_HIR_OR, XR_HIR_NEGATE, XR_HIR_NOT, XR_HIR_COMPLEMENT,
    XR_HIR_OPERATOR_COUNT
} XrHirOperator;

/* Node flags; each names the kinds it applies to. */
enum {
    XR_HIR_FLAG_SYNTHESIZED = 1u << 0,   /* no syntax node of its own; origin is what required it */
    XR_HIR_FLAG_CAPTURED = 1u << 1,      /* REFERENCE, THIS: owned by an enclosing function */
    XR_HIR_FLAG_INCLUSIVE = 1u << 2,     /* RANGE, INTERVAL */
    XR_HIR_FLAG_SAFE = 1u << 3,          /* CAST: a failed cast gives null */
    XR_HIR_FLAG_IMPLICIT_LINK = 1u << 4, /* FIELD, INDEX, CALL: plain link inside an optional chain */
    XR_HIR_FLAG_STEP = 1u << 5,          /* UPDATE: written as ++ or -- */
    XR_HIR_FLAG_COMPOUND = 1u << 6,      /* UPDATE: written as += and the like */
    XR_HIR_FLAG_REST = 1u << 7,          /* ARRAY_SHAPE */
    XR_HIR_FLAG_ARRAY_FORM = 1u << 8,    /* DESTRUCTURE: written [a, b] and not (a, b) */
    XR_HIR_FLAG_TUPLE_HEAD = 1u << 9,    /* FOR_IN: written for ((a, b) in c) */
    XR_HIR_FLAG_ASSERT = 1u << 10,       /* TRY: try! and not try? */
    XR_HIR_FLAG_ALL = 1u << 11,          /* AWAIT */
    XR_HIR_FLAG_ANY = 1u << 12,          /* AWAIT */
    XR_HIR_FLAG_ANY_SUCCESS = 1u << 13,  /* AWAIT */
    XR_HIR_FLAG_THREAD = 1u << 14,       /* CALL: a thread runs its argument */
    XR_HIR_FLAG_TUPLE_ARGUMENTS = 1u << 15, /* TUPLE: its members are comparison arguments */
    XR_HIR_FLAG_MAIN = 1u << 16,         /* GO; MODULE: written @entry(main) */
    XR_HIR_FLAG_BACKGROUND = 1u << 17,   /* GO */
    XR_HIR_FLAG_PINNED = 1u << 18,       /* GO */
    XR_HIR_FLAG_LINKED = 1u << 19,       /* GO */
    XR_HIR_FLAG_FORBIDDEN = 1u << 20,    /* CATCH: header the language refuses */
    XR_HIR_FLAG_PAIR = 1u << 21,         /* FOR_IN: two names are written; `_` is one without a node */
    XR_HIR_FLAG_DECLARES = 1u << 22,     /* DESTRUCTURE: the names are new */
    XR_HIR_FLAG_MUTABLE = 1u << 23,      /* DESTRUCTURE: declared with var */
    XR_HIR_FLAG_MARKED = 1u << 24,       /* REFERENCE, THIS: the root of a place written after ref; CATCH: its header */
    XR_HIR_FLAG_COUNTED = 1u << 25,      /* BLOCK, LOOP: written for (a; b; c); the block holds what `a` declares */
    XR_HIR_FLAG_PATH = 1u << 26,         /* VARIANT_SHAPE: written without a list of fields */
    XR_HIR_FLAG_TYPED = 1u << 27,        /* FOR_IN: the first name has a written type */
    XR_HIR_FLAG_PARTIAL = 1u << 28,      /* something under the node was withdrawn */
    XR_HIR_FLAG_ENDS = 1u << 29,         /* POISON: control does not go on after what was withdrawn */
    XR_HIR_FLAG_GONE = 1u << 30          /* withdrawn itself, or with what was around it */
};

typedef enum XrHirPoison {
    XR_HIR_POISON_NONE,
    XR_HIR_POISON_UNKNOWN_NAME,
    XR_HIR_POISON_UNKNOWN_EXPORT, /* the module has no such export */
    XR_HIR_POISON_UNKNOWN_MODULE,
    XR_HIR_POISON_UNKNOWN_LOOP,   /* break or continue without a matching loop */
    XR_HIR_POISON_NO_RECEIVER,    /* this outside a method */
    XR_HIR_POISON_BAD_SYNTAX,     /* a shape the parser does not produce */
    XR_HIR_POISON_REPORTED,       /* withdrawn: a mistake here, or in what it needs, is known */
    XR_HIR_POISON_COUNT
} XrHirPoison;

/* The two parts of the data of a POISON node. Its member row keeps the name or
 * label that means nothing. */
static inline uint32_t xr_hir_poison_reason(uint32_t data) {
    return data & 0xffu;
}
static inline uint32_t xr_hir_poison_kind(uint32_t data) {
    return data >> 8;
}

typedef struct XrHirSpan {
    uint32_t line, column, end_line, end_column;
} XrHirSpan;

/* A node comes before the nodes under it, and no other node stands among
 * those. CONVERT nodes are the exception: they come after every module. */
typedef struct XrHirNode {
    uint32_t kind, flags;
    uint32_t origin;      /* syntax node; zero only when the module has none */
    XrHirTypeId type;     /* of an expression; zero while unknown */
    uint32_t first, count; /* children in the link table; first is zero-based */
    uint32_t data;
    union {
        uint32_t member;  /* one-based row of the written member name, or of the `for` or the
                           * mark that a FOR_IN or a MARKED node was written with */
        uint32_t operator_call; /* BINARY: one-based direct call row. Its children stay in source order. */
    };
} XrHirNode;

typedef enum XrHirDefKind {
    XR_HIR_DEF_NONE,
    XR_HIR_DEF_MODULE,
    XR_HIR_DEF_IMPORT,         /* target: the module, or the imported definition */
    XR_HIR_DEF_FUNCTION,
    XR_HIR_DEF_METHOD,
    XR_HIR_DEF_CONSTRUCTOR,
    XR_HIR_DEF_CLASS,
    XR_HIR_DEF_STRUCT,
    XR_HIR_DEF_UNION,
    XR_HIR_DEF_ENUM,
    XR_HIR_DEF_INTERFACE,
    XR_HIR_DEF_ALIAS,
    XR_HIR_DEF_FIELD,          /* also a payload field of a variant */
    XR_HIR_DEF_VARIANT,
    XR_HIR_DEF_TYPE_PARAMETER, /* type: the list of its constraints */
    XR_HIR_DEF_PARAMETER,
    XR_HIR_DEF_RECEIVER,
    XR_HIR_DEF_BINDING,        /* var or const, module level or local */
    XR_HIR_DEF_BUILTIN_FUNCTION,
    XR_HIR_DEF_BUILTIN_TYPE,
    XR_HIR_DEF_BUILTIN_NAMESPACE,
    XR_HIR_DEF_NATIVE,         /* library module name the compiler itself supplies */
    XR_HIR_DEF_KIND_COUNT
} XrHirDefKind;

enum {
    XR_HIR_DEF_EXPORTED = 1u << 0,
    XR_HIR_DEF_MUTABLE = 1u << 1,
    XR_HIR_DEF_CAPTURED = 1u << 2,
    XR_HIR_DEF_AMBIGUOUS = 1u << 3, /* the scope declares this name again */
    XR_HIR_DEF_STATIC = 1u << 4,
    XR_HIR_DEF_PRIVATE = 1u << 5,
    XR_HIR_DEF_PROTECTED = 1u << 6,
    XR_HIR_DEF_OPEN = 1u << 7,
    XR_HIR_DEF_HASH_FIELDS = 1u << 8, /* FUNCTION: generated hash method of a nominal type */
    XR_HIR_DEF_FLEXIBLE = 1u << 9, /* FIELD */
    XR_HIR_DEF_SUSPENDS = 1u << 9, /* METHOD: written `suspend fn`, so its callers expect a wait */
    XR_HIR_DEF_PACKED = 1u << 10,
    XR_HIR_DEF_OVERRIDE = 1u << 11,
    XR_HIR_DEF_GETTER = 1u << 12,       /* METHOD */
    XR_HIR_DEF_LOOP_HEAD = 1u << 12,    /* BINDING: the head of a `for` declares it, so its turns share it */
    XR_HIR_DEF_SETTER = 1u << 13,
    XR_HIR_DEF_HAS_CHILD = 1u << 14, /* CLASS: a resolved base of another class */
    XR_HIR_DEF_COMPARE_FIELDS = 1u << 14, /* FUNCTION: private reader written for a derived comparison */
    XR_HIR_DEF_GENERATOR = 1u << 15,
    XR_HIR_DEF_EXTERN = 1u << 16,
    XR_HIR_DEF_UNSAFE = 1u << 17,
    XR_HIR_DEF_NO_SUSPEND = 1u << 18, /* FUNCTION, METHOD: `@strict(suspend)`, or a function that may never wait */
    XR_HIR_DEF_REST = 1u << 19,       /* PARAMETER; BINDING: the rest of an array */
    XR_HIR_DEF_MOVE_ONLY = 1u << 19,  /* STRUCT, ENUM: no value of it can be copied */
    XR_HIR_DEF_MODULE_LEVEL = 1u << 20, /* BINDING */
    XR_HIR_DEF_FORWARD = 1u << 22,      /* IMPORT: exported without being visible here */
    XR_HIR_DEF_RENAMED = 1u << 23,      /* IMPORT: named with `as` */
    XR_HIR_DEF_NO_ALLOC = 1u << 23,     /* FUNCTION, METHOD: `@strict(alloc)` */
    XR_HIR_DEF_TYPE_INIT = 1u << 24,    /* METHOD: runs once for the type */
    XR_HIR_DEF_LANGUAGE = 1u << 25,     /* a name of the language that no library declares */
    XR_HIR_DEF_OPTIONAL = 1u << 26,     /* PARAMETER: a call may leave it out; FIELD of a checked module: has a default */
    XR_HIR_DEF_DERIVES_JSON = 1u << 27, /* CLASS, STRUCT */
    XR_HIR_DEF_MOVED = 1u << 27,        /* BINDING, PARAMETER: some `move` gives its value away */
    XR_HIR_DEF_GONE = 1u << 28,         /* IMPORT: withdrawn, the other module has no such name */
    XR_HIR_DEF_REFERRED = 1u << 28,     /* BINDING: some `ref` names it or a part of it */
    XR_HIR_DEF_MAIN = 1u << 29,         /* FUNCTION, METHOD: runs only on the main thread */
    XR_HIR_DEF_BORROWED = 1u << 29,     /* BINDING: written `= ref place`, stands for that place */
    XR_HIR_DEF_PINNED = 1u << 30,       /* FUNCTION, METHOD: runs only where the thread stays the same */
    XR_HIR_DEF_LENT = 1u << 30          /* BINDING: names a part of a value that the function does not own */
};

/* Whether a JSON document can make an object of a class, and why it cannot.
 * It goes through the constructor, which takes each field by its name. */
typedef enum XrHirMaking {
    XR_HIR_MAKING_UNKNOWN,   /* not a class with a JSON form, or not asked yet */
    XR_HIR_MAKING_DECODABLE,
    XR_HIR_MAKING_NOT_PLAIN, /* generic, or extends a class */
    XR_HIR_MAKING_NO_INIT,   /* no public constructor was written */
    XR_HIR_MAKING_INIT_KIND, /* the constructor throws or takes something other than values */
    XR_HIR_MAKING_NAMES,     /* the parameters do not have the names of the fields */
    XR_HIR_MAKING_FIELDS     /* a field is hidden, has a default or has another type */
} XrHirMaking;

typedef struct XrHirDefinition {
    uint8_t kind;    /* XrHirDefKind */
    union {
        uint8_t mode;    /* XrParamMode of a parameter or receiver */
        uint8_t comparisons; /* CLASS, STRUCT, ENUM: written and derived ones, see xhir_comparison.h */
        uint8_t equal_need; /* TYPE_PARAMETER: XrHirComparisonNeed for derived equality */
        uint8_t operator_issue; /* METHOD: XrHirOperatorIssue */
    };
    union {
        uint8_t making;  /* XrHirMaking of a class */
        uint8_t order_need; /* TYPE_PARAMETER: XrHirComparisonNeed for derived order */
    };
    uint8_t operator_code; /* METHOD: one plus XrHirOperator, zero for a named method */
    uint32_t flags;
    uint32_t module; /* zero-based; UINT32_MAX for a built-in name */
    XrHirDefId parent, next, first, last; /* owner, sibling, members */
    XrHirTextId name;
    uint32_t origin;
    XrHirSpan range; /* the name token, or the written mode of a receiver; empty when nothing was written */
    XrHirSyntaxId type;
    XrHirId node;    /* item or binding node */
    XrHirDefId target;
    uint32_t signature; /* one-based row, when there is more to say than a type */
    uint32_t nominal;   /* one-based pool declaration of a type in use */
    XrHirTypeId value;  /* what a value holds, or the type that a type declaration names; zero while unknown */
    XrHirId whole;      /* BINDING of a loop, a pattern or a parameter written as one: what it names a part of */
} XrHirDefinition;

/* An open class promises possible overrides even in a program with no child. */
static inline bool xr_hir_class_overridable(const XrHirDefinition *owner) {
    return owner->kind == XR_HIR_DEF_CLASS && (owner->flags & (XR_HIR_DEF_OPEN | XR_HIR_DEF_HAS_CHILD));
}

/* A public name gives permission to use the class. Only an explicit
 * inheritance promise also admits subclasses outside its declaring file. */
static inline bool xr_hir_class_can_extend(bool same_file, bool is_open) {
    return same_file || is_open;
}

static inline const char *xr_hir_class_open_refusal(bool generic, bool sendable, bool private_init) {
    if (generic) return "a generic class cannot be extended yet";
    if (sendable) return "a Sendable class cannot be extended yet";
    if (private_init) return "a class with a private constructor cannot be extended";
    return NULL;
}

typedef struct XrHirAttribute {
    uint32_t kind, timeout, flags, panic_code; /* AttributeKind and its fields */
    XrHirTextId text;
    XrHirSyntaxId types; /* list; BY_TYPE: the type arguments that the function is for */
    XrHirDefId target;   /* BY_TYPE: the function that it implements; zero while unknown */
} XrHirAttribute;

typedef struct XrHirBorrowOrigin {
    uint32_t kind; /* AstBorrowOriginKind */
    XrHirTextId name;
    uint32_t line, column;
} XrHirBorrowOrigin;

/* A field with a conditional operator. Its arguments are expressed
 * in the parameters of the type deriving the comparison. */
typedef struct XrHirComparisonCondition {
    XrHirTypeId receiver;
    uint32_t next;
    bool less;       /* the field's operator */
    bool order_only; /* whether the enclosing equality can ignore it */
} XrHirComparisonCondition;

/* What a declaration states beyond its name, members and own type. */
typedef struct XrHirSignature {
    XrHirSyntaxId result;
    XrHirSyntaxId throws_type; /* zero without a clause */
    XrHirTypeId error;         /* callable: what it lets out, when the input asks for it */
    union {
        struct { uint32_t line, column; } throws_position; /* callable */
        struct { XrHirDefId equal, less; } comparisons;    /* class, struct or enum */
    };
    XrHirDefId first_type_parameter; uint32_t type_parameter_count; /* consecutive definitions */
    union {
        XrHirDefId receiver; /* method */
        uint32_t comparison_conditions; /* class, struct or enum: first conditional field operator */
    };
    uint32_t leading;         /* members of a type before its methods */
    union {
        uint32_t native;      /* FUNCTION: one-based attribute row that names the operation */
        XrHirDefId hash;      /* CLASS, STRUCT, ENUM: the generated method */
    };
    XrHirSyntaxId base;       /* class being extended */
    XrHirSyntaxId interfaces; /* list */
    XrHirSyntaxId conditions; /* list of constrained type parameters */
    uint32_t first_attribute, attribute_count;
    uint32_t first_origin, origin_count, origin_syntax;
    uint32_t extern_flags, alignment;
    XrHirTextId extern_abi;
} XrHirSignature;

typedef enum XrHirCallForm {
    XR_HIR_CALL_INDIRECT,  /* callee is an ordinary expression */
    XR_HIR_CALL_DIRECT,    /* callee is a reference to a function */
    XR_HIR_CALL_METHOD,    /* callee is a FIELD */
    XR_HIR_CALL_CONSTRUCT, /* callee names a type */
    XR_HIR_CALL_SUPER,
    XR_HIR_CALL_BUILTIN,
    XR_HIR_CALL_FORM_COUNT
} XrHirCallForm;

typedef struct XrHirCall {
    uint32_t form;           /* XrHirCallForm */
    XrHirDefId target;       /* what the callee names, or the class a SUPER call stands in; zero while unknown */
    XrHirDefId callable;     /* the declared function, method or `init` that runs; zero while unknown */
    XrHirSyntaxId arguments; /* list of written type arguments */
    uint32_t first_argument; /* zero-based; one row per argument child */
    uint32_t positional;     /* fixed parameters filled positionally, including every piece of a spread */
    uint32_t first_named;    /* one-based argument in this call, in parameter order */
    bool fits;               /* the arguments fill the parameters of what runs */
    /* What every type parameter that `callable` sees stands for in this call,
     * from the outermost in; zero where nothing tells. */
    uint32_t first_type, type_count;
    /* When the input asks for it: among the same rows, the type that each
     * parameter of what runs has in this call, and then that of the result. */
    uint32_t first_formal, formal_count;
} XrHirCall;

typedef struct XrHirArgument {
    uint32_t access; /* XrCallArgAccess */
    XrHirTextId label;
    uint32_t parameter; /* one-based; the first one a spread fills, or zero when it fills none */
    uint32_t next_named; /* one-based, in the same order as first_named */
    uint32_t line, column;
} XrHirArgument;

typedef struct XrHirCallCursor {
    uint32_t parameter, named;
} XrHirCallCursor;

/* The next one-based parameter the caller leaves out. A positional prefix
 * and the list made while binding names suffice even for reordered calls.
 * Without a proven fit every default is possible. */
static inline uint32_t xr_hir_call_next_missing(const XrHirCall *call, const XrHirArgument *arguments,
    uint32_t count, XrHirCallCursor *cursor) {
    if (!cursor->parameter && call->fits) {
        cursor->parameter = call->positional;
        cursor->named = call->first_named;
    }
    while (cursor->parameter < count) {
        ++cursor->parameter;
        const XrHirArgument *argument = cursor->named ? &arguments[call->first_argument + cursor->named - 1] : NULL;
        if (!argument || argument->parameter != cursor->parameter)
            return cursor->parameter;
        cursor->named = argument->next_named;
    }
    return 0;
}

typedef struct XrHirMemberName {
    XrHirTextId name;
    uint32_t line, column;
    XrHirDefId target;            /* the declared member; zero while unknown */
    uint32_t native_type, native; /* or that of a built-in type, by its declared ids */
} XrHirMemberName;

typedef struct XrHirLiteralValue {
    uint64_t bits;    /* integer pattern, rune or double bits */
    XrHirTextId text; /* decimal spelling, string bytes or regex pattern */
    XrHirDefId made;  /* the definition that holds the value of a regex */
    uint32_t flags;
} XrHirLiteralValue;
enum {
    XR_HIR_LITERAL_UNSIGNED_ONLY = 1u << 0, /* does not fit i64 */
    XR_HIR_LITERAL_NUL_TERMINATED = 1u << 1,
    XR_HIR_LITERAL_TEMPLATE_CHUNK = 1u << 2
};

typedef enum XrHirSyntaxKind {
    XR_HIR_SYNTAX_POISON,
    XR_HIR_SYNTAX_SCALAR, /* detail: exact scalar */
    XR_HIR_SYNTAX_STRING,
    XR_HIR_SYNTAX_BOOL,
    XR_HIR_SYNTAX_RUNE,
    XR_HIR_SYNTAX_UNIT,
    XR_HIR_SYNTAX_NULL,
    XR_HIR_SYNTAX_NAMED,       /* children: type arguments */
    XR_HIR_SYNTAX_OPTIONAL,
    XR_HIR_SYNTAX_UNION,
    XR_HIR_SYNTAX_FUNCTION,    /* parameters, result, [error] */
    XR_HIR_SYNTAX_TUPLE,
    XR_HIR_SYNTAX_FIXED_ARRAY, /* element; length: expression */
    XR_HIR_SYNTAX_LIST,        /* types side by side, not a type */
    XR_HIR_SYNTAX_KNOWN,       /* detail: the type itself; nothing was written */
    XR_HIR_SYNTAX_MENTION,     /* a name whose place another type took; stands alone, for who reads names */
    XR_HIR_SYNTAX_KIND_COUNT
} XrHirSyntaxKind;
enum {
    XR_HIR_SYNTAX_SUSPENDS = 1u << 0, /* `suspend fn(...)` */
    XR_HIR_SYNTAX_ESCAPING = 1u << 1,
    XR_HIR_SYNTAX_REST_LAST = 1u << 2,
    XR_HIR_SYNTAX_LENDS = 1u << 3, /* a function type that says what its result borrows from */
    XR_HIR_SYNTAX_ALIASED = 1u << 4 /* a function type that the source names through an alias */
};

/* A type as written, with its names resolved. */
typedef struct XrHirTypeSyntax {
    uint32_t kind, flags;
    uint32_t detail;     /* scalar, callable root of a function, or the length when it is a literal */
    uint32_t throws_line, throws_column;
    XrHirTextId name;    /* whole spelling, qualifier included */
    XrHirTextId qualifier; /* the module in front of a constructed or extended type */
    XrHirDefId target;   /* zero for an unknown name */
    XrHirId length;
    uint32_t first, count; /* children in the link table */
    uint32_t first_parameter; /* function: one argument row for each parameter */
    XrHirSpan range;     /* of the last name */
    uint32_t line, column; /* where the type starts */
    XrHirTypeId type;      /* what it stands for, when the input asks for it; zero while unknown */
} XrHirTypeSyntax;

/* What an import or export statement says. Its definitions are consecutive
 * and follow the member rows. */
typedef struct XrHirImport {
    XrHirTextId specifier;
    uint32_t end_line, end_column; /* right after the specifier */
    XrHirDefId module;             /* zero while unknown */
    XrHirDefId first_definition;   /* zero when this item introduced no names */
    uint32_t first_member, member_count; /* selected names; none for the whole module */
    bool whole;                    /* EXPORT: written with `*` */
} XrHirImport;

typedef struct XrHirText {
    uint32_t offset, length;
} XrHirText;

typedef struct XrHirModule {
    XrHirDefId definition;
    XrHirId root;
    XrHirId first_node;
    uint32_t node_count;
    XrHirSyntaxId first_type;
    uint32_t type_count;
} XrHirModule;

typedef struct XrHirUnresolved {
    XrHirId node;         /* poisoned node, or zero for a written type */
    XrHirSyntaxId syntax;
    uint32_t reason;      /* XrHirPoison */
    uint32_t module;
    XrHirTextId name;
    uint32_t line, column;
} XrHirUnresolved;

/* Element i of a table is the row that ordinal i + 1 names. */
/* Functions of the library that the compiler calls. The ones for a value have
 * an implementation for each type. */
typedef enum XrHirLibrary {
    XR_HIR_LIBRARY_TEXT,        /* what a program shows for a value */
    XR_HIR_LIBRARY_NAME,        /* the name of the variant an enum value holds */
    XR_HIR_LIBRARY_UNEQUAL,     /* what `expectEqual` reports of two values that differ */
    XR_HIR_LIBRARY_JSON_VALUE,  /* the JSON form of a value */
    XR_HIR_LIBRARY_JSON_ARRAY,  /* an array of JSON values as one of them */
    XR_HIR_LIBRARY_JSON_OBJECT, /* an object as a JSON value */
    XR_HIR_LIBRARY_JSON_FROM_VALUE,    /* what decoding does for each type */
    XR_HIR_LIBRARY_JSON_CHECK_VALUE,   /* the same without making a value */
    XR_HIR_LIBRARY_JSON_FROM_TEXT,
    XR_HIR_LIBRARY_JSON_CHECK_TEXT,
    XR_HIR_LIBRARY_JSON_RUNS_CODE,     /* whether decoding runs code of the program */
    XR_HIR_LIBRARY_JSON_ABSENT,        /* the value of a field that is not there */
    XR_HIR_LIBRARY_JSON_OWN_NAMES,     /* the names that a type takes from an object */
    XR_HIR_LIBRARY_JSON_MEMBERS,       /* where the members of an object are */
    XR_HIR_LIBRARY_JSON_KIND,          /* what a JSON value holds */
    XR_HIR_LIBRARY_JSON_AS_BOOL,
    XR_HIR_LIBRARY_JSON_AS_I64,
    XR_HIR_LIBRARY_JSON_AS_STRING,
    XR_HIR_LIBRARY_JSON_AS_OBJECT,
    XR_HIR_LIBRARY_HASH,        /* the hash of a value through a Hashable bound */
    XR_HIR_LIBRARY_EQUAL,       /* same by operator == */
    XR_HIR_LIBRARY_LESS,        /* strictly less */
    XR_HIR_LIBRARY_AT_MOST,     /* less or equal, false for unordered values */
    XR_HIR_LIBRARY_SAME,        /* same value in a collection */
    XR_HIR_LIBRARY_BEFORE,      /* order of elements in a sorted collection */
    XR_HIR_LIBRARY_COUNT
} XrHirLibrary;

/* ---- What can stand for a name ----
 * Somebody who writes the text has not finished this name. The rows are what it
 * can become at its place, one for each name, and the nearest meaning of it. */
typedef enum XrHirOfferPlace {
    XR_HIR_OFFER_LOCAL,
    XR_HIR_OFFER_MODULE,
    XR_HIR_OFFER_LANGUAGE,
    XR_HIR_OFFER_MEMBER, /* of a value, type, module or namespace, or a field to fill */
} XrHirOfferPlace;

typedef struct XrHirOffer {
    XrHirTextId name;      /* the definition can have another one */
    XrHirDefId definition; /* of an aspect, the enum that has it; zero for a built-in member */
    uint32_t native_type, native; /* the built-in member, by its declared ids; zero without a declaration */
    uint8_t place;         /* XrHirOfferPlace */
    bool aspect;           /* what every value of an enum has */
} XrHirOffer;

typedef struct XrHirTreeView {
    const XrHirModule *modules; uint32_t module_count;
    const XrHirNode *nodes; const XrHirSpan *spans; uint32_t node_count;
    const uint32_t *links; uint32_t link_count;
    const XrHirDefinition *definitions; uint32_t definition_count;
    const XrHirSignature *signatures; uint32_t signature_count;
    const XrHirComparisonCondition *comparison_conditions; uint32_t comparison_condition_count;
    const XrHirAttribute *attributes; uint32_t attribute_count;
    const XrHirBorrowOrigin *origins; uint32_t origin_count;
    const XrHirTypeSyntax *types; uint32_t type_count;
    const XrHirCall *calls; uint32_t call_count;
    const XrHirArgument *arguments; uint32_t argument_count;
    const XrHirTypeId *call_types; uint32_t call_type_count;
    const XrHirMemberName *members; uint32_t member_count;
    const XrHirLiteralValue *literals; uint32_t literal_count;
    const XrHirImport *imports; uint32_t import_count;
    const XrHirSpan *ranges; uint32_t range_count; /* written extents, parentheses included */
    const XrHirText *texts; uint32_t text_count;
    const char *bytes; uint32_t byte_count;
    const XrHirId *syntax_nodes; uint32_t syntax_node_count;
    const XrHirUnresolved *unresolved; uint32_t unresolved_count;
    const XrHirOffer *offers; uint32_t offer_count;
    const XrXirTypes *pool;     /* every constructed type an expression has */
    const XrHirDefId *nominals; /* definition of each nominal declaration of the pool */
    XrHirDefId library[XR_HIR_LIBRARY_COUNT]; /* zero while nothing needs the function */
} XrHirTreeView;

static inline XrHirTypeId xr_hir_type_id(XrXirType type) {
    return (XrHirTypeId)type + 1;
}
static inline XrXirType xr_hir_type_of(XrHirTypeId type) {
    return (XrXirType)(type - 1);
}

/* ---- A module without source ----
 * Only what it declares is known. Its rows name types and declarations by the
 * numbers of `types`, which several modules can share. A type parameter has the
 * number it has where it is declared, those of its owner first. */
typedef struct XrHirOutlineParameter {
    XrXirLiteral name; /* empty when a call cannot name it */
    XrXirType type;    /* the array of a rest parameter, the value of a ref one */
    uint8_t mode;      /* XrParamMode */
    bool optional, escaping;
} XrHirOutlineParameter;

typedef struct XrHirOutlineFunction {
    XrXirLiteral name;
    uint32_t nominal_owner, interface_owner; /* one-based; both zero for a function */
    uint32_t flags;           /* XR_HIR_DEF_* */
    bool constructor;
    bool receives;            /* runs on an object */
    bool rest;                /* the last parameter takes what is left */
    uint8_t receiver;         /* XrParamMode of the object */
    uint8_t operator_code;    /* one plus XrHirOperator for a declared operator */
    uint32_t type_parameters; /* its own */
    const XrXirConstraint *constraints; /* of these; optional */
    const XrXirConstraint *conditions; /* what it asks of the type parameters of its owner; optional */
    const XrHirOutlineParameter *parameters;
    uint32_t parameter_count;
    XrXirType result, error;
} XrHirOutlineFunction;

typedef struct XrHirOutlineValue {
    XrXirLiteral name;
    XrXirType type;
} XrHirOutlineValue;

typedef struct XrHirOutline {
    const XrXirTypes *types;
    XrXirLiteral module; /* the name its declarations carry in `types` */
    const XrXirImplementationTable *implementations;
    const XrHirOutlineFunction *functions; uint32_t function_count;
    const XrHirOutlineValue *values; uint32_t value_count; /* exported constants */
    const uint32_t *const *defaults; /* of each nominal type, whether its fields have one; both may be NULL */
} XrHirOutline;

/* One module. The program is borrowed until the types are known, and a module
 * that has none declares nothing here. All modules of one build come from one
 * compiler session, so a syntax id names one node in all of them. */
typedef struct XrHirTreeModule {
    const char *name;
    const struct AstNode *program;
    /* Namespace of a standard library module, otherwise NULL. A library may use
     * native names; whether one exists is not checked here. */
    const char *library;
    const XrHirOutline *outline; /* of a module without a program; optional */
    /* The one-based module whose declarations the compiler wrote this one for.
     * It can name what the modules it imports do not export. */
    uint32_t host;
} XrHirTreeModule;

/* Which module an import or export statement names. Returns false for none. */
typedef bool (*XrHirImportFn)(void *owner, uint32_t module, const char *specifier, uint32_t *target);

/* The one-based module that declares a name every program can use without an
 * import, such as `Recv` or, in the space `JSON`, `ParseError`. A space with a
 * slash is a file of the library, and a program cannot name it. Zero means that
 * the program itself or the language supplies it. `module` uses the name. The
 * owner may add modules to the program behind the ones it has; it then gives
 * all of them again. */
typedef uint32_t (*XrHirLibraryFn)(void *owner, uint32_t module, const char *space, const char *name,
    const XrHirTreeModule **modules, uint32_t *module_count);

/* Adds a module that the tree has written for declarations of the first of
 * `targets`, unless the program has it. The text names target N as "module/N".
 * READER is one more than the module that reads a declaration of it, or zero.
 * Gives one more than the number of the module, or zero after a failure. */
typedef uint32_t (*XrHirWriteFn)(void *owner, uint32_t reader, const char *text, const uint32_t *targets, uint32_t target_count,
    const XrHirTreeModule **modules, uint32_t *module_count);

/* What the input points to must last until the types are known. */
typedef struct XrHirTreeInput {
    XrCompileResources *resources;
    XrCompileRequestControl *control; /* optional */
    const XrHirTreeModule *modules;
    uint32_t module_count;
    XrHirImportFn import;   /* optional */
    XrHirLibraryFn library; /* optional */
    XrHirWriteFn write;     /* optional; asked for only when `library` is given */
    void *owner;            /* of these functions */
    bool describe; /* somebody reads the tree who wants the types of all that is written */
    const char *wanted; /* the name that gets offers, or NULL */
} XrHirTreeInput;

typedef struct XrHirTree XrHirTree;

/* The program with its names resolved. A name that a library module declares
 * brings that module in, and only then. Fails only for a resource limit, a
 * cancelled request or a malformed input. The output is written on success
 * alone. */
XR_FUNC XrCompileResourceStatus xr_hir_tree_build(const XrHirTreeInput *input, XrHirTree **output);
/* Give every expression whose type follows from the declarations its type,
 * settle which member a value is asked for once the value has one, and write
 * the conversions that places ask for. Until then no node has a type. A type
 * that a library module declares can bring that module in. The rows can move,
 * so read the view again. After a failure the tree can only be freed. */
XR_FUNC XrCompileResourceStatus xr_hir_tree_infer(XrHirTree *tree, XrCompileRequestControl *control);
/* A mistake: the statement or declaration around a node, with `body` all that
 * the function around it does, or with `name` only that name of an import. */
typedef struct XrHirMistake {
    XrHirId node;
    XrHirDefId name;
    bool body;
} XrHirMistake;
/* Take mistakes out of the program, and whatever needs a name that goes with
 * them. What is left can be checked further. With `whole`, a body that lacks a
 * statement goes too. `taken` is false when all of it was gone already. */
XR_FUNC XrCompileResourceStatus xr_hir_tree_withdraw(XrHirTree *tree, const XrHirMistake *mistakes, uint32_t count,
    bool whole, bool *taken);
/* The innermost statement or declaration of a module at a position, or zero. */
XR_FUNC XrCompileResourceStatus xr_hir_tree_at(XrHirTree *tree, uint32_t module, uint32_t line, uint32_t column,
    XrHirId *statement);
/* The value read from a place and the name or view at its root. */
typedef struct XrHirLent {
    XrHirId value, root;
    bool parts; /* the value is a new array, and only its elements are borrowed */
    bool borrowed; /* the function does not own the value */
} XrHirLent;
/* Check each place an expression can read, stopping on the first refusal.
 * A return can take a local that nobody else uses, so only places that remain
 * afterwards need checking there. */
typedef bool (*XrHirPlaceFn)(void *context, XrHirLent place);
XR_FUNC bool xr_hir_tree_check_places(const XrHirTreeView *view, XrHirId expression, bool returning,
    XrHirPlaceFn check, void *context);
/* Whether an expression gives a value that the function only borrows. A choice
 * between values does when one of them is. What an object holds is not
 * borrowed, because the object keeps it. */
XR_FUNC bool xr_hir_tree_lent(const XrHirTreeView *view, XrHirId expression, XrHirLent *output);
/* The same for a value that stays where it is after it is read, whoever owns
 * it: that of a variable, or a part of one or of an object. */
XR_FUNC bool xr_hir_tree_placed(const XrHirTreeView *view, XrHirId expression, XrHirLent *output);
/* Whether `value` is just another name for what `name` gets, and one of the two
 * is given away with `move`. The two names then need a value each. */
XR_FUNC bool xr_hir_tree_shares_moved(const XrHirTreeView *view, XrHirDefId name, XrHirId value);
XR_FUNC void xr_hir_tree_free(XrHirTree *tree);
XR_FUNC const XrHirTreeView *xr_hir_tree_view(const XrHirTree *tree);
/* The node a syntax node became, or zero. Parentheses share the node inside. */
XR_FUNC XrHirId xr_hir_tree_node_of(const XrHirTreeView *view, uint32_t syntax);
/* Interned bytes end with an uncounted NUL. Zero gives an empty string. */
XR_FUNC const char *xr_hir_tree_text(const XrHirTreeView *view, XrHirTextId text, size_t *length);
/* The first definition that `owner` declares under a name, or zero. The name of
 * a type alias stands apart, because a value can share it, and is not found. */
XR_FUNC XrHirDefId xr_hir_tree_find(const XrHirTree *tree, XrHirDefId owner, const char *name, size_t length);
XR_FUNC const char *xr_hir_node_kind_name(uint32_t kind);
XR_FUNC XrHirNodeClass xr_hir_node_kind_class(uint32_t kind);
XR_FUNC const char *xr_hir_def_kind_name(uint32_t kind);
XR_FUNC const char *xr_hir_operator_name(uint32_t op);
XR_FUNC const char *xr_hir_poison_name(uint32_t reason);

#endif // XHIR_TREE_H
