/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_storage_kept_captures.inc.c - Captured functions that a run closure keeps
 *
 * KEY CONCEPT:
 *   A closure may keep a function that its caller put into a captured name. The
 *   function brings along the variables that it captured itself, and these
 *   belong to the caller. Only the caller can name them, so each call that runs
 *   the closure publishes them there, under the condition that the closure keeps
 *   the function. A caller that is a closure may again have captured it.
 */

/* The row of a captured function, or of what a captured variable held at the
 * start, that FUNCTION may keep. */
static uint32_t storage_kept_capture(XirStorageFlow *flow, uint32_t function, uint32_t parameter,
                                     bool contents) {
    StorageFunction *row = &flow->rows[function];
    for (uint32_t k = row->kept; k != UINT32_MAX; k = flow->kept[k].next)
        if (flow->kept[k].parameter == parameter && flow->kept[k].contents == contents)
            return k;
    if (!storage_reserve(flow, (void **) &flow->kept, flow->kept_count, &flow->kept_capacity,
                         sizeof(*flow->kept)))
        return UINT32_MAX;
    uint32_t index = flow->kept_count++;
    flow->kept[index] = (StorageKeptCapture) {.function = function,
                                              .parameter = parameter,
                                              .next = row->kept,
                                              .exposure = UINT32_MAX,
                                              .contents = contents};
    row->kept = index;
    return index;
}

/* The exposure value in FUNCTION that EVENT depends on. */
static uint32_t storage_publication_condition(XirStorageFlow *flow, uint32_t function,
                                              StoragePublication event) {
    if (event.condition == STORAGE_WHEN_EXPOSED)
        return storage_contents_point(flow, function, event.condition_point, event.condition_handle,
                                      event.condition_kind, XIR_STORAGE_EXPOSURE);
    StorageKeptCapture kept = flow->kept[event.condition_handle];
    uint32_t application = flow->sites[event.condition_point].applications[0];
    uint32_t value = storage_aux(flow, function);
    if (value == UINT32_MAX ||
        !storage_cross(flow, (XirStorageCrossFlow) {kept.function, kept.exposure, function, value,
                                                    application, XIR_STORAGE_EXPOSURE, false}))
        return UINT32_MAX;
    return value;
}

/* What the call SITE finds in the captured name that the closure keeps. */
static XrXirStatus storage_kept_actual(XirStorageFlow *flow, const XirExecutionSite *site,
                                       StorageKeptCapture kept, XirStorageValuePoint *point) {
    XirExecutionArgument actual = {0};
    XrXirStatus status = storage_passed_capture(flow, site, kept.parameter, &actual);
    if (status != XR_XIR_OK)
        return status;
    uint32_t value = actual.value;
    if (actual.cell != kept.contents)
        return XR_XIR_BAD_STRUCTURE;
    if (kept.contents)
        value = site->kind == XIR_EXECUTION_PASSED_RUN
                    ? storage_passed_contents(flow, site, value, XIR_STORAGE_CONTENTS)
                    : storage_call_input(flow, site, value);
    if (value == UINT32_MAX)
        return flow->status;
    *point = (XirStorageValuePoint) {site->function,
                                     site->instruction,
                                     {site->function, value, XIR_EXECUTION_CURRENT_ENVIRONMENT},
                                     XIR_STORAGE_BEFORE};
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_storage_flow_expose_kept_captures(XirStorageFlow *flow,
                                                          XirStorageValuePoint *pending) {
    if (!flow || !pending || flow->exposure_started)
        return XR_XIR_BAD_STRUCTURE;
    flow->request_remainder = 0;
    bool complete = true;
    uint32_t known;
    do {
        known = flow->kept_count;
        for (uint32_t s = 0; known && s < flow->site_count && storage_step(flow); ++s) {
            StorageExecution record = flow->sites[s];
            if (!record.active || record.applications[0] == UINT32_MAX ||
                storage_environment_site(&record.site))
                continue;
            for (uint32_t k = flow->rows[record.site.declaration].kept;
                 k != UINT32_MAX && storage_step(flow); k = flow->kept[k].next) {
                StorageKeptCapture kept = flow->kept[k];
                if (kept.parameter >= record.site.capture_count)
                    continue;
                XirStorageValuePoint point = {.function = record.site.function,
                                              .instruction = record.site.instruction};
                XrXirStatus status = storage_kept_actual(flow, &record.site, kept, &point);
                if (status == XR_XIR_OK)
                    status = storage_publish_value(
                        flow, &point,
                        (StoragePublication) {.condition = STORAGE_WHEN_KEPT,
                                              .condition_point = s,
                                              .condition_handle = k});
                if (status == XR_XIR_UNRESOLVED && flow->status == XR_XIR_OK) {
                    if (complete)
                        *pending = point;
                    complete = false;
                } else if (status != XR_XIR_OK)
                    return flow->status = status;
            }
        }
    } while (flow->status == XR_XIR_OK && flow->kept_count != known);
    if (flow->status != XR_XIR_OK)
        return flow->status;
    return complete ? XR_XIR_OK : XR_XIR_UNRESOLVED;
}
