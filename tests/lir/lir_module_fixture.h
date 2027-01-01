/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_module_fixture.h - Modules, types and ownership plans that tests build by hand
 */
#ifndef LIR_MODULE_FIXTURE_H
#define LIR_MODULE_FIXTURE_H
#include "base/xchecks.h"
#include "lir/xlir_array.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_internal.h"
#include "lir/xlir_ownership.h"
#include "lir/xlir_rebuild_internal.h"
#include "lir/xlir_verify.h"
#include <string.h>

/* An empty module with the operations of Arrays. */
static inline XrLirStatus lir_array_module(XrLirModule **output) {
    XrLirModule *m = NULL;
    XrLirStatus status = xr_lir_module_create(NULL, &m);
    if (status == XR_LIR_OK) status = xr_lir_array_catalog_install(m);
    if (status == XR_LIR_OK) *output = m;
    else xr_lir_module_destroy(m);
    return status;
}

static inline XrLirStatus lir_tuple_i64(XrLirModule *m, uint32_t count, XrLirType *output) {
    XrLirRecordField fields[24] = {{0}};
    XR_CHECK(count <= sizeof(fields) / sizeof(*fields), "a test tuple is short");
    for (uint32_t f = 0; f < count; ++f) fields[f].type = XR_LIR_I64;
    return xr_lir_tuple_type(m, fields, count, output);
}

/* A whole copy that changes nothing, in the shape of the other transforms. */
static inline XrLirStatus lir_module_copy(const XrLirModule *input, XrLirModule **output) {
    return xr_lir_internal_copy(input, output, NULL);
}

/* The ownership events of all functions of a verified module. */
static inline XrLirStatus lir_ownership_plan(const XrLirOwnershipRequest *request,
    XrLirOwnershipPlan **output, XrLirDiagnostic *d) {
    if (d) memset(d, 0, sizeof(*d));
    XrLirStatus status = xr_lir_verify(request->module, d);
    return status == XR_LIR_OK ? xr_lir_internal_ownership_collect(request, NULL, 0, output, d) : status;
}

static inline uint32_t lir_ownership_fact_count(const XrLirOwnershipPlan *plan) {
    uint32_t count = 0;
    XrLirOwnershipFact fact;
    while (xr_lir_ownership_fact_at(plan, count, &fact) == XR_LIR_OK) ++count;
    return count;
}
#endif // LIR_MODULE_FIXTURE_H
