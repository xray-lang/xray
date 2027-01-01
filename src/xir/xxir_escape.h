/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XXIR_ESCAPE_H
#define XXIR_ESCAPE_H
#include "xxir.h"
#include "xxir_storage_flow.h"

/* Parameter spellings are synchronous declaration borrows. No AST or caller
 * storage survives the analysis. Each table is NULL or has one row for every
 * parameter, hidden captures and receivers included, while environment roles
 * come from declaration identities. A parameter without a spelling has a NULL
 * name. `captures` tells what each capture is. A closure with one that is not
 * free ends with the call, like one that captures a view. With the variable of
 * a `for` head it ends with the turn, so nothing outside of the loop keeps it. */
typedef enum XrXirEscapeCapture {
    XR_XIR_ESCAPE_CAPTURE_FREE, /* the closure can have a copy of it */
    XR_XIR_ESCAPE_CAPTURE_LENT, /* it belongs to a caller of the function around the closure */
    XR_XIR_ESCAPE_CAPTURE_ONCE, /* nothing says that there may be two of it */
    XR_XIR_ESCAPE_CAPTURE_MOVED, /* a name whose value the function around the closure gives away */
    XR_XIR_ESCAPE_CAPTURE_TURN   /* the head of a `for` declares it and the next turn changes it */
} XrXirEscapeCapture;
/* The object that a method value takes along as its first capture. The same
 * method is a value in many places, so the instruction that makes the value
 * tells what its object is, and not the method. */
typedef struct XrXirEscapeObject {
    const char *name; /* what the object is reached through, or NULL */
    uint32_t instruction;
    uint8_t capture; /* XrXirEscapeCapture */
} XrXirEscapeObject;
typedef struct XrXirEscapeDeclaration {
    const char *const *names;
    const uint8_t *captures; /* XrXirEscapeCapture */
    const char *given; /* A variable of the script that the function uses and some `move` empties, or NULL. */
    const XrXirEscapeObject *objects; /* of the method values made here, in the order of the instructions */
    uint32_t object_count;
    const uint32_t *turns; /* By instruction: how many loops stand around it. NULL without a closure that ends with a turn. */
} XrXirEscapeDeclaration;

typedef struct XrXirEscapeDiagnostic {
    uint32_t code, function, instruction;
    char message[512];
} XrXirEscapeDiagnostic;

typedef struct XrXirEscapeFacts XrXirEscapeFacts;
typedef struct XrXirEscapeBuilder XrXirEscapeBuilder;

/* Writes why a function value that uses a value of `type` cannot get out
 * through `reason`, with the code in front, which is also the result. */
XR_FUNC uint32_t xr_xir_escape_capture_text(const XrXirTypes *types, XrXirType type, uint8_t capture,
    const char *name, const char *reason, char *text, size_t capacity);

/* Declaration spellings are copied. Body operands are a synchronous borrow
 * through the final observer, and every instruction is submitted once. */
XR_FUNC XrXirStatus xr_xir_escape_builder_new(const XrXirCompileContext *, const XrXirModule *,
    const XrXirEscapeDeclaration *, XrCompileRequestControl *, XrXirEscapeBuilder **);
XR_FUNC XrXirStatus xr_xir_escape_builder_observe(XrXirEscapeBuilder *, uint32_t, uint32_t,
    const XrXirInstruction *);
XR_FUNC void xr_xir_escape_builder_free(XrXirEscapeBuilder *);
/* Non-final rounds register numeric requests without freezing exposure. The
 * shared owner refreshes newly produced storage facts before the final round.
 * Unclosed requests remain owned obligations. Finish reads only numbers and
 * immediately rejects proven restriction violations. */
XR_FUNC XrXirStatus xr_xir_escape_builder_prepare_points(XrXirEscapeBuilder *, XirStorageFlow *,
    const XirExecutionOwner *, bool, bool *);
XR_FUNC XrXirStatus xr_xir_escape_builder_finish(XrXirEscapeBuilder *, XirStorageFlow *,
    const XirExecutionOwner *, XrXirEscapeDiagnostic *, XrXirEscapeFacts **);
XR_FUNC XrXirStatus xr_xir_escape_facts_view(const XrXirEscapeFacts *, XirRestrictionView *);

XR_FUNC void xr_xir_escape_facts_free(XrXirEscapeFacts *);
XR_FUNC XrXirStatus xr_xir_escape_function_match(const XrXirFunction *, const XrXirFunction *, const char **);
XR_FUNC XrXirStatus xr_xir_escape_callable_match(const XrXirFunction *, uint32_t,
    const XrXirTypeNode *, const char **);
#endif // XXIR_ESCAPE_H
