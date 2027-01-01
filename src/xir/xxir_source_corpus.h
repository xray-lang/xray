/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_corpus.h - Check or ask about a program whose texts an editor holds
 */
#ifndef XXIR_SOURCE_CORPUS_H
#define XXIR_SOURCE_CORPUS_H
#include "xxir_source.h"
#include "xxir_source_observed.h"
#include "xxir_tree_facts.h"
typedef struct XrXirSourceCorpusRequest {
    const XrXirSourceRequest *entry;
    const XrXirSourceText *text; /* The entry itself, when no file has it; or NULL. */
    const XrModuleOverlayInput *overlays;
    size_t overlay_count;
    const struct XrNativePackagePlan *native_package; /* Of the project of the entry, or NULL. */
    const char *wanted; /* A query also says what this name of the entry can become; or NULL. */
    bool observe;       /* A check also keeps what it decided, for a comparison with the program tree. */
} XrXirSourceCorpusRequest;
XR_FUNC XrXirStatus xr_xir_compile_source_check_corpus(const XrXirSourceCorpusRequest *,
    XrXirSourceResult *, XrXirSourceDiagnostic *, XrXirSourceFailure *failure);
/* What the names of the program mean, for a tool that reads or changes it.
 * Mistakes of the program do not fail it: a name whose meaning is certain keeps
 * it, and the facts say which names have none and which parts were not read.
 * To find out what is wrong, check the program. Failure writes no facts. */
XR_FUNC XrXirStatus xr_xir_compile_source_query_corpus(const XrXirSourceCorpusRequest *, XrXirTreeFacts **facts,
    XrXirSourceDiagnostic *);
#endif /* XXIR_SOURCE_CORPUS_H */
