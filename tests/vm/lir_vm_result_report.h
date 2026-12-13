/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_vm_result_report.h - Report a live owned scalar VM result
 *
 * KEY CONCEPT:
 *   Diagnostic formatting runs after the execution boundary has returned.
 */
#ifndef LIR_VM_RESULT_REPORT_H
#define LIR_VM_RESULT_REPORT_H
#include "vm/register/xrbc.h"

static int lir_vm_result_report(const XrRbcOutcome *outcome, XrRbcStatus status) {
    if (status == XR_RBC_OK) return 0;
    const XrtLocationOwner *locations;
    XrXirValueStatus value_status;
    uint32_t source_id;
    if (xr_rbc_outcome_value_failure(outcome, &value_status, &source_id, &locations)) {
        xrt_value_failure_report(value_status, xrt_locations_get(locations, source_id));
    } else fprintf(stderr, "lir_vm_run: execution failed (%u)\n", (unsigned)status);
    return 1;
}
#endif // LIR_VM_RESULT_REPORT_H
