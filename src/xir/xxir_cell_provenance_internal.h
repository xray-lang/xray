/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_cell_provenance_internal.h - Owned finite cell origin and scope proofs
 *
 * KEY CONCEPT:
 *   Actual producer and capture edges establish ownership; types never do.
 */
#ifndef XXIR_CELL_PROVENANCE_INTERNAL_H
#define XXIR_CELL_PROVENANCE_INTERNAL_H
#include "xxir.h"
#include "xxir_metadata_domain_internal.h"
#include "xxir_class_method_internal.h"
#include "xxir_lifetime.h"

#define XR_XIR_CELL_ORIGIN_OWNED 1u
#define XR_XIR_CELL_ORIGIN_SCOPED 2u
#define XR_XIR_CELL_ORIGIN_MODULE 4u
#define XR_XIR_CELL_ORIGIN_UNKNOWN 8u
/* An authenticated scoped owner can retain an unresolved execution origin. */
#define XR_XIR_CELL_ORIGIN_ROOT_UNRESOLVED 16u
/* Where a reference to a root of this class comes from. What an object or a
 * caller lends is only there for a call. */
static inline uint8_t xir_cell_lifetime_origin(XrXirLifetime lifetime) {
    return (uint8_t)(lifetime == XR_XIR_LIFETIME_ACTIVATION ? XR_XIR_CELL_ORIGIN_OWNED :
        lifetime == XR_XIR_LIFETIME_STATIC ? XR_XIR_CELL_ORIGIN_MODULE : XR_XIR_CELL_ORIGIN_SCOPED);
}
#define XR_XIR_CELL_ACCESS_ROOT 1u
#define XR_XIR_CELL_ACCESS_UNKNOWN 2u
typedef enum XrXirCellProofRole {
    XR_XIR_CELL_PROOF_UNKNOWN, XR_XIR_CELL_PROOF_OWNED_CAPTURE,
    XR_XIR_CELL_PROOF_SCOPED_REF,
    /* A physical environment input retains its symbolic borrow owner. */
    XR_XIR_CELL_PROOF_SCOPED_CAPTURE
} XrXirCellProofRole;
typedef struct XrXirCellProvenance XrXirCellProvenance;
typedef struct XrXirCellProofBodyHead {
    const XrXirType *parameters;
    uint32_t parameter_count;
    XrXirType result;
    uint32_t instruction_count;
    const uint32_t *operands;
    uint32_t operand_count;
} XrXirCellProofBodyHead;
typedef struct XrXirCellProofInstructionShape {
    XrXirOp op;
    XrXirType type;
} XrXirCellProofInstructionShape;
/* A construction-local stream cursor contains no permission or completed
 * proof. Its owner validates every preceding canonical run before advancing. */
typedef struct XrXirCellProofSpanCursor {
    uint32_t function,next,run;
    XrXirCellProofInstructionShape shape;
} XrXirCellProofSpanCursor;

/* This cursor belongs to one complete physical walk. It contains numeric
 * positions only; no borrowed reference or permission survives the request. */
typedef struct XrXirCellProofRunCursor {
    uint32_t function,next,run;
} XrXirCellProofRunCursor;
typedef struct XrXirCellProofRun {
    uint32_t first,count,varying;
    XrXirInstruction operation;
} XrXirCellProofRun;

/* This metadata view grants no body admission. Ordinary callbacks read one
 * complete generation. The optional span reader consumes only its owner's
 * unpublished construction prefix; the builder checks the real complete head
 * and canonical EOF before publication. The complete range reader is independent of this prefix. All requests charge the live ledger. */
typedef struct XrXirCellProofBodyRead XrXirCellProofBodyRead;
struct XrXirCellProofBodyRead {
    XirMetadataDomain domain;
    XrCompileResources *resources;
    const void *owner;
    XrXirStatus (*head)(const XrXirCompileContext *,const void *,uint32_t,XrXirCellProofBodyHead *);
    /* The returned row lives only in this call: genuine raw storage returns its
     * actual row; owned storage decodes into the caller-provided stack. */
    XrXirStatus (*instruction)(const XrXirCompileContext *,const void *,uint32_t,uint32_t,
        XrXirInstruction *,const XrXirInstruction **);
    XrXirStatus (*type)(const XrXirCompileContext *,const void *,uint32_t,uint32_t,XrXirType *);
    XrXirStatus (*shape)(const XrXirCompileContext *,const void *,uint32_t,uint32_t,XrXirCellProofInstructionShape *);
    XrXirStatus (*span)(const XrXirCompileContext *,const void *,uint32_t,uint32_t,uint32_t,XrXirCellProofSpanCursor *);
    /* Complete owned runs retain every physical word in the canonical codec.
     * The callback reads the actual first row, never a semantic permission. */
    XrXirStatus (*range)(const XrXirCompileContext *,const XrXirCellProofBodyRead *,
        XrXirCellProofRunCursor *,XrXirCellProofRun *);
    /* A row of the current complete range is decoded afresh. The numeric
     * cursor selects storage only; the provider rechecks the actual run. */
    XrXirStatus (*range_row)(const XrXirCompileContext *,const XrXirCellProofBodyRead *,
        const XrXirCellProofRunCursor *,uint32_t,uint32_t,XrXirInstruction *);
    /* Shape reads share the same current owner and complete range checks. */
    XrXirStatus (*range_shape)(const XrXirCompileContext *,const XrXirCellProofBodyRead *,
        const XrXirCellProofRunCursor *,uint32_t,uint32_t,XrXirCellProofInstructionShape *);
    /* Synchronous headers from this same complete owner establish the actual
     * method candidate set. No callback result grants execution or Cell origin. */
    XrXirStatus (*method_candidates)(const XrXirCompileContext *,const void *,XirClassMethodIndex *,uint32_t,uint32_t,
        XirClassMethodVisitor,void *);
};

typedef struct XrXirCellClassRoot {
    uint32_t place,value;
} XrXirCellClassRoot;
/* Requires full structural/type/SSA/initialization checks; does not re-enter them.
 * Output owns all facts and never borrows the module, declarations or context. */
XR_FUNC XrXirStatus xr_xir_compile_cell_provenance_verified(const XrXirCompileContext *context,
    const XrXirModule *module, XrXirCellProvenance **output, XrXirDiagnostic *diagnostic);
XR_FUNC void xr_xir_compile_cell_provenance_free(XrXirCellProvenance *proof);
XR_FUNC uint32_t xr_xir_cell_provenance_origin(const XrXirCellProvenance *proof,
    uint32_t function, uint32_t value);
XR_FUNC XrXirCellProofRole xr_xir_cell_provenance_role(const XrXirCellProvenance *proof,
    uint32_t function, uint32_t parameter);
#endif // XXIR_CELL_PROVENANCE_INTERNAL_H
