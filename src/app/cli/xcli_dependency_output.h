/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_dependency_output.h - The dependency reports: a list for people and JSON
 */
#ifndef XCLI_DEPENDENCY_OUTPUT_H
#define XCLI_DEPENDENCY_OUTPUT_H
#include "../../xir/xxir_source_dependencies.h"
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
/* Preserve UTF-8 bytes while escaping every JSON control byte. */
static void fprint_json_string(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        switch (*p) {
        case '"': fputs("\\\"", f); break;
        case '\\': fputs("\\\\", f); break;
        case '\b': fputs("\\b", f); break;
        case '\f': fputs("\\f", f); break;
        case '\n': fputs("\\n", f); break;
        case '\r': fputs("\\r", f); break;
        case '\t': fputs("\\t", f); break;
        default:
            if (*p < 0x20) fprintf(f, "\\u%04x", (unsigned)*p);
            else fputc(*p, f);
            break;
        }
    }
    fputc('"', f);
}

typedef enum {
    OUTPUT_LIST,
    OUTPUT_JSON
} OutputFormat;

/* The entry is not a dependency of itself. A library module made of several files has one
 * name, which is reported once. */
static bool deps_reported(const XrXirSourceDependencies *bundle, uint32_t index, XrXirSourceDependencyKind kind) {
    const XrXirSourceDependency *row = &bundle->entries[index];
    if (row->kind != kind || index == bundle->entry) return false;
    if (kind == XR_XIR_DEPENDENCY_STDLIB)
        for (uint32_t i = 0; i < index; i++)
            if (bundle->entries[i].kind == kind && !strcmp(bundle->entries[i].path, row->path)) return false;
    return true;
}

static bool deps_list_section(FILE *out, const XrXirSourceDependencies *bundle, XrXirSourceDependencyKind kind,
    const char *title) {
    bool any = false;
    for (uint32_t i = 0; i < bundle->count; i++) {
        if (!deps_reported(bundle, i, kind)) continue;
        if (!any) fprintf(out, "# %s\n", title);
        any = true;
        fprintf(out, "%s\n", bundle->entries[i].path);
    }
    return any;
}

static void deps_json_array(FILE *out, const XrXirSourceDependencies *bundle, XrXirSourceDependencyKind kind,
    const char *name) {
    bool any = false;
    fprintf(out, "  \"%s\": [", name);
    for (uint32_t i = 0; i < bundle->count; i++) {
        if (!deps_reported(bundle, i, kind)) continue;
        if (any) fputs(", ", out);
        any = true;
        fprint_json_string(out, bundle->entries[i].path);
    }
    fputc(']', out);
}

static bool deps_emit(FILE *out, const XrXirSourceDependencies *bundle, OutputFormat format) {
    if (!out || !bundle || (unsigned)format > OUTPUT_JSON) return false;
    if (format == OUTPUT_JSON) {
        fputs("{\n  \"entry\": ", out);
        fprint_json_string(out, bundle->entry_path);
        fputs(",\n", out);
        deps_json_array(out, bundle, XR_XIR_DEPENDENCY_STDLIB, "stdlib");
        fputs(",\n", out);
        deps_json_array(out, bundle, XR_XIR_DEPENDENCY_PACKAGE, "packages");
        fputs(",\n", out);
        deps_json_array(out, bundle, XR_XIR_DEPENDENCY_FILE, "local_modules");
        fputs("\n}\n", out);
    } else {
        bool any = deps_list_section(out, bundle, XR_XIR_DEPENDENCY_STDLIB, "Stdlib");
        any |= deps_list_section(out, bundle, XR_XIR_DEPENDENCY_PACKAGE, "Third-party packages");
        any |= deps_list_section(out, bundle, XR_XIR_DEPENDENCY_FILE, "Local modules");
        if (!any) fputs("# No dependencies\n", out);
    }
    return ferror(out) == 0;
}
#endif // XCLI_DEPENDENCY_OUTPUT_H
