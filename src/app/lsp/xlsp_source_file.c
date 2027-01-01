/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_file.c - Read the file of a module and compare it with the program
 */
#include "xlsp_source_file.h"
#include "xlsp_source_query.h"
#include "../../os/os_fs.h"
#include "../../module/xmodule_fingerprint.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

static XrXirStatus file_io(XrOsIoStatus status) {
    switch (status) {
    case XR_OS_IO_OK: return XR_XIR_OK;
    case XR_OS_IO_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_OS_IO_CANCELLED: return XR_XIR_CANCELLED;
    case XR_OS_IO_DEADLINE: return XR_XIR_DEADLINE;
    case XR_OS_IO_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    case XR_OS_IO_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    default: return XR_XIR_IO;
    }
}
static XrXirStatus file_text(XrCompileResources *resources, const XrXirSourceQueryModule *module, XlspSourceFile *file) {
    const XrOsIoPolicy policy = xr_compile_io_policy(resources);
    uint8_t *bytes = NULL;
    XrXirStatus status = file_io(
        xr_os_io_read_regular_file(&policy, module->path, XLSP_SOURCE_MAXIMUM_FILE_BYTES, &bytes, &file->length));
    if (status == XR_XIR_OK && memchr(bytes, 0, file->length)) status = XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(xr_compile_resources_alloc(resources, file->length + 1, (void **)&file->text));
    if (status == XR_XIR_OK) {
        memcpy(file->text, bytes, file->length);
        file->text[file->length] = '\0';
        XrFingerprint read;
        xr_module_source_fingerprint(file->text, &read);
        if (memcmp(&read, &module->fingerprint, sizeof(read))) status = XR_XIR_UNRESOLVED;
    }
    xr_compile_resources_free(bytes);
    return status;
}
XR_FUNC XrXirStatus xlsp_source_file_read(XrCompileResources *resources, const XrXirSourceQueryModule *module,
    XlspSourceFile *output) {
    XlspSourceFile file = {0};
    if (!module->path) return XR_XIR_UNRESOLVED;
    XrXirStatus status = file_text(resources, module, &file);
    if (status == XR_XIR_OK) status = xlsp_index_file_uri(resources, module->path, &file.uri);
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(xlsp_source_lines_new(resources, file.text, file.length, &file.lines));
    if (status == XR_XIR_OK) *output = file;
    else xlsp_source_file_free(&file);
    return status;
}
XR_FUNC void xlsp_source_file_free(XlspSourceFile *file) {
    xlsp_source_lines_free(file->lines);
    xr_compile_resources_free(file->uri);
    xr_compile_resources_free(file->text);
    *file = (XlspSourceFile){0};
}
