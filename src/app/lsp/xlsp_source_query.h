/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef XLSP_SOURCE_QUERY_H
#define XLSP_SOURCE_QUERY_H
#include "xlsp_types.h"
#include "xlsp_source_lines.h"
#include "../../xir/xxir_source.h"
#include "../../xir/xxir_tree_facts.h"

/* Lengths exclude NUL; source text and URI need not have a terminator. The
 * synchronous caller excludes edits until the build returns. */
#define XLSP_SOURCE_MAXIMUM_FILE_BYTES ((size_t)50*1024*1024)
typedef struct XlspSourceDocument {
    const char *uri, *text;
    size_t uri_length, length;
    int64_t version;
} XlspSourceDocument;
/* The texts that a question about one file concerns, and the files at which the
 * programs with that file start. No text imports the start of another program,
 * so that a program needs its own start and the texts at which none starts.
 * Everything is borrowed. */
typedef struct XlspSourceCorpus {
    const XlspSourceDocument *documents;
    const bool *known_versions; // Of each document: the client has it open
    size_t count;
    const size_t *programs;     // Indices of documents
    size_t program_count;
    size_t entry;               // The file in question
    const char *wanted;         // A name to complete, which the texts have once; or NULL
} XlspSourceCorpus;
/* Whether one of the programs starts at this document. */
static inline bool xlsp_source_corpus_starts(const XlspSourceCorpus *corpus, size_t document) {
    for (size_t i = 0; i < corpus->program_count; ++i) if (corpus->programs[i] == document) return true;
    return false;
}
/* The place that explains a refusal, for the user: the file, the line and what
 * is there. Empty when the refusal has no place. */
typedef struct XlspSourceDetail {
    char text[480];
} XlspSourceDetail;
XR_FUNC void xlsp_source_detail_set(XlspSourceDetail *,const char *path,int line,const char *words);
/* What the text names at a reference. That can be another thing than the one
 * that runs there: `Box(1)` names the class and runs its constructor. */
static inline uint32_t xlsp_source_named(const XrXirTreeFactsView *view, const XrXirSourceReference *r) {
    if (view->declarations[r->declaration - 1].kind != XR_XIR_SOURCE_MODULE || !r->target) return r->declaration;
    const uint32_t parent = view->declarations[r->target - 1].parent;
    return parent ? parent : r->target;
}
typedef struct XlspSourceSnapshot XlspSourceSnapshot;
typedef struct XlspSourceLocation {
    const char *uri; /* Borrowed from the immutable snapshot. */
    XrLspRange range;
    int64_t version;
    XrXirSourceAccess access;
} XlspSourceLocation;
typedef struct XlspSourceLocations {
    XlspSourceLocation *items;
    size_t count;
} XlspSourceLocations;

XR_FUNC void xlsp_source_snapshot_free(XlspSourceSnapshot *snapshot);
/* Pure owner identity check before any query can charge a foreign ledger. */
XR_FUNC bool xlsp_source_snapshot_uses_resources(const XlspSourceSnapshot *,const XrCompileResources *);
/* The texts of the files that the program imports and the caller did not hand
 * over, so that a location in them can be told. A file that cannot be read, or
 * that has changed since, stays without a text. */
XR_FUNC XrXirStatus xlsp_source_snapshot_read_files(XlspSourceSnapshot *);
/* Strict UTF-16 positions; no byte fallback, clamping or half-surrogate match.
 * Missing source text or symbol is UNRESOLVED. Locations borrow snapshot URI.
 * All calls charge the snapshot's original live compiler ledger. */
XR_FUNC XrXirStatus xlsp_source_definition(const XlspSourceSnapshot *snapshot,
    const char *uri, size_t uri_length, XrLspPosition position, XlspSourceLocation *output);
/* Every place of the same name in the document. */
XR_FUNC XrXirStatus xlsp_source_highlights(const XlspSourceSnapshot *snapshot,
    const char *uri, size_t uri_length, XrLspPosition position, XlspSourceLocations *output);
XR_FUNC void xlsp_source_locations_free(XlspSourceLocations *locations);
/* Common bounded URI decoder; output is compiler-owned, independently pinned. */
XR_FUNC XrXirStatus xlsp_source_uri_path(XrCompileResources *,const char *,size_t,char **);
/* Same-ledger UTF-8 native path encoding; failure preserves output. */
XR_FUNC XrXirStatus xlsp_index_file_uri(XrCompileResources *,const char *,char **);
XR_FUNC XrXirStatus xlsp_source_snapshot_contains(const XlspSourceSnapshot *,
    const char *,size_t,bool *);
/* Complete owned plain-text rendering of available Checked declaration facts.
 * The returned allocation pins the original ledger and survives snapshot death.
 * No invented generic names/docs/enum payload expressions; missing facts return
 * UNSUPPORTED or UNRESOLVED with output untouched. */
typedef struct XlspSourceHover {char *text;size_t length;} XlspSourceHover;
XR_FUNC XrXirStatus xlsp_source_hover(const XlspSourceSnapshot *,const char *,size_t,
    XrLspPosition,XlspSourceHover *);
XR_FUNC void xlsp_source_hover_free(XlspSourceHover *);
/* Compare the selected canonical declarations on the same resource ledger.
 * Owned module identity/content, captured versions and Source coordinates authenticate
 * equality without requiring definition text for LSP position conversion.
 * Missing facts fail closed; errors preserve the supplied boolean. */
XR_FUNC XrXirStatus xlsp_source_same_symbol(const XlspSourceSnapshot *,const XlspSourceSnapshot *,
    const char *,size_t,XrLspPosition,bool *);

/* What the names of one file stand for, in the order of the text. A name that
 * the checker does not explain is missing. Columns count UTF-16 units. */
typedef struct XlspSourceToken {uint32_t line,column,length,type,modifiers;} XlspSourceToken;
typedef struct XlspSourceTokens XlspSourceTokens;
XR_FUNC XrXirStatus xlsp_source_semantic_tokens(const XlspSourceSnapshot *,const char *,size_t,XlspSourceTokens **);
XR_FUNC XrXirStatus xlsp_source_semantic_range(const XlspSourceSnapshot *,const char *,size_t,XrLspRange);
XR_FUNC const XlspSourceToken *xlsp_source_tokens_items(const XlspSourceTokens *,size_t *);
XR_FUNC void xlsp_source_tokens_free(XlspSourceTokens *);
/* Copy immutable cache data onto the current request's original ledger. */
XR_FUNC XrXirStatus xlsp_source_tokens_clone(XrCompileResources *,const XlspSourceTokens *,XlspSourceTokens **);
#endif
