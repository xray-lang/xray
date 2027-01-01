/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_settings.h - Validated scalar configuration notifications
 *
 * KEY CONCEPT:
 *   An independent scalar patch owns no JSON or configuration pointers.
 *   The patch pins its memory owner after the input JSON retires.
 */
#ifndef XLSP_SOURCE_SETTINGS_H
#define XLSP_SOURCE_SETTINGS_H
#include "xlsp_server.h"
#include "../../xir/xxir.h"

typedef struct XlspSourceSettings XlspSourceSettings;
/* Caller excludes DOM mutation. Failure preserves output. Missing xray settings
 * return UNRESOLVED. Unknown fields are ignored; known duplicates/types/ranges
 * are rejected. An empty output receives an owner that pins the original ledger
 * after the DOM and external ledger lease die. No JSON pointers are retained. */
XR_FUNC XrXirStatus xlsp_source_settings_read(XrCompileResources *, const XrJsonValue *, XlspSourceSettings **);
XR_FUNC void xlsp_source_settings_free(XlspSourceSettings *);
/* The notification names everything that the editor has a wish for. Whatever it
 * leaves out is as the project says. */
XR_FUNC void xlsp_source_settings_apply(const XlspSourceSettings *patch, const XlspConfig *project,
    XlspConfig *config);
#endif // XLSP_SOURCE_SETTINGS_H
