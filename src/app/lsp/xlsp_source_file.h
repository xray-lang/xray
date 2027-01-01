/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_file.h - The file of a module that the editor has not open
 */
#ifndef XLSP_SOURCE_FILE_H
#define XLSP_SOURCE_FILE_H
#include "xlsp_source_lines.h"
#include "../../xir/xxir_source_query.h"

typedef struct XlspSourceFile {
    char *uri, *text;
    size_t length;
    XlspSourceLines *lines;
} XlspSourceFile;
/* UNRESOLVED when the file is no longer what the program was made from, and its
 * places are not those of the program. Failure leaves the file empty. */
XR_FUNC XrXirStatus xlsp_source_file_read(XrCompileResources *, const XrXirSourceQueryModule *, XlspSourceFile *);
XR_FUNC void xlsp_source_file_free(XlspSourceFile *);
/* One file that cannot be read hides only its own places. */
static inline bool xlsp_source_file_unusable(XrXirStatus status) {
    return status == XR_XIR_IO || status == XR_XIR_UNRESOLVED || status == XR_XIR_BAD_STRUCTURE;
}
#endif // XLSP_SOURCE_FILE_H
