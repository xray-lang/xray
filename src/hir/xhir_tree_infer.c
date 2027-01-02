/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer.c - The type of every expression of a built tree
 *
 * KEY CONCEPT:
 *   Runs once the whole tree stands, so a call may precede what it calls. A
 *   zero type means that nothing here decides it; it is never a guess, and
 *   what depends on it stays zero as well. A value whose place needs another
 *   type gets a CONVERT node between the two, so no conversion is implied.
 */
#include "xhir_comparison.h"
#include "xhir_tree_internal.h"
#include "../base/xchecks.h"
#include "../base/xhash.h"
#include "../shared/xnative_declaration.h"
#include "../shared/xr_integer_conversion_core.h"
#include "../shared/xr_integer_division_core.h"
#include "../shared/xr_param_mode.h"
#include "../types/xty_pool.h"
#include "../frontend/parser/xast_nodes.h"
#include "../frontend/parser/xtype_ref.h"
#include "../shared/xr_core_intrinsic.h"
#include <string.h>

enum {
    HIR_INFER_DEPTH = 2048,
    HIR_INFER_POLL = 1024,
    HIR_BINDER_LIMIT = 32,
    HIR_CONSTANT_DEPTH = 512,
    HIR_REGION_LIMIT = 256,
    HIR_LISTED_LIMIT = 8
};

/* A place that asks for no type, as opposed to one whose type is not known. */
#define HIR_FREE UINT32_MAX

typedef enum HirState { HIR_STATE_NEW, HIR_STATE_WORKING, HIR_STATE_DONE } HirState;

/* An operator whose left operand is being read. */
typedef struct HirOperator {
    XrHirId node;
    XrHirTypeId hint;  /* for the right operand */
    XrHirTypeId right; /* its type, once `ready` */
    uint32_t after;    /* what is known behind it, once `ready` */
    bool ready;
    bool ended;        /* control does not pass it, once `ready` */
} HirOperator;

/* A place that gives a name a value. The rows of one name are linked, the
 * latest place first. */
typedef struct HirWrite {
    uint32_t earlier;
    XrHirId node;
    XrHirId region;   /* the function or deferred block it is in */
    XrHirId function; /* the function it is in */
    bool home;        /* that function declares the name */
} HirWrite;

/* What a place knows beyond the declared type: how many optional layers hold a
 * value, and which member the union under them is. */
typedef struct HirKnown {
    uint32_t layers;
    XrHirTypeId member;
} HirKnown;

typedef struct HirFact {
    uint32_t earlier;
    XrHirDefId definition;
    HirKnown known;
} HirFact;

typedef struct HirOutcomes {
    uint32_t facts[2]; /* when the condition is false, and when it is true */
} HirOutcomes;

typedef enum HirPieceState {
    HIR_PIECE_WAITING,
    HIR_PIECE_READ,
    HIR_PIECE_HEARD /* it has said what it says about type parameters */
} HirPieceState;

/* One value that a call or a tuple is given. */
typedef struct HirPiece {
    XrHirId owner;       /* the value is child `at` of this node */
    uint32_t at;
    bool element;        /* one element of the tuple that child gives */
    bool whole;          /* an array that fills a rest parameter as it is */
    HirPieceState state;
    uint32_t argument;   /* which argument it came with */
    uint32_t parameter;  /* one-based; zero when it has none */
    XrHirTypeId formal;  /* what that parameter asks for, or zero */
    XrHirTypeId actual;  /* its type once read, and that of its place once settled */
    uint32_t facts;      /* what is known where it is read */
    XrHirId passed;      /* the last spread before it that was read ahead of its turn */
} HirPiece;

/* What surrounds the place being read. */
typedef struct HirPlace {
    uint32_t facts;        /* what is known here */
    bool ended;            /* control does not reach the next statement */
    uint32_t alternatives; /* regions around this place that may not run, or run again */
    XrHirId region, region_last; /* the function or deferred block it is in */
    XrHirId function;      /* the function it is in */
    uint32_t module;
    XrHirDefId owner;      /* the function whose type parameters are seen here */
    XrHirTypeId result;    /* what the function returns: HIR_FREE to collect it, zero when not known */
    XrHirTypeId yielded;   /* what a generator gives one by one, or zero */
    XrHirTypeId returned;  /* the collected result, or HIR_FREE before the first */
    XrHirTypeId thrown;    /* every error that leaves this place, or zero when not known */
    XrHirTypeId children;  /* the same of the calls that the nearest task scope started */
} HirPlace;

/* A number worked out from digits, constants and operators. */
typedef struct HirInteger {
    int64_t value;
    XrHirTypeId type;
    bool literal; /* made of digits alone, so its type is only a proposal */
} HirInteger;

typedef struct HirCompared {
    uint8_t request;
    bool shown, hashed;
    uint32_t tuple, parameters;
} HirCompared;

/* A row for the arguments that a field comparison fixes. */
typedef struct HirFieldComparison {
    XrHirDefId owner;
    XrHirTypeId type;
    bool order;
} HirFieldComparison;

/* Tuples normally share one comparison per arity. Beyond the number
 * of available type parameters the row retains its own member types. */
typedef struct HirTupleComparison {
    XrHirTypeId type, shape;
    bool compared, order, shown;
    XrHirDefId functions[XR_HIR_LIBRARY_COUNT - XR_HIR_LIBRARY_EQUAL];
} HirTupleComparison;

/* A type whose values are written to JSON or read from it. The functions for
 * it serve the whole program, so it is noted for the module that asks first. */
typedef struct HirCoded {
    XrHirTypeId type;
    uint32_t host;
    bool decoded;
    bool united; /* the function of a union is written */
} HirCoded;

/* What the JSON form of a declaration asks of its type parameters. */
typedef struct HirShape {
    XrHirDefId definition;
    uint32_t values, keys; /* those that values have, and those that keys of maps have */
    bool decoded;
    bool refused;          /* there is no such form */
    bool runs;             /* reading it runs code of the program */
} HirShape;

typedef struct HirArithmetic {
    XrHirTypeId owner, other;
    uint32_t selector;
    union {
        XrHirDefId method; /* an exact signature */
        uint32_t numbers;  /* other == HIR_FREE: numeric types that fit a literal */
    };
} HirArithmetic;

typedef struct HirTyper {
    XrHirTree *tree;
    XrCompileRequestControl *control;
    uint8_t *states;      /* of each definition whose value is asked for on demand */
    XrHirTypeId *written; /* of each written type */
    HirInteger *constants; /* of each name whose number was asked for */
    XrHirTypeId *initial_errors; /* what the initial value of a parameter or a field lets out */
    uint32_t *forms; /* of each nominal type, the library functions that are written for it */
    uint8_t *digits; uint32_t digit_count; /* of each node the source produced */
    HirArithmetic *arithmetic; uint32_t arithmetic_count, arithmetic_capacity;
    HirOperator *operators; uint32_t operator_count, operator_capacity;
    HirWrite *writes; uint32_t write_count, write_capacity;
    uint32_t *last_write; /* of each definition */
    HirFact *facts; uint32_t fact_count, fact_capacity;
    HirPiece *pieces; uint32_t piece_count, piece_capacity;
    uint32_t *named; uint32_t named_count; /* argument by interned label, while binding one call */
    XrXirCallableParameter *fields; uint32_t field_capacity; /* of the tuple being made */
    uint32_t modules, definitions, types; /* how many the arrays above answer for */
    HirCoded *coded; uint32_t coded_count, coded_capacity, coded_written;
    uint32_t readings;    /* the sources that those were given functions for */
    bool keeps_rest;      /* the program keeps the fields that a type does not have */
    uint32_t shown_by;    /* one-based module with an assertion that can show a composite value */
    XrHirDefId *enum_text; uint32_t enum_text_count, enum_text_capacity;
    XrHirDefId *hashes;
    uint32_t hash_count, hash_capacity, hash_written;
    bool uses_hash;
    bool bound_comparisons; /* a generic use needs implementations of those comparisons */
    uint32_t comparison_parameters; /* definitions whose derived bounds have been read */
    HirFieldComparison *field_comparisons;
    uint32_t field_comparison_count, field_comparison_capacity, field_comparison_written;
    HirCompared *compared; uint32_t compared_count; /* bounds already followed for each constructed type */
    HirTupleComparison *comparisons; uint32_t comparison_count, comparison_capacity;
    uint32_t tuple_arity[HIR_BINDER_LIMIT + 1];
    XrHirId path_root;    /* the argument that a path into a JSON value starts at */
    HirShape *shapes; uint32_t shape_count, shape_capacity;
    uint64_t tuples;      /* the numbers of members that tuples with a JSON form have */
    bool shape_changed;
    HirPlace here;
    XrHirId tested;       /* the last condition that tells its outcomes apart */
    HirOutcomes outcomes;
    XrHirId claimed;      /* the last read of a value whose layers are known to hold one */
    uint32_t claims;
    XrHirTypeId raised;   /* what the call being read lets out, or zero when not known */
    XrHirTypeId let_out;  /* the same of the call read last */
    XrHirId started;      /* the call a `go` starts; its errors stay in the task */
    bool open_result;     /* the function read next says its result by itself */
    bool dropped;         /* nothing takes the value of the match read next */
    uint32_t depth, polled;
    XrHirNode sink;
    XrHirDefinition absent;
    HirPiece no_piece;
} HirTyper;

#define HIR_FORM_BOUND (1u << 31)
#define HIR_BOUND_EQUAL (1u << 30)
#define HIR_BOUND_ORDER (1u << 29)
#define HIR_FLOAT_CHECKED (1u << 28)
#define HIR_FLOAT_FIELD (1u << 27)
#define HIR_HASH_EQUAL (1u << 26)
#define HIR_ENUM_PAYLOAD (1u << 25)
XR_STATIC_ASSERT(XR_HIR_LIBRARY_COUNT <= 25, "every library function has a bit below the bound types");

/* The replacements for the type parameters a declaration sees. */
typedef struct HirBinder {
    XrHirTypeId with[HIR_BINDER_LIMIT];
    uint32_t count;
} HirBinder;

#define HIR_ROWS(kind, type) ((type *)t->tree->tables[XR_HIR_TABLE_##kind].rows)
#define HIR_COUNT(kind) (t->tree->tables[XR_HIR_TABLE_##kind].count)

static XrHirTypeId infer(HirTyper *t, XrHirId node, XrHirTypeId wanted);
static void visit(HirTyper *t, XrHirId node);
/* A module binding whose value is asked for before the walk reaches it. */
static XrHirTypeId visit_early(HirTyper *t, XrHirId node);
/* Reads the initial value of a parameter or a field, and tells what it throws. */
static XrHirTypeId initial_error(HirTyper *t, XrHirDefId definition);
static XrHirTypeId with_error(HirTyper *t, XrHirTypeId before, XrHirTypeId error);
static void throws(HirTyper *t, XrHirTypeId error);
static HirPlace visit_function(HirTyper *t, XrHirId node, XrHirTypeId result);
static XrHirTypeId infer_tail(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId wanted);
static XrHirTypeId infer_match(HirTyper *t, XrHirId node, XrHirTypeId wanted);
static XrHirTypeId written_type(HirTyper *t, XrHirSyntaxId syntax);
static void match_types(HirTyper *t, HirBinder *binder, XrHirTypeId formal, XrHirTypeId actual);
static void binds_shown(HirTyper *t, const HirBinder *binder);
static void binds_coded(HirTyper *t, XrHirDefId definition, const HirBinder *binder);
static void binds_comparisons(HirTyper *t, XrHirDefId definition, const HirBinder *binder);
static HirBinder member_binder(HirTyper *t, XrHirDefId member, XrHirTypeId receiver);
static HirBinder declaration_binder(HirTyper *t, XrHirDefId owner, XrHirTypeId type);
static bool asks_coding(HirTyper *t, XrHirSyntaxId bounds, bool decoded);
static XrHirTypeId value_type(HirTyper *t, XrHirDefId definition);

static bool healthy(const HirTyper *t) {
    return xr_hir_tree_healthy(t->tree);
}

static void fail(HirTyper *t, XrCompileResourceStatus status) {
    if (healthy(t))
        t->tree->status = status;
}

/* ---- Rows; an address lasts until the next append ---- */

static XrHirNode *node_at(HirTyper *t, XrHirId node) {
    return node && node <= HIR_COUNT(NODES) ? HIR_ROWS(NODES, XrHirNode) + node - 1 : &t->sink;
}

static XrHirDefinition *def_at(HirTyper *t, XrHirDefId definition) {
    return definition && definition <= HIR_COUNT(DEFINITIONS) ?
        HIR_ROWS(DEFINITIONS, XrHirDefinition) + definition - 1 : &t->absent;
}

static const XrHirTypeSyntax *syntax_at(HirTyper *t, XrHirSyntaxId syntax) {
    XR_DCHECK(syntax && syntax <= HIR_COUNT(TYPES), "a written type has a row");
    return HIR_ROWS(TYPES, XrHirTypeSyntax) + syntax - 1;
}

static const XrHirSignature *signature_of(HirTyper *t, XrHirDefId definition) {
    static const XrHirSignature none = {0};
    uint32_t row = def_at(t, definition)->signature;
    return row ? HIR_ROWS(SIGNATURES, XrHirSignature) + row - 1 : &none;
}

static XrHirId child_of(HirTyper *t, XrHirId node, uint32_t at) {
    const XrHirNode *row = node_at(t, node);
    return at < row->count ? HIR_ROWS(LINKS, XrHirId)[row->first + at] : 0;
}

static const char *text_at(HirTyper *t, XrHirTextId text) {
    return text ? HIR_ROWS(BYTES, char) + HIR_ROWS(TEXTS, XrHirText)[text - 1].offset : "";
}

static bool names(HirTyper *t, XrHirTextId text, const char *expected) {
    return !strcmp(text_at(t, text), expected);
}

static XrHirDefId subject_of(HirTyper *t, XrHirDefId definition) {
    return xr_hir_tree_subject(t->tree, definition);
}

static XrHirTypeId scalar(XrXirType type) {
    return xr_hir_type_id(type);
}

static bool is_scalar(XrHirTypeId type, XrXirType expected) {
    return type == xr_hir_type_id(expected);
}

/* Zeroed rows behind the `known` ones of an array that starts at row one. */
static void lengthen(HirTyper *t, void **rows, uint32_t known, uint32_t count, size_t size) {
    void *longer = NULL;
    if (healthy(t))
        fail(t, xr_compile_resources_calloc(t->tree->resources, (size_t)count + 1, size, &longer));
    if (!longer)
        return;
    if (*rows)
        memcpy(longer, *rows, ((size_t)known + 1) * size);
    xr_compile_resources_free(*rows);
    *rows = longer;
}

static void find_digits(HirTyper *t, uint32_t known);
static void find_writes(HirTyper *t, uint32_t m);

/* A rejected use may still ask for a selector. Never write a call to a
 * method the owner does not have. Its signature is checked with the body. */
static XrHirDefId written_hash(HirTyper *t, XrHirDefId owner) {
    const uint32_t hidden = XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED | XR_HIR_DEF_STATIC;
    for (XrHirDefId f = def_at(t, owner)->first; f; f = def_at(t, f)->next) {
        const XrHirDefinition *member = def_at(t, f);
        if (member->kind == XR_HIR_DEF_METHOD && !(member->flags & hidden) && names(t, member->name, "hash"))
            return f;
    }
    return 0;
}

static void request_hash(HirTyper *t, XrHirDefId owner) {
    if (t->forms[owner] & (1u << XR_HIR_LIBRARY_HASH)) return;
    t->forms[owner] |= 1u << XR_HIR_LIBRARY_HASH;
    if (xr_hir_tree_reserve(t->tree, (void **)&t->hashes, &t->hash_capacity,
            t->hash_count + 1, sizeof(*t->hashes)))
        t->hashes[t->hash_count++] = owner;
}

/* Make room for the modules that have come in, and read what they say of
 * themselves. */
static void receive_modules(HirTyper *t) {
    if (t->modules == HIR_COUNT(MODULES))
        return;
    xr_hir_tree_build_bodies(t->tree);
    uint32_t digits = t->digit_count, module = t->modules;
    lengthen(t, (void **)&t->states, t->definitions, HIR_COUNT(DEFINITIONS), sizeof(*t->states));
    lengthen(t, (void **)&t->forms, t->definitions, HIR_COUNT(DEFINITIONS), sizeof(*t->forms));
    lengthen(t, (void **)&t->last_write, t->definitions, HIR_COUNT(DEFINITIONS), sizeof(*t->last_write));
    lengthen(t, (void **)&t->constants, t->definitions, HIR_COUNT(DEFINITIONS), sizeof(*t->constants));
    lengthen(t, (void **)&t->initial_errors, t->definitions, HIR_COUNT(DEFINITIONS), sizeof(*t->initial_errors));
    lengthen(t, (void **)&t->written, t->types, HIR_COUNT(TYPES), sizeof(*t->written));
    lengthen(t, (void **)&t->digits, digits, HIR_COUNT(NODES), sizeof(*t->digits));
    if (!healthy(t))
        return;
    for (XrHirDefId d = t->definitions + 1; d <= HIR_COUNT(DEFINITIONS) && healthy(t); ++d) {
        const XrHirDefinition *row = def_at(t, d);
        if (row->kind == XR_HIR_DEF_FIELD && def_at(t, row->parent)->kind == XR_HIR_DEF_VARIANT)
            t->forms[def_at(t, row->parent)->parent] |= HIR_ENUM_PAYLOAD;
        if (row->kind != XR_HIR_DEF_CLASS && row->kind != XR_HIR_DEF_STRUCT && row->kind != XR_HIR_DEF_ENUM)
            continue;
        if (!(row->comparisons & XR_HIR_DERIVES_EQUAL) || !t->tree->input.write) continue;
        if (row->comparisons & XR_HIR_DERIVES_HASH) {
            request_hash(t, d);
            t->uses_hash = true;
        } else if (!written_hash(t, d)) continue;
        t->forms[d] |= HIR_BOUND_EQUAL | HIR_HASH_EQUAL;
        t->bound_comparisons = true;
    }
    t->definitions = HIR_COUNT(DEFINITIONS);
    t->types = HIR_COUNT(TYPES);
    t->digit_count = HIR_COUNT(NODES);
    t->modules = HIR_COUNT(MODULES);
    find_digits(t, digits);
    for (; module < t->modules && healthy(t); ++module)
        find_writes(t, module);
}

/* A definition of a name that every program can use, in the module being read.
 * A type that belongs to another one has the name of that in front. */
static XrHirDefId library_definition(HirTyper *t, const char *name) {
    const char *dot = strchr(name, '.');
    const size_t length = dot ? (size_t)(dot - name) : strlen(name);
    XrHirDefId found = xr_hir_tree_library(t->tree, t->here.module, 0, xr_hir_tree_intern(t->tree, name, length), true);
    if (found && dot)
        found = xr_hir_tree_library(t->tree, t->here.module, found, xr_hir_tree_intern(t->tree, dot + 1, strlen(dot + 1)), true);
    receive_modules(t);
    return found;
}

static XrHirTypeId set_type(HirTyper *t, XrHirId node, XrHirTypeId type) {
    node_at(t, node)->type = type;
    return type;
}

#include "xhir_tree_infer_constant.inc.c"
#include "xhir_tree_infer_types.inc.c"
#include "xhir_tree_calls.inc.c"
#include "xhir_tree_infer_interface.inc.c"
#include "xhir_tree_infer_convert.inc.c"
#include "xhir_tree_infer_flow.inc.c"
#include "xhir_tree_infer_written.inc.c"
#include "xhir_tree_infer_encode.inc.c"
#include "xhir_tree_infer_decode.inc.c"
#include "xhir_tree_infer_compare.inc.c"
#include "xhir_tree_infer_shown.inc.c"
#include "xhir_tree_infer_values.inc.c"
#include "xhir_tree_infer_pieces.inc.c"
#include "xhir_tree_infer_members.inc.c"
#include "xhir_tree_infer_expression.inc.c"
#include "xhir_tree_infer_statement.inc.c"
#include "xhir_tree_infer_declared.inc.c"

XR_FUNC XrCompileResourceStatus xr_hir_tree_infer(XrHirTree *tree, XrCompileRequestControl *control) {
    if (!xr_hir_tree_healthy(tree))
        return tree->status;
    HirTyper typer = {.tree = tree, .control = control};
    HirTyper *t = &typer;
    receive_modules(t);
    /* Reading one module can bring in another. */
    for (uint32_t m = 0; m < HIR_COUNT(MODULES) && healthy(t);) {
        if (t->comparison_parameters < t->definitions) infer_comparison_parameters(t);
        infer_module(t, m++);
        if (m == HIR_COUNT(MODULES)) {
            write_shown(t);
            write_coders(t);
            write_bound_comparisons(t);
            write_hashes(t);
            if (m == HIR_COUNT(MODULES) && tree->input.describe)
                keep_written_types(t);
        }
    }
    xr_compile_resources_free(t->states);
    xr_compile_resources_free(t->written);
    xr_compile_resources_free(t->constants);
    xr_compile_resources_free(t->initial_errors);
    xr_compile_resources_free(t->forms);
    xr_compile_resources_free(t->enum_text);
    xr_compile_resources_free(t->hashes);
    xr_compile_resources_free(t->compared);
    xr_compile_resources_free(t->comparisons);
    xr_compile_resources_free(t->field_comparisons);
    xr_compile_resources_free(t->digits);
    xr_compile_resources_free(t->arithmetic);
    xr_compile_resources_free(t->operators);
    xr_compile_resources_free(t->writes);
    xr_compile_resources_free(t->last_write);
    xr_compile_resources_free(t->facts);
    xr_compile_resources_free(t->pieces);
    xr_compile_resources_free(t->named);
    xr_compile_resources_free(t->fields);
    xr_compile_resources_free(t->coded);
    xr_compile_resources_free(t->shapes);
    if (healthy(t)) {
        xr_hir_tree_publish(tree);
        xr_hir_tree_mark_lent(tree);
    }
    return tree->status;
}
