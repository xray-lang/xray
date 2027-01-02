/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_module_interface.h - Source-owned fingerprints for checked module interfaces
 */
#ifndef XXIR_MODULE_INTERFACE_H
#define XXIR_MODULE_INTERFACE_H

#include "xxir_source.h"
struct XrModuleGraph;
struct XrHirTreeView;
struct XrHirNode;

/* Uses the normal Source operation, including optional editor overlays. The
 * canonical name must select a file parsed by that operation. On success the
 * fingerprint covers exported enums and structs including recursive
 * declarations, derived comparisons and hashes, JSON derivation on structs,
 * prelude Stringable conformance, ordered fields and payloads, public constructors,
 * externally selectable field defaults, parameter defaults, public methods and functions,
 * direct Slice lenders, synchronous callback loans and suspension contracts.
 * Ordinary generic functions can transfer whole type parameters by move
 * and return one directly. A library @by_type root can also read one.
 * Their constraints must be built-in markers. The compiler-generated
 * prelude is identified by its exact source and target.
 * An unsupported declaration or obligation leaves output
 * untouched. The fingerprint alone grants no reuse or execution. */
XR_FUNC XrXirStatus xir_source_module_interface(const XrXirSourceRequest *,
    const XrModuleOverlayInput *, size_t, const char *canonical, XrFingerprint *output,
    XrXirSourceDiagnostic *);

/* Evidence for distinct script and standard library source modules in caller
 * order, from one check. Every direct dependency must have a supported interface.
 * Publish all results together or preserve output. Each input covers the
 * exact source and resolved direct interfaces. It is not an executable cache
 * key: it grants no reuse, linkage or authority over the dependency graph. */
typedef struct XirModuleInputs {
    XrFingerprint surface;
    XrFingerprint input;
} XirModuleInputs;
XR_FUNC XrXirStatus xir_source_module_inputs(const XrXirSourceRequest *,
    const XrModuleOverlayInput *, size_t, const char *const *canonical, size_t module_count,
    XirModuleInputs *output,
    XrXirSourceDiagnostic *);

struct SourceContext;
/* The checked nominal index belongs to this Source operation. A library
 * record without the corresponding declaration cannot certify its syntax. */
typedef struct XirInterfaceNominal {
    uint32_t module;
    XrXirType type;
    bool simple;
    const struct XrHirNode *node;
} XirInterfaceNominal;
XR_FUNC XirInterfaceNominal xir_source_interface_nominal(const struct SourceContext *, uint32_t declaration);
/* A free function has exactly its written binders, even when its
 * parameters and result mention none of them. */
XR_FUNC bool xir_source_interface_binders(const struct SourceContext *, uint32_t function, uint32_t count);
/* The field that produced this helper, borrowed from the same HIR tree. */
XR_FUNC const struct XrHirNode *xir_source_interface_field(const struct SourceContext *,
    uint32_t declaration, uint32_t function);
/* Position counts written parameters only. A receiver has no default.
 * An omitted callback either binds its selected target at a normal call
 * or keeps the fixed bound already recorded in the formal type. */
XR_FUNC bool xir_source_interface_argument(const struct SourceContext *, uint32_t function,
    uint32_t position, const XrXirDefaultBinding *, bool *binds_callback);

/* Source calls this before retiring the graph and the program tree from the same check. */
XR_FUNC XrXirStatus xir_module_interface_project(const struct XrModuleGraph *, const struct XrHirTreeView *,
    const struct SourceContext *, const XrXirArtifact *,
    const char *const *canonical, size_t module_count, bool dependencies, XirModuleInputs *scratch);

#endif // XXIR_MODULE_INTERFACE_H
