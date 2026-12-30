/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * tree_source.h - Build the program tree of a short text
 */
#ifndef TREE_SOURCE_H
#define TREE_SOURCE_H

#include "../../test_framework.h"
#include "frontend/parser/xast_api.h"
#include "frontend/parser/xparse.h"
#include "hir/xhir_comparison.h"
#include "hir/xhir_tree.h"
#include "toolchain/xcompiler_session.h"

enum { TEXT_LIMIT = 4096 };

typedef struct Source {
    XrCompileResources *resources;
    XrCompilerSession *session;
    AstNode *program;
    const XrHirOutline *library; /* what `./lib` declares, if it is there */
    XrHirTree *tree;
    const XrHirTreeView *view;
} Source;

static bool source_parse(Source *source, const char *text, XrCompileResourceLimits limits) {
    *source = (Source){0};
    return xr_compile_resources_new(&limits, &source->resources) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_session_new(source->resources, &source->session) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_parse_with_source(source->session, text, "main.xr", &source->program) == XR_PARSE_OK;
}

static bool import_library(void *owner, uint32_t module, const char *specifier, uint32_t *target) {
    (void)owner;
    *target = 1;
    return module == 0 && !strcmp(specifier, "./lib");
}

static inline XrCompileResourceStatus source_build(Source *source, XrCompileRequestControl *control) {
    XrHirTreeModule modules[] = {{"main", source->program, NULL, NULL, 0}, {"lib", NULL, NULL, source->library, 0}};
    XrHirTreeInput input = {.resources = source->resources, .control = control, .modules = modules,
        .module_count = source->library ? 2 : 1, .import = source->library ? import_library : NULL};
    XrCompileResourceStatus status = xr_hir_tree_build(&input, &source->tree);
    if (status == XR_COMPILE_RESOURCE_OK)
        status = xr_hir_tree_infer(source->tree, control);
    if (status != XR_COMPILE_RESOURCE_OK) {
        xr_hir_tree_free(source->tree);
        source->tree = NULL;
    }
    source->view = xr_hir_tree_view(source->tree);
    return status;
}

static void source_close(Source *source) {
    xr_hir_tree_free(source->tree);
    xr_program_destroy(source->program);
    xr_compile_session_free(source->session);
    xr_compile_resources_release(source->resources);
}

static inline void put(char *out, const char *text) {
    size_t used = strlen(out), length = strlen(text);
    if (used + length < TEXT_LIMIT)
        memcpy(out + used, text, length + 1);
}

#endif
