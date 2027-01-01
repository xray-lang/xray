/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_overlay_fixture.h - Check a program with other texts for some files
 */
#ifndef XIR_OVERLAY_FIXTURE_H
#define XIR_OVERLAY_FIXTURE_H
#include "xir/xxir_source_corpus.h"

static inline XrXirStatus xir_fixture_overlay_check(const XrXirSourceRequest *request,
    const XrModuleOverlayInput *overlays, size_t count, XrXirSourceResult *output,
    XrXirSourceDiagnostic *diagnostic) {
    const XrXirSourceCorpusRequest corpus = {.entry = request, .overlays = overlays, .overlay_count = count};
    return xr_xir_compile_source_check_corpus(&corpus, output, diagnostic, NULL);
}
#endif // XIR_OVERLAY_FIXTURE_H
