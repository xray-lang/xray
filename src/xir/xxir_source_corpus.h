/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_corpus.h - Check a program and record its calls
 */
#ifndef XXIR_SOURCE_CORPUS_H
#define XXIR_SOURCE_CORPUS_H
#include "xxir_source.h"
typedef struct XrXirSourceCorpusRequest {
    const XrXirSourceRequest *entry;
    const XrModuleOverlayInput *overlays;
    size_t overlay_count;
    const struct XrNativePackagePlan *native_package; /* Of the project of the entry, or NULL. */
} XrXirSourceCorpusRequest;
/* Checks one program over the texts that an editor holds, as source_check_overlay
 * does, and also records which function each call means. An ordinary check has
 * no table of calls. */
XR_FUNC XrXirStatus xr_xir_compile_source_check_corpus(const XrXirSourceCorpusRequest *,
    XrXirSourceResult *, XrXirSourceDiagnostic *, XrXirSourceFailure *failure);
#endif /* XXIR_SOURCE_CORPUS_H */
