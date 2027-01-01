/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_lines.h - Places in a text, as the compiler and the protocol name them
 *
 * KEY CONCEPT:
 *   The compiler counts lines and bytes from one; only a line feed ends a line.
 *   The protocol counts lines and UTF-16 units from zero; a lone carriage
 *   return ends a line too. The table makes each conversion cost one line
 *   instead of the whole text before it.
 */
#ifndef XLSP_SOURCE_LINES_H
#define XLSP_SOURCE_LINES_H
#include "xlsp_types.h"
#include "../../base/xcompile_resources.h"
#include "../../xir/xxir.h"

typedef struct XlspSourceLines XlspSourceLines;
typedef struct XlspSourceCursor {
    int line, column;
    size_t offset;
} XlspSourceCursor;

// The table borrows the text. NULL may be freed.
XR_FUNC XrCompileResourceStatus xlsp_source_lines_new(XrCompileResources *resources, const char *text, size_t length, XlspSourceLines **output);
XR_FUNC void xlsp_source_lines_free(XlspSourceLines *lines);
// A place of the compiler must exist. Failure leaves the output as it was.
XR_FUNC XrXirStatus xlsp_source_lines_position(const XlspSourceLines *lines, int line, int column, XrLspPosition *output);
XR_FUNC XrXirStatus xlsp_source_lines_offset(const XlspSourceLines *lines, int line, int column, size_t *output);
// A client may name a place behind the end of a line or of the text, which then
// means that end. Half of a surrogate pair is no place.
XR_FUNC XrXirStatus xlsp_source_lines_cursor(const XlspSourceLines *lines, XrLspPosition position, XlspSourceCursor *output);
// The same, but the end of a name belongs to the name: an editor asks about a
// word when the caret stands behind it as well.
XR_FUNC XrXirStatus xlsp_source_lines_name(const XlspSourceLines *lines, XrLspPosition position, XlspSourceCursor *output);
// The bytes of a name in the language, which may have any character outside ASCII.
static inline bool xlsp_source_name_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
        (unsigned char)c >= 0x80;
}
#endif  // XLSP_SOURCE_LINES_H
